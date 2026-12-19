// Netplay session: lobby, handshake and lockstep input exchange, wire-compatible with the PC version.
#include "NetplaySession.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#include <enet/enet.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace Netplay
{

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

namespace
{

struct InputRec
{
    u16 Key;
    u8 Touch;
    u8 Valid;
    u16 X, Y;
    u32 Frame;
};

struct PunchTarget
{
    ENetAddress dst;
    Clock::time_point expires;
};

std::mutex gLogMutex;
FILE* gLogFile = nullptr;
std::string gLogPath;
void (*gLogCallback)(const char*) = nullptr;

std::atomic<Phase> gPhase{Phase::Idle};
bool gIsHost = false;
LocalInfo gLocal;
int gPort = kDefaultPort;
int gMaxPlayers = kMaxPlayers;
std::string gRoomId;
u64 gPassHash = 0;
bool gMultiCard = false;
bool gAutoDelay = true;
int gDelay = 3;
int gForceJit = -1;
bool gUseJIT = true;
int gSlot = 0;
int gNumPlayers = 2;

std::mutex gStateMutex;
PlayerInfo gPlayers[kMaxPlayers];
u8 gPlayerArch[kMaxPlayers] = {};
std::vector<u8> gPlayerSaves[kMaxPlayers];
u64 gPlayerRomHashes[kMaxPlayers] = {};
std::string gPlayerRomNames[kMaxPlayers];
RomInfo gRoms[kMaxPlayers];
u32 gVerifyId = 0;
bool gStartAfterVerify = false;
Clock::time_point gVerifyDeadline;
bool gRomPending = false;
LocalInfo gPendingRom;
std::vector<std::pair<u32, u8>> gLocalRomResults;
int gConnected = 0;
std::string gPubIp;
u16 gPubPort = 0;
bool gRosterDirty = false;

std::mutex gNetMutex;
ENetHost* gHost = nullptr;
ENetPeer* gHostPeer = nullptr;
ENetPeer* gClientPeers[kMaxPlayers] = {};
std::vector<PunchTarget> gPunchTargets;
ENetAddress gHostAddr{};
bool gRetargetPending = false;

std::thread gThread;
std::atomic<bool> gRun{false};

std::mutex gInMutex;
std::condition_variable gInCV;
InputRec gInputs[kMaxPlayers][kRing];
InputRec gRecentSent[kMaxPlayers][kRing];
u32 gLastFrameSent[kMaxPlayers] = {};
std::atomic<bool> gActive{false};
std::atomic<bool> gGo{false};
std::atomic<int> gReadyCount{0};
std::atomic<bool> gPeerLost{false};
std::atomic<bool> gAbortRequested{false};
std::atomic<int> gLagAlertSlot{-1};

std::mutex gHashMutex;
std::map<u64, u32> gHostHashes;
std::map<u64, u32> gClientHashes[kMaxPlayers];
std::atomic<u32> gDesyncCount{0};
std::atomic<u32> gLastDesyncFrame{0};

std::mutex gStunMutex;
std::string gStunIp;
u16 gStunPort = 0;
std::atomic<bool> gStunDone{false};

std::atomic<bool> gStartRequested{false};
std::atomic<bool> gVerifyRequested{false};
std::atomic<bool> gRomLobby{false};
Clock::time_point gLastChatSent = Clock::now() - 5s;
Clock::time_point gNextTick;
int gTick = 0;
bool gWelcomed = false;
Clock::time_point gConnectStart, gLastPunch;
int gConnectRetries = 0;

std::mutex gEventMutex;
std::vector<Event> gEvents;

void PushEvent(Event ev)
{
    std::lock_guard<std::mutex> lk(gEventMutex);
    gEvents.push_back(std::move(ev));
}

void PushStatus(const std::string& text)
{
    Event ev; ev.type = Event::Status; ev.text = text;
    PushEvent(std::move(ev));
}

void PushSimple(Event::Type type, int value = 0)
{
    Event ev; ev.type = type; ev.value = value;
    PushEvent(std::move(ev));
}

void EndWithError(const std::string& reason)
{
    Log("session ended: %s\n", reason.c_str());
    Event ev; ev.type = Event::Error; ev.text = reason;
    PushEvent(std::move(ev));
    gPhase = Phase::Ended;
}

std::string DefaultName(int slot)
{
    return "Player " + std::to_string(slot + 1);
}

std::string TruncateUtf8(const std::string& s, size_t maxChars)
{
    size_t chars = 0, i = 0;
    while (i < s.size() && chars < maxChars)
    {
        unsigned char c = (unsigned char)s[i];
        size_t len = (c < 0x80) ? 1 : ((c >> 5) == 0x6) ? 2 : ((c >> 4) == 0xE) ? 3 : ((c >> 3) == 0x1E) ? 4 : 1;
        i += len;
        chars++;
    }
    return s.substr(0, std::min(i, s.size()));
}

std::string Trim(const std::string& s)
{
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

u64 NowUs()
{
    return (u64)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}

void EnsureENet()
{
    static bool initialized = false;
    if (!initialized && enet_initialize() == 0)
        initialized = true;
}

std::string AddressToString(const ENetAddress& a)
{
    char buf[64] = {0};
    enet_address_get_host_ip(&a, buf, sizeof(buf));
    return std::string(buf) + ":" + std::to_string(a.port);
}

void SendTo(ENetPeer* peer, const Writer& w, bool reliable = true)
{
    if (!peer) return;
    u32 flags = reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED;
    u8 chan = reliable ? 0 : 1;
    ENetPacket* pkt = enet_packet_create(w.b.data(), w.b.size(), flags);
    enet_peer_send(peer, chan, pkt);
}

void SendToClients(const Writer& w, bool reliable = true, ENetPeer* except = nullptr)
{
    for (int i = 1; i < kMaxPlayers; i++)
        if (gClientPeers[i] && gClientPeers[i] != except) SendTo(gClientPeers[i], w, reliable);
}

void DisableThrottle(ENetPeer* peer)
{
    if (!peer) return;
    enet_peer_throttle_configure(peer, ENET_PEER_PACKET_THROTTLE_INTERVAL, 0, 0);
    peer->packetThrottle = ENET_PEER_PACKET_THROTTLE_SCALE;
    peer->packetThrottleLimit = ENET_PEER_PACKET_THROTTLE_SCALE;
    enet_peer_timeout(peer, 0, 8000, 12000);
}

void SendPunch(const ENetAddress& dst, int count)
{
    if (!gHost) return;
    u8 punchByte[2] = {'P', 'N'};
    ENetBuffer buf;
    buf.data = punchByte;
    buf.dataLength = sizeof(punchByte);
    for (int k = 0; k < count; k++)
        enet_socket_send(gHost->socket, &dst, &buf, 1);
}

void SendStunProbe(const char* hostName, u16 port)
{
    if (!gHost) return;
    ENetAddress dst{};
    if (enet_address_set_host(&dst, hostName) != 0) return;
    dst.port = port;
    ENetBuffer buf;
    buf.data = (void*)kStunRequest;
    buf.dataLength = sizeof(kStunRequest);
    enet_socket_send(gHost->socket, &dst, &buf, 1);
}

int ENET_CALLBACK StunIntercept(ENetHost* host, ENetEvent*)
{
    std::string ip;
    u16 port = 0;
    if (host && ParseStunBindingResponse(host->receivedData, host->receivedDataLength, ip, port))
    {
        {
            std::lock_guard<std::mutex> lk(gStunMutex);
            gStunIp = std::move(ip);
            gStunPort = port;
        }
        gStunDone = true;
        return 1;
    }
    return 0;
}

int FindClientSlot(ENetPeer* peer)
{
    for (int i = 1; i < kMaxPlayers; i++)
        if (gClientPeers[i] == peer) return i;
    return -1;
}

std::string SlotName(int slot)
{
    std::lock_guard<std::mutex> lk(gStateMutex);
    return gPlayers[slot].name.empty() ? DefaultName(slot) : gPlayers[slot].name;
}

bool StoreInput(int inst, u32 frame, u16 key, u8 touch, u16 x, u16 y)
{
    if (inst < 0 || inst >= kMaxPlayers) return false;
    bool added = false;
    {
        std::lock_guard<std::mutex> lk(gInMutex);
        InputRec& c = gRecentSent[inst][frame % kRing];
        if (!c.Valid || c.Frame < frame)
        {
            c.Key = key; c.Touch = touch; c.X = x; c.Y = y;
            c.Frame = frame; c.Valid = 1;
            if (frame > gLastFrameSent[inst]) gLastFrameSent[inst] = frame;
        }

        InputRec& r = gInputs[inst][frame % kRing];
        if (!r.Valid || r.Frame < frame)
        {
            r.Key = key; r.Touch = touch; r.X = x; r.Y = y;
            r.Frame = frame; r.Valid = 1;
            added = true;
        }
    }
    if (added) gInCV.notify_all();
    return added;
}

Writer BuildBatchPacket(int inst, u32 upToFrame, int count)
{
    Writer w;
    std::vector<InputRec> recs;
    recs.reserve(count);
    {
        std::lock_guard<std::mutex> lk(gInMutex);
        u32 start = (upToFrame + 1 > (u32)count) ? (upToFrame + 1 - (u32)count) : 0;
        for (u32 f = start; f <= upToFrame; f++)
        {
            const InputRec& r = gRecentSent[inst][f % kRing];
            if (r.Valid && r.Frame == f)
                recs.push_back(r);
        }
    }
    w.u8_(Msg_InputBatch);
    w.u8_((u8)inst);
    w.u8_((u8)recs.size());
    for (const auto& r : recs)
    {
        w.u32_(r.Frame);
        w.u16_(r.Key);
        w.u8_(r.Touch);
        w.u16_(r.X);
        w.u16_(r.Y);
    }
    return w;
}

void BroadcastInputBatch(int inst, u32 upToFrame, ENetPeer* except, bool reliable = false)
{
    Writer w = BuildBatchPacket(inst, upToFrame, kRedundantFrames);
    std::lock_guard<std::mutex> lk(gNetMutex);
    if (!gHost) return;
    if (gIsHost)
        SendToClients(w, reliable, except);
    else
        SendTo(gHostPeer, w, reliable);
    enet_host_flush(gHost);
}

void CompareHashPairLocked(int slot, int inst, u32 frame, u32 hostHash, u32 clientHash)
{
    if (hostHash != clientHash)
    {
        gDesyncCount++;
        gLastDesyncFrame = frame;
        Log("DESYNC slot %d inst %d frame %u (host %08X / client %08X)\n", slot, inst, frame, hostHash, clientHash);
        Writer w; w.u8_(Msg_Desync); w.u8_((u8)inst); w.u32_(frame);
        {
            std::lock_guard<std::mutex> nl(gNetMutex);
            SendToClients(w, true);
        }
        PushSimple(Event::Desync, (int)frame);
    }
    else if ((frame % 600) == 0)
    {
        Log("sync ok slot %d inst %d frame %u (%08X)\n", slot, inst, frame, hostHash);
    }
}

void CheckClientHash(int slot, int inst, u32 frame, u32 hash)
{
    if (!gIsHost || slot < 1 || slot >= kMaxPlayers) return;
    u64 key = ((u64)inst << 32) | frame;
    std::lock_guard<std::mutex> lk(gHashMutex);
    auto it = gHostHashes.find(key);
    if (it != gHostHashes.end())
    {
        CompareHashPairLocked(slot, inst, frame, it->second, hash);
        return;
    }
    gClientHashes[slot][key] = hash;
    if (gClientHashes[slot].size() > 1024)
        gClientHashes[slot].erase(gClientHashes[slot].begin());
}

void EmitChat(const std::string& sender, const std::string& text)
{
    if (text.empty()) return;
    Event ev; ev.type = Event::Chat; ev.sender = sender; ev.text = text;
    PushEvent(std::move(ev));
}

void EmitChatMedia(const std::string& sender, const std::string& fmt, std::vector<u8>&& data)
{
    if (data.empty()) return;
    Event ev; ev.type = Event::ChatMedia; ev.sender = sender; ev.format = fmt; ev.data = std::move(data);
    PushEvent(std::move(ev));
}

void HostRelayChat(ENetPeer* peer, Reader& r)
{
    std::string msg;
    if (!r.str(msg, 256)) return;
    int slot = FindClientSlot(peer);
    if (slot <= 0) return;
    std::string sender = SlotName(slot);
    EmitChat(sender, msg);
    Writer cw;
    cw.u8_(Msg_Chat);
    cw.str(sender);
    cw.str(msg);
    std::lock_guard<std::mutex> lk(gNetMutex);
    SendToClients(cw, true);
    if (gHost) enet_host_flush(gHost);
}

void HostRelayChatMedia(ENetPeer* peer, Reader& r)
{
    std::string fmt;
    r.str(fmt, 16);
    std::vector<u8> bytes;
    if (!r.blob(bytes, kMaxChatMediaBytes)) return;
    int slot = FindClientSlot(peer);
    if (slot <= 0) return;
    std::string sender = SlotName(slot);
    Writer cw;
    cw.u8_(Msg_ChatMedia);
    cw.str(sender);
    cw.str(fmt);
    cw.blob(bytes);
    {
        std::lock_guard<std::mutex> lk(gNetMutex);
        SendToClients(cw, true);
        if (gHost) enet_host_flush(gHost);
    }
    EmitChatMedia(sender, fmt, std::move(bytes));
}

void ClientReceiveChat(Reader& r)
{
    std::string sender, msg;
    r.str(sender, 64);
    if (r.str(msg, 256))
        EmitChat(sender.empty() ? "Player" : sender, msg);
}

void ClientReceiveChatMedia(Reader& r)
{
    std::string sender, fmt;
    r.str(sender, 64);
    r.str(fmt, 16);
    std::vector<u8> bytes;
    if (r.blob(bytes, kMaxChatMediaBytes))
        EmitChatMedia(sender.empty() ? "Player" : sender, fmt, std::move(bytes));
}

void HandlePacket(ENetPeer* peer, const u8* data, size_t len)
{
    Reader r(data, len);
    u8 type = r.u8_();
    switch (type)
    {
    case Msg_InputBatch:
        {
            int inst = r.u8_();
            int count = r.u8_();
            if (!r.ok || inst < 0 || inst >= gNumPlayers) break;
            u32 maxFrame = 0;
            bool anyNew = false;
            for (int i = 0; i < count; i++)
            {
                u32 frame = r.u32_(); u16 key = r.u16_(); u8 touch = r.u8_();
                u16 x = r.u16_(); u16 y = r.u16_();
                if (!r.ok) break;
                if (StoreInput(inst, frame, key, touch, x, y))
                {
                    anyNew = true;
                    if (frame > maxFrame) maxFrame = frame;
                }
            }
            if (gIsHost && anyNew)
                BroadcastInputBatch(inst, maxFrame, peer, false);
        }
        break;

    case Msg_ResendReq:
        {
            int inst = r.u8_();
            u32 frame = r.u32_();
            if (!r.ok || inst < 0 || inst >= gNumPlayers) break;
            u32 latest = 0;
            {
                std::lock_guard<std::mutex> lk(gInMutex);
                latest = std::max(frame, gLastFrameSent[inst]);
            }
            Writer w = BuildBatchPacket(inst, std::min(latest, frame + (u32)kRedundantFrames - 1), kRedundantFrames);
            std::lock_guard<std::mutex> nl(gNetMutex);
            SendTo(peer, w, true);
            if (gHost) enet_host_flush(gHost);
        }
        break;

    case Msg_Hash:
        {
            int inst = r.u8_(); u32 frame = r.u32_(); u32 hash = r.u32_();
            if (!r.ok || !gIsHost) break;
            int slot = FindClientSlot(peer);
            if (slot > 0)
                CheckClientHash(slot, inst, frame, hash);
        }
        break;

    case Msg_Desync:
        {
            int inst = r.u8_(); u32 frame = r.u32_();
            gDesyncCount++;
            gLastDesyncFrame = frame;
            Log("DESYNC reported by host: inst %d frame %u\n", inst, frame);
            PushSimple(Event::Desync, (int)frame);
        }
        break;

    case Msg_Go:
        Log("GO received\n");
        gGo = true;
        gInCV.notify_all();
        break;

    case Msg_Ready:
        gReadyCount++;
        Log("READY from a client (%d)\n", gReadyCount.load());
        break;

    case Msg_Chat:
        if (gIsHost) HostRelayChat(peer, r);
        else ClientReceiveChat(r);
        break;

    case Msg_ChatMedia:
        if (gIsHost) HostRelayChatMedia(peer, r);
        else ClientReceiveChatMedia(r);
        break;
    }
}

void EnterSession()
{
    {
        std::lock_guard<std::mutex> lk(gInMutex);
        std::memset(gInputs, 0, sizeof(gInputs));
        std::memset(gRecentSent, 0, sizeof(gRecentSent));
        std::memset(gLastFrameSent, 0, sizeof(gLastFrameSent));
    }
    for (int i = 0; i < gNumPlayers; i++)
        for (int f = 0; f < gDelay; f++)
            StoreInput(i, (u32)f, 0xFFF, 0, 0, 0);

    gActive = true;
    gPhase = Phase::Started;
    Log("handshake done: slot=%d players=%d delay=%d jit=%d\n", gSlot, gNumPlayers, gDelay, gUseJIT ? 1 : 0);
    PushSimple(Event::LobbyStarted);
}

int RecommendedDelay()
{
    int top1 = -1, top2 = -1;
    for (int i = 1; i < kMaxPlayers; i++)
    {
        if (!gClientPeers[i] || gPlayers[i].pingMs < 0) continue;
        int p = gPlayers[i].pingMs;
        if (p > top1) { top2 = top1; top1 = p; }
        else if (p > top2) { top2 = p; }
    }
    int minFrames = (gConnected >= 3) ? 4 : 2;
    if (top1 < 0) return std::max(gDelay, minFrames);
    double oneWayMs = (gConnected >= 3 && top2 >= 0) ? ((top1 + top2) * 0.5) : (top1 * 0.5);
    int d = (int)std::ceil((oneWayMs + 22.0) / 16.667);
    return std::clamp(d, minFrames, 20);
}

void BroadcastLobbyStateLocked()
{
    if (!gHost) return;
    Writer w;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        u8 mask = 0;
        for (int i = 0; i < kMaxPlayers; i++)
            if (gPlayers[i].connected) mask |= (1 << i);
        w.u8_(Msg_LobbyState);
        w.u8_(mask);
        w.u8_((u8)gMaxPlayers);
        for (int i = 0; i < kMaxPlayers; i++)
        {
            if (!(mask & (1 << i))) continue;
            w.str(gPlayers[i].name);
            w.u16_((u16)(s16)gPlayers[i].pingMs);
            u32 avLen = (u32)std::min<size_t>(gPlayers[i].avatar.size(), kMaxAvatarBytes);
            w.u32_(avLen);
            if (avLen > 0) w.bytes(gPlayers[i].avatar.data(), avLen);
        }
    }
    SendToClients(w, true);
}

void SendLobbyPingsLocked()
{
    if (!gHost) return;
    Writer w; w.u8_(Msg_Ping); w.u64_(NowUs());
    SendToClients(w, false);
}

void SendPunchBurstsLocked()
{
    if (!gHost || gPunchTargets.empty()) return;
    auto now = Clock::now();
    gPunchTargets.erase(std::remove_if(gPunchTargets.begin(), gPunchTargets.end(),
        [&](const PunchTarget& t) { return t.expires < now; }), gPunchTargets.end());
    for (auto& pt : gPunchTargets)
        SendPunch(pt.dst, 2);
}

void SetSlotRomLocked(int slot, u64 hash, u32 size, const std::string& name)
{
    gPlayerRomHashes[slot] = hash;
    gPlayerRomNames[slot] = name;
    gRoms[slot].hash = hash;
    gRoms[slot].size = size;
    gRoms[slot].name = name;
}

void ResetRomCheckLocked()
{
    gVerifyId++;
    gStartAfterVerify = false;
    gLocalRomResults.clear();
    for (auto& rom : gRoms)
    {
        rom.status = Rom_Unknown;
        rom.have = 0;
    }
}

bool RomsCheckingLocked()
{
    for (int i = 0; i < kMaxPlayers; i++)
        if (gPlayers[i].connected && gRoms[i].status == Rom_Checking) return true;
    return false;
}

void SetRomResultLocked(int slot, u8 have)
{
    u8 need = (u8)(1 | (1 << slot));
    if (gMultiCard)
        for (int i = 0; i < kMaxPlayers; i++)
            if (gPlayers[i].connected) need |= (1 << i);
    gRoms[slot].have = have;
    gRoms[slot].status = ((have & need) == need) ? Rom_OK : Rom_Bad;
}

void BroadcastRomStateLocked()
{
    PushSimple(Event::RomState);
    if (!gHost) return;
    Writer w;
    bool aware[kMaxPlayers] = {};
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        u8 mask = 0;
        for (int i = 0; i < kMaxPlayers; i++)
            if (gPlayers[i].connected) mask |= (1 << i);
        w.u8_(Msg_RomState);
        w.u8_(mask);
        for (int i = 0; i < kMaxPlayers; i++)
        {
            aware[i] = gRoms[i].aware;
            if (!(mask & (1 << i))) continue;
            w.u64_(gRoms[i].hash);
            w.u32_(gRoms[i].size);
            w.str(gRoms[i].name);
            w.u8_(gRoms[i].status);
            w.u8_(gRoms[i].have);
        }
    }
    for (int i = 1; i < kMaxPlayers; i++)
        if (gClientPeers[i] && aware[i]) SendTo(gClientPeers[i], w, true);
    enet_host_flush(gHost);
}

void SendWelcomeLocked(int slot)
{
    std::vector<u8> hostSave;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        hostSave = gPlayerSaves[0];
    }
    Writer w;
    w.u8_(Msg_Welcome); w.u8_((u8)slot); w.u8_((u8)0); w.u8_((u8)gDelay); w.u8_(gUseJIT ? 1 : 0);
    w.blob(hostSave);
    w.u8_(gMultiCard ? 1 : 0);
    SendTo(gClientPeers[slot], w, true);
}

void HostStartGame();

void HostFinishVerify()
{
    bool start = false, ok = true;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        if (RomsCheckingLocked()) return;
        for (int i = 0; i < kMaxPlayers; i++)
            if (gPlayers[i].connected && (gRoms[i].status == Rom_Bad || gRoms[i].status == Rom_NoAnswer)) ok = false;
        start = gStartAfterVerify && gConnected >= 2 && !gRomPending;
        gStartAfterVerify = false;
        Log("rom check %u: %s\n", gVerifyId, ok ? "ok" : "failed");
    }
    if (!start) return;
    if (ok) HostStartGame();
    else PushSimple(Event::StartBlocked);
}

void HostRomResult(int slot, u32 id, u8 have)
{
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        if (id != gVerifyId || !gPlayers[slot].connected || gRoms[slot].status != Rom_Checking) return;
        SetRomResultLocked(slot, have);
    }
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        BroadcastRomStateLocked();
    }
    HostFinishVerify();
}

void HostBeginVerify(bool forStart)
{
    u32 id;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        if (gConnected < 2 || gRomPending) return;
        if (RomsCheckingLocked())
        {
            gStartAfterVerify |= forStart;
            return;
        }
        ResetRomCheckLocked();
        gStartAfterVerify = forStart;
        gVerifyDeadline = Clock::now() + 60s;
        id = gVerifyId;
        for (int i = 0; i < kMaxPlayers; i++)
        {
            if (!gPlayers[i].connected) continue;
            if (gRoms[i].aware) { gRoms[i].status = Rom_Checking; continue; }
            u8 have = 0;
            for (int j = 0; j < kMaxPlayers; j++)
                if (gPlayers[j].connected && gRoms[j].hash == gRoms[i].hash) have |= (1 << j);
            SetRomResultLocked(i, have);
            if (gMultiCard && gRoms[i].status == Rom_Bad) gRoms[i].status = Rom_Legacy;
        }
    }
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        BroadcastRomStateLocked();
        Writer w; w.u8_(Msg_RomVerify); w.u32_(id);
        std::lock_guard<std::mutex> lk(gStateMutex);
        for (int i = 1; i < kMaxPlayers; i++)
            if (gClientPeers[i] && gRoms[i].aware) SendTo(gClientPeers[i], w, true);
        if (gHost) enet_host_flush(gHost);
    }
    PushSimple(Event::RomVerify, (int)id);
}

void HostRomStep()
{
    bool changed = false;
    std::vector<std::pair<u32, u8>> results;
    bool timedOut = false;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        if (gRomPending)
        {
            gRomPending = false;
            gLocal.romHash = gPendingRom.romHash;
            gLocal.romSize = gPendingRom.romSize;
            gLocal.romName = gPendingRom.romName;
            gLocal.save = std::move(gPendingRom.save);
            gPlayerSaves[0] = gLocal.save;
            SetSlotRomLocked(0, gLocal.romHash, gLocal.romSize, gLocal.romName);
            ResetRomCheckLocked();
            changed = true;
        }
        results.swap(gLocalRomResults);
        if (RomsCheckingLocked() && Clock::now() >= gVerifyDeadline)
        {
            for (int i = 0; i < kMaxPlayers; i++)
                if (gPlayers[i].connected && gRoms[i].status == Rom_Checking) gRoms[i].status = Rom_NoAnswer;
            timedOut = true;
        }
    }
    if (changed)
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        for (int i = 1; i < kMaxPlayers; i++)
            if (gClientPeers[i]) SendWelcomeLocked(i);
        BroadcastRomStateLocked();
    }
    if (timedOut)
    {
        {
            std::lock_guard<std::mutex> nl(gNetMutex);
            BroadcastRomStateLocked();
        }
        HostFinishVerify();
    }
    if (gVerifyRequested.exchange(false)) HostBeginVerify(false);
    for (auto& [id, have] : results)
        if (gPhase == Phase::Lobby) HostRomResult(0, id, have);
}

void HostHandleRomChange(ENetPeer* peer, Reader& r)
{
    int slot = FindClientSlot(peer);
    u64 hash = r.u64_();
    u32 size = r.u32_();
    std::string name;
    r.str(name, 256);
    u32 saveLen = r.u32_();
    if (slot <= 0 || !r.ok || !hash || saveLen > kMaxSaveBytes || !r.need(saveLen)) return;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        gPlayerSaves[slot].assign(r.p + r.pos, r.p + r.pos + saveLen);
        SetSlotRomLocked(slot, hash, size, name);
        ResetRomCheckLocked();
    }
    Log("client %d changed game to %s (%016llX)\n", slot, name.c_str(), (unsigned long long)hash);
    std::lock_guard<std::mutex> nl(gNetMutex);
    BroadcastRomStateLocked();
}

void HostHandleHello(ENetPeer* peer, Reader& r)
{
    u32 magic = r.u32_(), ver = r.u32_();
    u64 rh = r.u64_(), b7 = r.u64_(), b9 = r.u64_(), fw = r.u64_(), ph = r.u64_();
    u32 nameLen = r.u32_();
    std::string clientName;
    if (nameLen > 0 && nameLen <= 64 && r.need(nameLen)) { clientName.assign((const char*)r.p + r.pos, nameLen); r.pos += nameLen; }
    u32 avLen = r.u32_();
    std::vector<u8> clientAvatar;
    if (avLen > 0 && avLen <= kMaxAvatarBytes && r.need(avLen)) { clientAvatar.assign(r.p + r.pos, r.p + r.pos + avLen); r.pos += avLen; }
    u8 clientArch = r.has(1) ? r.u8_() : 1;
    u32 savLen = r.has(4) ? r.u32_() : 0;
    std::vector<u8> clientSave;
    if (savLen > 0 && savLen <= kMaxSaveBytes && r.need(savLen)) { clientSave.assign(r.p + r.pos, r.p + r.pos + savLen); r.pos += savLen; }
    u32 romNameLen = r.has(4) ? r.u32_() : 0;
    std::string clientRomName;
    if (romNameLen > 0 && romNameLen <= 256 && r.need(romNameLen)) { clientRomName.assign((const char*)r.p + r.pos, romNameLen); r.pos += romNameLen; }
    bool clientRomAware = r.has(4);
    u32 clientRomSize = clientRomAware ? r.u32_() : 0;

    int connected;
    { std::lock_guard<std::mutex> lk(gStateMutex); connected = gConnected; }
    std::string reason;
    if (!r.ok || magic != kMagic) reason = "Netplay protocol mismatch. All players must use melonDS Multiplayer.";
    else if (ver != kVersion) reason = "Netplay version mismatch (host v" + std::to_string(kVersion) + ", client v" + std::to_string(ver) + "). Please make sure everyone updates to the latest version on GitHub.";
    else if (gPassHash != 0 && ph != gPassHash) reason = "Wrong room password.";
    else if (b7 != gLocal.bios7Hash || b9 != gLocal.bios9Hash) reason = "BIOS mismatch (bios7.bin / bios9.bin) with host.";
    else if (fw != gLocal.fwHash) reason = "Firmware mismatch (firmware.bin) with host.";
    else if (connected >= gMaxPlayers) reason = "Room is full.";

    std::lock_guard<std::mutex> nl(gNetMutex);
    if (!gHost) return;
    if (!reason.empty())
    {
        Log("rejecting client: %s\n", reason.c_str());
        Writer w; w.u8_(Msg_Reject); w.str(reason);
        SendTo(peer, w, true);
        enet_host_flush(gHost);
        return;
    }

    int slot = 1;
    while (slot < kMaxPlayers && gClientPeers[slot]) slot++;
    if (slot >= kMaxPlayers) return;
    gClientPeers[slot] = peer;
    std::string acceptedName;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        gPlayers[slot].connected = true;
        gPlayers[slot].name = clientName.empty() ? DefaultName(slot) : clientName;
        gPlayers[slot].avatar = std::move(clientAvatar);
        gPlayers[slot].pingMs = -1;
        gPlayerArch[slot] = clientArch;
        gPlayerSaves[slot] = std::move(clientSave);
        SetSlotRomLocked(slot, rh, clientRomSize, clientRomName);
        gRoms[slot].aware = clientRomAware;
        ResetRomCheckLocked();
        gConnected++;
        gRosterDirty = true;
        acceptedName = gPlayers[slot].name;
    }

    SendWelcomeLocked(slot);
    BroadcastLobbyStateLocked();
    BroadcastRomStateLocked();
    SendLobbyPingsLocked();
    enet_host_flush(gHost);
    Log("client accepted as slot %d (%s, %s)\n", slot, acceptedName.c_str(), ArchName(clientArch));
}

void HostLobbyEvent(ENetEvent& ev)
{
    if (ev.type == ENET_EVENT_TYPE_CONNECT)
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        DisableThrottle(ev.peer);
        Log("peer connected from %s\n", AddressToString(ev.peer->address).c_str());
    }
    else if (ev.type == ENET_EVENT_TYPE_DISCONNECT)
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        int slot = FindClientSlot(ev.peer);
        if (slot > 0)
        {
            gClientPeers[slot] = nullptr;
            {
                std::lock_guard<std::mutex> lk(gStateMutex);
                gPlayers[slot] = PlayerInfo();
                gPlayerSaves[slot].clear();
                gPlayerRomHashes[slot] = 0;
                gPlayerRomNames[slot].clear();
                gRoms[slot] = RomInfo();
                ResetRomCheckLocked();
                gPlayerArch[slot] = 0;
                gConnected--;
                gRosterDirty = true;
            }
            Log("player %d left the lobby\n", slot + 1);
            BroadcastLobbyStateLocked();
            BroadcastRomStateLocked();
        }
    }
    else if (ev.type == ENET_EVENT_TYPE_RECEIVE)
    {
        Reader r(ev.packet->data, ev.packet->dataLength);
        u8 t = r.u8_();
        switch (t)
        {
        case Msg_Ready:
            gReadyCount++;
            Log("READY from a client during lobby (%d)\n", gReadyCount.load());
            break;
        case Msg_Pong:
            {
                u64 sentUs = r.u64_();
                if (!r.ok) break;
                u64 nowUs = NowUs();
                int slot = FindClientSlot(ev.peer);
                if (slot > 0 && nowUs >= sentUs)
                {
                    std::lock_guard<std::mutex> lk(gStateMutex);
                    gPlayers[slot].pingMs = (int)((nowUs - sentUs) / 1000);
                    gRosterDirty = true;
                }
            }
            break;
        case Msg_Chat: HostRelayChat(ev.peer, r); break;
        case Msg_ChatMedia: HostRelayChatMedia(ev.peer, r); break;
        case Msg_Hello: HostHandleHello(ev.peer, r); break;
        case Msg_RomChange: HostHandleRomChange(ev.peer, r); break;
        case Msg_RomVerify:
            if (FindClientSlot(ev.peer) > 0) HostBeginVerify(false);
            break;
        case Msg_RomResult:
            {
                int slot = FindClientSlot(ev.peer);
                u32 id = r.u32_();
                u8 have = r.u8_();
                if (slot > 0 && r.ok) HostRomResult(slot, id, have);
            }
            break;
        }
    }
}

void HostStartGame()
{
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        Writer w;
        {
            std::lock_guard<std::mutex> lk(gStateMutex);
            if (gAutoDelay) gDelay = RecommendedDelay();
            gNumPlayers = gConnected;
            if (gForceJit < 0)
            {
                gUseJIT = true;
                u8 baseArch = gPlayerArch[0];
                for (int i = 1; i < gNumPlayers; i++)
                {
                    if (gPlayerArch[i] != 0 && baseArch != 0 && gPlayerArch[i] != baseArch)
                    {
                        gUseJIT = false;
                        Log("mixed architectures (%s vs %s) -> forcing interpreter (jit=0) for crossplay determinism\n",
                            ArchName(baseArch), ArchName(gPlayerArch[i]));
                        break;
                    }
                }
            }
            w.u8_(Msg_LobbyStart);
            w.u8_((u8)gNumPlayers);
            w.u8_((u8)gDelay);
            for (int i = 0; i < gNumPlayers; i++)
                w.str(gPlayers[i].name);
            w.u8_(gUseJIT ? 1 : 0);
            w.u8_(gMultiCard ? 1 : 0);
            if (gMultiCard)
            {
                for (int i = 0; i < gNumPlayers; i++)
                {
                    w.u64_(gPlayerRomHashes[i]);
                    w.str(gPlayerRomNames[i]);
                    w.blob(gPlayerSaves[i]);
                }
            }
        }
        SendToClients(w, true);
        if (gHost) enet_host_flush(gHost);
        Log("lobby starting with %d players (delay=%d jit=%d multicard=%d)\n", gNumPlayers, gDelay, gUseJIT ? 1 : 0, gMultiCard ? 1 : 0);
    }
    gSlot = 0;
    PushStatus("Loading game & synchronizing players...");
    EnterSession();
}

void HostLobbyStep()
{
    ENetEvent ev;
    int r;
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        r = gHost ? enet_host_service(gHost, &ev, 5) : 0;
    }
    if (r > 0)
    {
        HostLobbyEvent(ev);
        if (ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
        if (gPhase != Phase::Lobby) return;
    }

    HostRomStep();
    if (gPhase != Phase::Lobby) return;

    auto now = Clock::now();
    if (now >= gNextTick)
    {
        gNextTick = now + 250ms;
        if (gStunDone.exchange(false))
        {
            std::string ip;
            u16 port;
            {
                std::lock_guard<std::mutex> lk(gStunMutex);
                ip = gStunIp;
                port = gStunPort;
            }
            if (!ip.empty() && port > 0)
            {
                {
                    std::lock_guard<std::mutex> lk(gStateMutex);
                    gPubIp = ip;
                    gPubPort = port;
                }
                Log("host stun endpoint pub=%s:%u localPort=%d\n", ip.c_str(), port, gPort);
                Event pe; pe.type = Event::PublicEndpoint; pe.text = ip; pe.value = port;
                PushEvent(std::move(pe));
            }
        }
        bool rosterChanged = false;
        {
            std::lock_guard<std::mutex> nl(gNetMutex);
            if (gTick == 4) { SendStunProbe("stun.l.google.com", 19302); SendStunProbe("stun.cloudflare.com", 3478); }
            SendPunchBurstsLocked();
            SendLobbyPingsLocked();
            if ((gTick % 4) == 0) BroadcastLobbyStateLocked();
            if ((gTick % 32) == 16) SendStunProbe("stun.cloudflare.com", 3478);
            if (gHost) enet_host_flush(gHost);
            if ((gTick % 2) == 0)
            {
                std::lock_guard<std::mutex> lk(gStateMutex);
                if (gAutoDelay) gDelay = RecommendedDelay();
                rosterChanged = gRosterDirty;
                gRosterDirty = false;
            }
        }
        if (rosterChanged) PushSimple(Event::Roster);
        gTick++;
    }

    if (gStartRequested.exchange(false))
    {
        int connected;
        { std::lock_guard<std::mutex> lk(gStateMutex); connected = gConnected; }
        if (connected >= 2)
            HostBeginVerify(true);
        else
            PushStatus("At least 2 players are needed to start.");
    }
}

void ClientSendHello()
{
    Writer w;
    w.u8_(Msg_Hello); w.u32_(kMagic); w.u32_(kVersion);
    w.u64_(gLocal.romHash); w.u64_(gLocal.bios7Hash); w.u64_(gLocal.bios9Hash); w.u64_(gLocal.fwHash); w.u64_(gPassHash);
    w.str(gLocal.name);
    u32 avLen = (u32)std::min<size_t>(gLocal.avatar.size(), kMaxAvatarBytes);
    w.u32_(avLen);
    if (avLen > 0) w.bytes(gLocal.avatar.data(), avLen);
    w.u8_(LocalArch());
    w.blob(gLocal.save);
    w.str(gLocal.romName);
    w.u32_(gLocal.romSize);
    SendTo(gHostPeer, w, true);
    enet_host_flush(gHost);
}

bool ClientApplyPendingRomLocked()
{
    if (!gRomPending) return false;
    gRomPending = false;
    gLocal.romHash = gPendingRom.romHash;
    gLocal.romSize = gPendingRom.romSize;
    gLocal.romName = gPendingRom.romName;
    gLocal.save = std::move(gPendingRom.save);
    return true;
}

void ClientRomStep()
{
    bool changed;
    std::vector<std::pair<u32, u8>> results;
    Writer w;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        changed = ClientApplyPendingRomLocked();
        results.swap(gLocalRomResults);
        if (changed)
        {
            w.u8_(Msg_RomChange); w.u64_(gLocal.romHash); w.u32_(gLocal.romSize);
            w.str(gLocal.romName);
            w.blob(gLocal.save);
        }
    }
    bool verify = gVerifyRequested.exchange(false);
    if (!changed && !verify && results.empty()) return;
    std::lock_guard<std::mutex> nl(gNetMutex);
    if (changed) SendTo(gHostPeer, w, true);
    for (auto& [id, have] : results)
    {
        Writer rw; rw.u8_(Msg_RomResult); rw.u32_(id); rw.u8_(have);
        SendTo(gHostPeer, rw, true);
    }
    if (verify)
    {
        Writer vw; vw.u8_(Msg_RomVerify);
        SendTo(gHostPeer, vw, true);
    }
    if (gHost) enet_host_flush(gHost);
}

bool ClientLobbyPacket(Reader& r)
{
    u8 t = r.u8_();
    if (t == Msg_Ping)
    {
        u64 ts = r.u64_();
        if (r.ok)
        {
            Writer pw; pw.u8_(Msg_Pong); pw.u64_(ts);
            std::lock_guard<std::mutex> nl(gNetMutex);
            SendTo(gHostPeer, pw, false);
            if (gHost) enet_host_flush(gHost);
        }
        return true;
    }
    if (t == Msg_Reject)
    {
        u32 n = r.u32_();
        std::string reason = r.need(n) ? std::string((const char*)r.p + r.pos, n) : "Rejected by host.";
        EndWithError(reason);
        return false;
    }
    if (t == Msg_Welcome)
    {
        gSlot = r.u8_();
        u8 welcomePlayers = r.u8_();
        gDelay = r.u8_();
        gUseJIT = (r.u8_() != 0);
        u32 n = r.u32_();
        {
            std::lock_guard<std::mutex> lk(gStateMutex);
            if (r.need(n)) { gPlayerSaves[0].assign(r.p + r.pos, r.p + r.pos + n); r.pos += n; }
        }
        if (r.has(1)) gMultiCard = (r.u8_() != 0);
        Log("welcome: slot=%d players=%d delay=%d jit=%d multicard=%d save=%u\n", gSlot, welcomePlayers, gDelay, gUseJIT ? 1 : 0, gMultiCard ? 1 : 0, n);
        gWelcomed = true;
        if (welcomePlayers > 0)
        {
            gNumPlayers = welcomePlayers;
            EnterSession();
        }
        else
        {
            PushStatus("Connected as Player " + std::to_string(gSlot + 1) + " - Waiting for host to start...");
        }
        return true;
    }
    if (t == Msg_LobbyState)
    {
        u8 mask = r.u8_();
        r.u8_();
        {
            std::lock_guard<std::mutex> lk(gStateMutex);
            for (int i = 0; i < kMaxPlayers; i++)
            {
                if (!(mask & (1 << i)))
                {
                    gPlayers[i] = PlayerInfo();
                    gPlayerSaves[i].clear();
                    gPlayerRomHashes[i] = 0;
                    gPlayerRomNames[i].clear();
                    gRoms[i] = RomInfo();
                    continue;
                }
                u32 nl = r.u32_();
                std::string nm;
                if (nl > 0 && nl <= 64 && r.need(nl)) { nm.assign((const char*)r.p + r.pos, nl); r.pos += nl; }
                s16 ping = (s16)r.u16_();
                u32 al = r.u32_();
                std::vector<u8> av;
                if (al > 0 && al <= kMaxAvatarBytes && r.need(al)) { av.assign(r.p + r.pos, r.p + r.pos + al); r.pos += al; }
                if (r.ok)
                {
                    gPlayers[i].connected = true;
                    gPlayers[i].name = nm.empty() ? DefaultName(i) : nm;
                    gPlayers[i].pingMs = ping;
                    gPlayers[i].avatar = std::move(av);
                }
            }
        }
        PushSimple(Event::Roster);
        return true;
    }
    if (t == Msg_Chat) { ClientReceiveChat(r); return true; }
    if (t == Msg_ChatMedia) { ClientReceiveChatMedia(r); return true; }
    if (t == Msg_RomState)
    {
        u8 mask = r.u8_();
        {
            std::lock_guard<std::mutex> lk(gStateMutex);
            for (int i = 0; i < kMaxPlayers; i++)
            {
                gRoms[i] = RomInfo();
                gPlayerRomHashes[i] = 0;
                gPlayerRomNames[i].clear();
                if (!(mask & (1 << i))) continue;
                u64 hash = r.u64_();
                u32 size = r.u32_();
                std::string name;
                r.str(name, 256);
                u8 status = r.u8_();
                u8 have = r.u8_();
                if (!r.ok) break;
                SetSlotRomLocked(i, hash, size, name);
                gRoms[i].status = status;
                gRoms[i].have = have;
            }
        }
        gRomLobby = true;
        PushSimple(Event::RomState);
        return true;
    }
    if (t == Msg_RomVerify)
    {
        u32 id = r.u32_();
        if (r.ok) PushSimple(Event::RomVerify, (int)id);
        return true;
    }
    if (t == Msg_LobbyStart)
    {
        bool sameRom = true;
        gNumPlayers = r.u8_();
        u8 finalDelay = r.u8_();
        if (finalDelay >= 1 && finalDelay <= 30) gDelay = finalDelay;
        {
            std::lock_guard<std::mutex> lk(gStateMutex);
            for (int i = 0; i < gNumPlayers && i < kMaxPlayers; i++)
            {
                u32 nl = r.u32_();
                if (nl > 0 && nl <= 64 && r.need(nl)) { gPlayers[i].name.assign((const char*)r.p + r.pos, nl); r.pos += nl; }
                else gPlayers[i].name = DefaultName(i);
            }
            if (r.has(1)) gUseJIT = (r.u8_() != 0);
            if (r.has(1)) gMultiCard = (r.u8_() != 0);
            if (gMultiCard)
            {
                for (int i = 0; i < gNumPlayers && i < kMaxPlayers; i++)
                {
                    gPlayerRomHashes[i] = r.has(8) ? r.u64_() : 0;
                    u32 rnl = r.has(4) ? r.u32_() : 0;
                    if (rnl > 0 && rnl <= 256 && r.need(rnl)) { gPlayerRomNames[i].assign((const char*)r.p + r.pos, rnl); r.pos += rnl; }
                    else gPlayerRomNames[i].clear();
                    u32 sl = r.has(4) ? r.u32_() : 0;
                    if (sl > 0 && sl <= kMaxSaveBytes && r.need(sl)) { gPlayerSaves[i].assign(r.p + r.pos, r.p + r.pos + sl); r.pos += sl; }
                    else gPlayerSaves[i].clear();
                }
            }
            ClientApplyPendingRomLocked();
            u64 expected = gPlayerRomHashes[gMultiCard ? gSlot : 0];
            sameRom = !expected || expected == gLocal.romHash;
        }
        if (!sameRom)
        {
            EndWithError("The host started the game with a different ROM than yours.");
            return false;
        }
        Log("lobby start: players=%d delay=%d jit=%d multicard=%d\n", gNumPlayers, gDelay, gUseJIT ? 1 : 0, gMultiCard ? 1 : 0);
        PushStatus("Loading game...");
        EnterSession();
        return true;
    }
    return true;
}

void ClientLobbyStep()
{
    ENetEvent ev;
    int r;
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        r = gHost ? enet_host_service(gHost, &ev, 5) : 0;
    }
    if (r > 0)
    {
        if (ev.type == ENET_EVENT_TYPE_CONNECT)
        {
            {
                std::lock_guard<std::mutex> nl(gNetMutex);
                DisableThrottle(gHostPeer);
                ClientSendHello();
            }
            Log("connected to host %s, hello sent\n", AddressToString(ev.peer->address).c_str());
            PushStatus("Connected, verifying files...");
        }
        else if (ev.type == ENET_EVENT_TYPE_DISCONNECT)
        {
            EndWithError("Disconnected from host.");
            return;
        }
        else if (ev.type == ENET_EVENT_TYPE_RECEIVE)
        {
            Reader rd(ev.packet->data, ev.packet->dataLength);
            ClientLobbyPacket(rd);
            enet_packet_destroy(ev.packet);
            if (gPhase != Phase::Lobby) return;
        }
    }

    if (gWelcomed) ClientRomStep();
    if (gWelcomed || gPhase != Phase::Lobby) return;

    auto now = Clock::now();
    auto elapsed = now - gConnectStart;
    std::lock_guard<std::mutex> nl(gNetMutex);
    if (now - gLastPunch >= 2s)
    {
        gLastPunch = now;
        SendPunch(gHostAddr, 1);
    }
    bool timed = (gConnectRetries == 0 && elapsed >= 6s) || (gConnectRetries == 1 && elapsed >= 12s);
    if (timed || gRetargetPending)
    {
        if (timed) gConnectRetries++;
        gRetargetPending = false;
        SendPunch(gHostAddr, 3);
        if (gHostPeer) enet_peer_reset(gHostPeer);
        gHostPeer = enet_host_connect(gHost, &gHostAddr, 2, 0);
        Log("retrying connection to %s (attempt %d)\n", AddressToString(gHostAddr).c_str(), gConnectRetries + 1);
    }
    if (elapsed > 20s)
        EndWithError("Could not reach host. Check the Room ID / address and make sure the host opened the lobby first.");
}

void NetStep()
{
    ENetSocket sock = ENET_SOCKET_NULL;
    bool got = false;
    {
        std::unique_lock<std::mutex> lk(gNetMutex);
        if (gHost) sock = gHost->socket;
        ENetEvent ev;
        while (gHost && enet_host_service(gHost, &ev, 0) > 0)
        {
            got = true;
            if (ev.type == ENET_EVENT_TYPE_RECEIVE)
            {
                std::vector<u8> buf(ev.packet->data, ev.packet->data + ev.packet->dataLength);
                ENetPeer* peer = ev.peer;
                enet_packet_destroy(ev.packet);
                lk.unlock();
                HandlePacket(peer, buf.data(), buf.size());
                lk.lock();
            }
            else if (ev.type == ENET_EVENT_TYPE_DISCONNECT)
            {
                if (ev.peer == gHostPeer) gHostPeer = nullptr;
                for (int i = 1; i < kMaxPlayers; i++)
                    if (gClientPeers[i] == ev.peer) gClientPeers[i] = nullptr;
                Log("peer disconnected\n");
                gPeerLost = true;
                gInCV.notify_all();
                PushSimple(Event::PeerLost);
            }
            else if (ev.type == ENET_EVENT_TYPE_CONNECT)
            {
                enet_peer_disconnect(ev.peer, 0);
            }
        }
    }
    if (!got)
    {
        if (sock != ENET_SOCKET_NULL)
        {
            enet_uint32 cond = ENET_SOCKET_WAIT_RECEIVE;
            enet_socket_wait(sock, &cond, 1);
        }
        else
            std::this_thread::sleep_for(1ms);
    }
}

void ServiceThread()
{
    gNextTick = Clock::now();
    gTick = 0;
    while (gRun)
    {
        Phase ph = gPhase.load();
        if (ph == Phase::Lobby)
        {
            if (gIsHost) HostLobbyStep();
            else ClientLobbyStep();
        }
        else if (ph == Phase::Started)
            NetStep();
        else
            std::this_thread::sleep_for(5ms);
    }
}

void ResetState()
{
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        for (int i = 0; i < kMaxPlayers; i++)
        {
            gPlayers[i] = PlayerInfo();
            gPlayerArch[i] = 0;
            gPlayerSaves[i].clear();
            gPlayerRomHashes[i] = 0;
            gPlayerRomNames[i].clear();
        }
        gConnected = 0;
        gPubIp.clear();
        gPubPort = 0;
        gRosterDirty = false;
    }
    {
        std::lock_guard<std::mutex> lk(gHashMutex);
        gHostHashes.clear();
        for (auto& m : gClientHashes) m.clear();
    }
    {
        std::lock_guard<std::mutex> lk(gEventMutex);
        gEvents.clear();
    }
    {
        std::lock_guard<std::mutex> lk(gStunMutex);
        gStunIp.clear();
        gStunPort = 0;
    }
    gPunchTargets.clear();
    gStunDone = false;
    gStartRequested = false;
    gVerifyRequested = false;
    gRomLobby = false;
    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        for (auto& rom : gRoms) rom = RomInfo();
        gRomPending = false;
        gPendingRom = LocalInfo();
        gLocalRomResults.clear();
        gStartAfterVerify = false;
    }
    gActive = false;
    gGo = false;
    gReadyCount = 0;
    gPeerLost = false;
    gAbortRequested = false;
    gLagAlertSlot = -1;
    gDesyncCount = 0;
    gLastDesyncFrame = 0;
    gSlot = 0;
    gWelcomed = false;
    gConnectRetries = 0;
    gRetargetPending = false;
    gHostPeer = nullptr;
    for (auto& p : gClientPeers) p = nullptr;
}

}

void SetLogFile(const std::string& path)
{
    std::lock_guard<std::mutex> lk(gLogMutex);
    if (gLogFile) { fclose(gLogFile); gLogFile = nullptr; }
    gLogPath = path;
    if (!path.empty())
        gLogFile = fopen(path.c_str(), "w");
}

void SetLogCallback(void (*cb)(const char* line))
{
    std::lock_guard<std::mutex> lk(gLogMutex);
    gLogCallback = cb;
}

void Log(const char* fmt, ...)
{
    char text[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    std::lock_guard<std::mutex> lk(gLogMutex);
    auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    if (gLogFile)
    {
        fprintf(gLogFile, "[%lld] %s", (long long)now, text);
        fflush(gLogFile);
    }
    if (gLogCallback) gLogCallback(text);
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "melonDS-netplay", "%s", text);
#endif
}

bool DiscoverPublicEndpoint(std::string& outIp, u16& outPort, u16& outLocalPort)
{
    EnsureENet();
    struct StunHost { const char* host; u16 port; };
    const StunHost servers[] = { {"stun.l.google.com", 19302}, {"stun.cloudflare.com", 3478}, {"stun1.l.google.com", 19302} };

    for (const auto& srv : servers)
    {
        ENetSocket sock = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
        if (sock == ENET_SOCKET_NULL) continue;
        ENetAddress bindAddr{};
        bindAddr.host = ENET_HOST_ANY;
        bindAddr.port = 0;
        ENetAddress local{};
        ENetAddress dst{};
        if (enet_socket_bind(sock, &bindAddr) != 0 || enet_socket_get_address(sock, &local) != 0 ||
            enet_address_set_host(&dst, srv.host) != 0)
        {
            enet_socket_destroy(sock);
            continue;
        }
        dst.port = srv.port;
        ENetBuffer out;
        out.data = (void*)kStunRequest;
        out.dataLength = sizeof(kStunRequest);
        enet_socket_send(sock, &dst, &out, 1);

        bool ok = false;
        auto deadline = Clock::now() + 800ms;
        while (!ok && Clock::now() < deadline)
        {
            enet_uint32 cond = ENET_SOCKET_WAIT_RECEIVE;
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            if (enet_socket_wait(sock, &cond, (enet_uint32)std::max<long long>(left, 1)) != 0) break;
            if (!(cond & ENET_SOCKET_WAIT_RECEIVE)) continue;
            u8 resp[512];
            ENetBuffer in;
            in.data = resp;
            in.dataLength = sizeof(resp);
            ENetAddress from{};
            int n = enet_socket_receive(sock, &from, &in, 1);
            if (n > 0 && ParseStunBindingResponse(resp, (size_t)n, outIp, outPort))
                ok = true;
        }
        enet_socket_destroy(sock);
        if (ok)
        {
            outLocalPort = local.port;
            Log("stun: public endpoint %s:%u (local port %u)\n", outIp.c_str(), outPort, outLocalPort);
            return true;
        }
    }
    return false;
}

bool StartHost(const LocalInfo& local, const HostOptions& opts, std::string& error)
{
    if (gPhase != Phase::Idle) { error = "A multiplayer session is already running."; return false; }
    EnsureENet();
    ResetState();

    gIsHost = true;
    gLocal = local;
    gPort = opts.port > 0 ? opts.port : kDefaultPort;
    gMaxPlayers = std::clamp(opts.maxPlayers, 2, kMaxPlayers);
    gNumPlayers = gMaxPlayers;
    gPassHash = HashPassword(opts.password);
    gMultiCard = opts.multiCard;
    gAutoDelay = opts.delay <= 0;
    gDelay = gAutoDelay ? ((gNumPlayers >= 3) ? 4 : 3) : std::clamp(opts.delay, 1, 30);
    gForceJit = opts.forceJit;
    gUseJIT = (gForceJit < 0) ? true : (gForceJit != 0);

    gRoomId.clear();
    for (char ch : opts.roomId)
    {
        if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))
        {
            if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
            gRoomId.push_back(ch);
            if (gRoomId.size() >= 4) break;
        }
    }
    if (gRoomId.empty())
    {
        std::random_device rd;
        gRoomId = std::to_string(1000 + (int)(rd() % 9000));
    }

    {
        std::lock_guard<std::mutex> lk(gStateMutex);
        gPlayers[0].connected = true;
        gPlayers[0].name = local.name.empty() ? DefaultName(0) : local.name;
        gPlayers[0].avatar = local.avatar;
        gPlayerArch[0] = LocalArch();
        gPlayerSaves[0] = local.save;
        SetSlotRomLocked(0, local.romHash, local.romSize, local.romName);
        gRoms[0].aware = true;
        gConnected = 1;
    }
    gRomLobby = true;

    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        ENetAddress addr{};
        addr.host = ENET_HOST_ANY;
        addr.port = (enet_uint16)gPort;
        gHost = enet_host_create(&addr, kMaxPlayers, 2, 0, 0);
        if (!gHost)
        {
            error = "Could not open the multiplayer port " + std::to_string(gPort) + " (is another session still running?).";
            return false;
        }
        gHost->intercept = StunIntercept;
        SendStunProbe("stun.l.google.com", 19302);
        SendStunProbe("stun.cloudflare.com", 3478);
    }

    Log("NetSync start: mode=host port=%d room=%s maxPlayers=%d multicard=%d arch=%s\n",
        gPort, gRoomId.c_str(), gMaxPlayers, gMultiCard ? 1 : 0, ArchName(LocalArch()));
    Log("hashes rom=%016llX b7=%016llX b9=%016llX fw=%016llX save=%zu\n",
        (unsigned long long)local.romHash, (unsigned long long)local.bios7Hash, (unsigned long long)local.bios9Hash,
        (unsigned long long)local.fwHash, local.save.size());

    gPhase = Phase::Lobby;
    gRun = true;
    gThread = std::thread(ServiceThread);
    PushSimple(Event::Roster);
    return true;
}

bool StartClient(const LocalInfo& local, const ClientOptions& opts, std::string& error)
{
    if (gPhase != Phase::Idle) { error = "A multiplayer session is already running."; return false; }
    EnsureENet();
    ResetState();

    gIsHost = false;
    gLocal = local;
    gPassHash = HashPassword(opts.password);

    std::string addrStr = opts.address;
    int port = opts.port > 0 ? opts.port : kDefaultPort;
    std::string decIp;
    u16 decPort = 0;
    if (DecodeRoomID(addrStr, decIp, decPort))
    {
        addrStr = decIp;
        if (decPort) port = decPort;
    }
    else
    {
        size_t colon = addrStr.rfind(':');
        if (colon != std::string::npos && addrStr.find(':') == colon)
        {
            int cp = atoi(addrStr.c_str() + colon + 1);
            if (cp > 0 && cp <= 65535) port = cp;
            addrStr = addrStr.substr(0, colon);
        }
    }
    if (addrStr.empty()) { error = "No Room ID or host address provided."; return false; }

    std::lock_guard<std::mutex> nl(gNetMutex);
    if (opts.localPort > 0)
    {
        ENetAddress bindAddr{};
        bindAddr.host = ENET_HOST_ANY;
        bindAddr.port = (enet_uint16)opts.localPort;
        gHost = enet_host_create(&bindAddr, 1, 2, 0, 0);
    }
    if (!gHost) gHost = enet_host_create(nullptr, 1, 2, 0, 0);
    if (!gHost) { error = "Could not create network client."; return false; }

    gHostAddr = ENetAddress{};
    if (enet_address_set_host(&gHostAddr, addrStr.c_str()) != 0)
    {
        enet_host_destroy(gHost);
        gHost = nullptr;
        error = "Could not resolve host address \"" + addrStr + "\".";
        return false;
    }
    gHostAddr.port = (enet_uint16)port;
    SendPunch(gHostAddr, 3);
    gHostPeer = enet_host_connect(gHost, &gHostAddr, 2, 0);
    if (!gHostPeer)
    {
        enet_host_destroy(gHost);
        gHost = nullptr;
        error = "Could not initiate connection to host.";
        return false;
    }

    Log("NetSync start: mode=client addr=%s arch=%s\n", AddressToString(gHostAddr).c_str(), ArchName(LocalArch()));
    Log("hashes rom=%016llX b7=%016llX b9=%016llX fw=%016llX save=%zu\n",
        (unsigned long long)local.romHash, (unsigned long long)local.bios7Hash, (unsigned long long)local.bios9Hash,
        (unsigned long long)local.fwHash, local.save.size());

    gConnectStart = Clock::now();
    gLastPunch = gConnectStart;
    gPhase = Phase::Lobby;
    gRun = true;
    gThread = std::thread(ServiceThread);
    PushStatus("Connecting to host...");
    return true;
}

Phase GetPhase() { return gPhase.load(); }
bool IsHost() { return gIsHost; }

std::vector<Event> PollEvents()
{
    std::lock_guard<std::mutex> lk(gEventMutex);
    std::vector<Event> out;
    out.swap(gEvents);
    return out;
}

std::string RoomId() { return gRoomId; }

int ConnectedCount()
{
    std::lock_guard<std::mutex> lk(gStateMutex);
    if (gIsHost) return gConnected;
    int n = 0;
    for (const auto& p : gPlayers) if (p.connected) n++;
    return n;
}

int MaxPlayers() { return gMaxPlayers; }

std::array<PlayerInfo, kMaxPlayers> Roster()
{
    std::lock_guard<std::mutex> lk(gStateMutex);
    std::array<PlayerInfo, kMaxPlayers> out;
    for (int i = 0; i < kMaxPlayers; i++) out[i] = gPlayers[i];
    return out;
}

bool GetPublicEndpoint(std::string& ip, u16& port)
{
    std::lock_guard<std::mutex> lk(gStateMutex);
    if (gPubIp.empty() || gPubPort == 0) return false;
    ip = gPubIp;
    port = gPubPort;
    return true;
}

void AddPunchTarget(const std::string& ip, int port)
{
    if (!gIsHost || port <= 0 || port > 65535) return;
    ENetAddress dst{};
    if (enet_address_set_host(&dst, ip.c_str()) != 0) return;
    dst.port = (enet_uint16)port;
    std::lock_guard<std::mutex> nl(gNetMutex);
    if (!gHost) return;
    gPunchTargets.push_back({dst, Clock::now() + 15s});
    SendPunch(dst, 3);
}

void RetargetClient(const std::string& ip, int port)
{
    if (gIsHost || port <= 0 || port > 65535) return;
    ENetAddress dst{};
    if (enet_address_set_host(&dst, ip.c_str()) != 0) return;
    dst.port = (enet_uint16)port;
    std::lock_guard<std::mutex> nl(gNetMutex);
    gHostAddr = dst;
    gRetargetPending = true;
}

void RequestStart()
{
    if (gIsHost) gStartRequested = true;
}

bool RomLobby() { return gRomLobby; }
bool LobbyMultiCard() { return gMultiCard; }
int LocalSlot() { return gSlot; }

std::array<RomInfo, kMaxPlayers> Roms()
{
    std::lock_guard<std::mutex> lk(gStateMutex);
    std::array<RomInfo, kMaxPlayers> out;
    for (int i = 0; i < kMaxPlayers; i++) out[i] = gRoms[i];
    return out;
}

void RequestVerify()
{
    if (gRomLobby) gVerifyRequested = true;
}

void ReportRoms(u32 id, u8 have)
{
    std::lock_guard<std::mutex> lk(gStateMutex);
    gLocalRomResults.push_back({id, have});
}

bool ChangeRom(u64 hash, u32 size, const std::string& name, const std::vector<u8>& save)
{
    std::lock_guard<std::mutex> lk(gStateMutex);
    if (gPhase != Phase::Lobby || !gRomLobby) return false;
    gPendingRom.romHash = hash;
    gPendingRom.romSize = size;
    gPendingRom.romName = name;
    gPendingRom.save = save;
    gRomPending = true;
    return true;
}

void SendChat(const std::string& raw)
{
    std::string msg = TruncateUtf8(Trim(raw), 160);
    if (msg.empty()) return;
    auto now = Clock::now();
    if (now - gLastChatSent < 350ms) return;
    gLastChatSent = now;

    if (gIsHost)
    {
        std::string sender = gLocal.name.empty() ? "Host" : gLocal.name;
        EmitChat(sender, msg);
        Writer w;
        w.u8_(Msg_Chat);
        w.str(sender);
        w.str(msg);
        std::lock_guard<std::mutex> nl(gNetMutex);
        SendToClients(w, true);
        if (gHost) enet_host_flush(gHost);
    }
    else
    {
        Writer w;
        w.u8_(Msg_Chat);
        w.str(msg);
        std::lock_guard<std::mutex> nl(gNetMutex);
        SendTo(gHostPeer, w, true);
        if (gHost) enet_host_flush(gHost);
    }
}

void SendChatMedia(const std::string& format, const std::vector<u8>& data)
{
    if (data.empty() || data.size() > kMaxChatMediaBytes) return;
    auto now = Clock::now();
    if (now - gLastChatSent < 500ms) return;
    gLastChatSent = now;

    if (gIsHost)
    {
        std::string sender = gLocal.name.empty() ? "Host" : gLocal.name;
        Writer w;
        w.u8_(Msg_ChatMedia);
        w.str(sender);
        w.str(format);
        w.blob(data);
        {
            std::lock_guard<std::mutex> nl(gNetMutex);
            SendToClients(w, true);
            if (gHost) enet_host_flush(gHost);
        }
        std::vector<u8> copy = data;
        EmitChatMedia(sender, format, std::move(copy));
    }
    else
    {
        Writer w;
        w.u8_(Msg_ChatMedia);
        w.str(format);
        w.blob(data);
        std::lock_guard<std::mutex> nl(gNetMutex);
        SendTo(gHostPeer, w, true);
        if (gHost) enet_host_flush(gHost);
    }
}

SessionInfo Info()
{
    SessionInfo info;
    std::lock_guard<std::mutex> lk(gStateMutex);
    info.numPlayers = gNumPlayers;
    info.localSlot = gSlot;
    info.delay = gDelay;
    info.jit = gUseJIT;
    info.multiCard = gMultiCard;
    for (int i = 0; i < kMaxPlayers; i++)
    {
        info.names[i] = gPlayers[i].name.empty() ? DefaultName(i) : gPlayers[i].name;
        info.saves[i] = gPlayerSaves[i];
        info.romHashes[i] = gPlayerRomHashes[i];
        info.romNames[i] = gPlayerRomNames[i];
    }
    return info;
}

bool Active() { return gActive.load(); }

bool WaitAndGo(std::string& error)
{
    if (!Active()) return true;

    if (!gIsHost)
    {
        Writer w; w.u8_(Msg_Ready);
        std::lock_guard<std::mutex> nl(gNetMutex);
        SendTo(gHostPeer, w, true);
        if (gHost) enet_host_flush(gHost);
        Log("READY sent\n");
        return true;
    }

    auto waitStart = Clock::now();
    while (gReadyCount < gNumPlayers - 1)
    {
        if (gAbortRequested) { error = "Canceled."; return false; }
        if (gPeerLost) { error = "A player disconnected before launch."; return false; }
        if (Clock::now() - waitStart > 15s) { error = "Timed out waiting for players to start."; return false; }
        std::this_thread::sleep_for(5ms);
    }

    {
        Writer w; w.u8_(Msg_Go);
        std::lock_guard<std::mutex> nl(gNetMutex);
        SendToClients(w, true);
        if (gHost) enet_host_flush(gHost);
    }
    Log("GO sent\n");
    gGo = true;
    gInCV.notify_all();
    return true;
}

void FrameInput(int inst, u32 frame, u32& keymask, bool& touching, u16& tx, u16& ty, bool& mic)
{
    if (!Active()) return;
    if (inst < 0 || inst >= gNumPlayers) return;

    if (frame == 0 && inst == 0)
    {
        std::unique_lock<std::mutex> lk(gInMutex);
        gInCV.wait(lk, []() { return gGo.load() || gPeerLost.load(); });
    }

    if (inst == gSlot)
    {
        u32 target = frame + gDelay;
        u16 key = (u16)(keymask & 0xFFF);
        u8 touch = (touching ? 1 : 0) | (mic ? 2 : 0);
        StoreInput(inst, target, key, touch, tx, ty);
        BroadcastInputBatch(inst, target, nullptr, false);
    }

    auto waitStart = Clock::now();
    int resendCount = 0;
    bool logged = false;
    std::unique_lock<std::mutex> lk(gInMutex);
    for (;;)
    {
        InputRec& r = gInputs[inst][frame % kRing];
        if (r.Valid && r.Frame == frame)
        {
            keymask = r.Key;
            touching = (r.Touch & 1) != 0;
            mic = (r.Touch & 2) != 0;
            tx = r.X; ty = r.Y;
            r.Valid = 0;
            {
                static double sWaitMs[kMaxPlayers] = {};
                static int sWaitCnt[kMaxPlayers] = {};
                static double sMaxMs[kMaxPlayers] = {};
                double ms = std::chrono::duration<double, std::milli>(Clock::now() - waitStart).count();
                sWaitMs[inst] += ms;
                if (ms > 2.0) sWaitCnt[inst]++;
                if (ms > sMaxMs[inst]) sMaxMs[inst] = ms;
                if (inst == 0 && (frame % 600) == 0)
                {
                    Log("WAITSTATS f=%u (ms / #waits>2ms / max ms): %.0f/%d/%.0f | %.0f/%d/%.0f | %.0f/%d/%.0f | %.0f/%d/%.0f\n", frame,
                        sWaitMs[0], sWaitCnt[0], sMaxMs[0], sWaitMs[1], sWaitCnt[1], sMaxMs[1],
                        sWaitMs[2], sWaitCnt[2], sMaxMs[2], sWaitMs[3], sWaitCnt[3], sMaxMs[3]);
                    for (int i = 0; i < kMaxPlayers; i++) { sWaitMs[i] = 0; sWaitCnt[i] = 0; sMaxMs[i] = 0; }
                }
            }
            return;
        }
        if (gPeerLost)
        {
            keymask = 0xFFF; touching = false; mic = false;
            return;
        }
        gInCV.wait_for(lk, 10ms);
        auto waited = Clock::now() - waitStart;
        auto nextReqAt = (resendCount < 15)
            ? std::chrono::milliseconds(20 * (resendCount + 1))
            : std::chrono::milliseconds(300 + 100 * (resendCount - 14));
        if (waited > nextReqAt)
        {
            resendCount++;
            lk.unlock();
            Writer w; w.u8_(Msg_ResendReq); w.u8_((u8)inst); w.u32_(frame);
            {
                std::lock_guard<std::mutex> nl(gNetMutex);
                ENetPeer* dst = gIsHost ? gClientPeers[inst] : gHostPeer;
                SendTo(dst, w, false);
                if (gHost) enet_host_flush(gHost);
            }
            lk.lock();
        }
        if (!logged && waited > 1500ms)
        {
            Log("instance %d stalled waiting for input of frame %u\n", inst, frame);
            gLagAlertSlot.store(inst);
            logged = true;
        }
    }
}

void ReportRAMHash(int inst, u32 frame, u32 hash)
{
    if (!Active()) return;
    inst &= 0x7F;

    if (!gIsHost)
    {
        Writer w; w.u8_(Msg_Hash); w.u8_((u8)inst); w.u32_(frame); w.u32_(hash);
        std::lock_guard<std::mutex> nl(gNetMutex);
        SendTo(gHostPeer, w, true);
        return;
    }

    u64 key = ((u64)inst << 32) | frame;
    std::lock_guard<std::mutex> lk(gHashMutex);
    gHostHashes[key] = hash;
    if (gHostHashes.size() > 1024)
        gHostHashes.erase(gHostHashes.begin());

    for (int slot = 1; slot < gNumPlayers; slot++)
    {
        auto it = gClientHashes[slot].find(key);
        if (it != gClientHashes[slot].end())
        {
            u32 clientHash = it->second;
            gClientHashes[slot].erase(it);
            CompareHashPairLocked(slot, inst, frame, hash, clientHash);
        }
    }
}

bool Aborted() { return gPeerLost.load(); }
int ConsumeLagSlot() { return gLagAlertSlot.exchange(-1); }
u32 DesyncCount() { return gDesyncCount.load(); }

std::string StatusText()
{
    if (!Active()) return "";
    std::string s = gIsHost ? "Netplay Host" : ("Netplay Player " + std::to_string(gSlot + 1));
    if (gPeerLost) s += " - DISCONNECTED";
    else if (gDesyncCount) s += " - DESYNC (" + std::to_string(gDesyncCount.load()) + ")";
    return s;
}

void Abort()
{
    gAbortRequested = true;
    gPeerLost = true;
    gGo = true;
    gInCV.notify_all();
}

void Stop()
{
    if (gPhase == Phase::Idle && !gThread.joinable()) return;
    Abort();
    gRun = false;
    if (gThread.joinable()) gThread.join();
    {
        std::lock_guard<std::mutex> nl(gNetMutex);
        if (gHost)
        {
            if (gHostPeer) enet_peer_disconnect_now(gHostPeer, 0);
            for (auto& p : gClientPeers)
                if (p) enet_peer_disconnect_now(p, 0);
            enet_host_flush(gHost);
            enet_host_destroy(gHost);
            gHost = nullptr;
        }
        gHostPeer = nullptr;
        for (auto& p : gClientPeers) p = nullptr;
        gPunchTargets.clear();
    }
    gActive = false;
    gPhase = Phase::Idle;
    Log("stopped\n");
    std::lock_guard<std::mutex> lk(gLogMutex);
    if (gLogFile) { fclose(gLogFile); gLogFile = nullptr; }
}

}
