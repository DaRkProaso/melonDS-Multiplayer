// Netplay session: lobby, handshake and lockstep input exchange, wire-compatible with the PC version.
#ifndef NETPLAY_SESSION_H
#define NETPLAY_SESSION_H

#include <array>
#include <string>
#include <vector>
#include "NetplayProtocol.h"

namespace Netplay
{

struct LocalInfo
{
    std::string name;
    std::vector<u8> avatar;
    u64 romHash = 0;
    u32 romSize = 0;
    std::string romName;
    u64 bios7Hash = 0, bios9Hash = 0, fwHash = 0;
    std::vector<u8> save;
};

struct HostOptions
{
    int port = kDefaultPort;
    int maxPlayers = kMaxPlayers;
    std::string roomId;
    std::string password;
    bool multiCard = false;
    int delay = 0;
    int forceJit = -1;
};

struct ClientOptions
{
    std::string address;
    int port = kDefaultPort;
    std::string password;
    int localPort = 0;
};

enum class Phase { Idle, Lobby, Started, Ended };

struct PlayerInfo
{
    bool connected = false;
    std::string name;
    int pingMs = -1;
    std::vector<u8> avatar;
};

struct RomInfo
{
    u64 hash = 0;
    u32 size = 0;
    std::string name;
    u8 status = Rom_Unknown;
    u8 have = 0;
    bool aware = false;
};

struct Event
{
    enum Type
    {
        Status,
        Roster,
        Chat,
        ChatMedia,
        PublicEndpoint,
        LobbyStarted,
        Error,
        PeerLost,
        Desync,
        RomState,
        RomVerify,
        StartBlocked,
    };
    Type type;
    std::string text;
    std::string sender;
    std::string format;
    std::vector<u8> data;
    int value = 0;
};

struct SessionInfo
{
    int numPlayers = 0;
    int localSlot = 0;
    int delay = 0;
    bool jit = true;
    bool multiCard = false;
    std::string names[kMaxPlayers];
    std::vector<u8> saves[kMaxPlayers];
    u64 romHashes[kMaxPlayers] = {};
    std::string romNames[kMaxPlayers];
};

void SetLogFile(const std::string& path);
void SetLogCallback(void (*cb)(const char* line));
void Log(const char* fmt, ...);

bool DiscoverPublicEndpoint(std::string& outIp, u16& outPort, u16& outLocalPort);

bool StartHost(const LocalInfo& local, const HostOptions& opts, std::string& error);
bool StartClient(const LocalInfo& local, const ClientOptions& opts, std::string& error);

Phase GetPhase();
bool IsHost();
std::vector<Event> PollEvents();

std::string RoomId();
int ConnectedCount();
int MaxPlayers();
std::array<PlayerInfo, kMaxPlayers> Roster();
bool GetPublicEndpoint(std::string& ip, u16& port);
void AddPunchTarget(const std::string& ip, int port);
void RetargetClient(const std::string& ip, int port);
void RequestStart();
bool RomLobby();
bool LobbyMultiCard();
int LocalSlot();
std::array<RomInfo, kMaxPlayers> Roms();
void RequestVerify();
void ReportRoms(u32 id, u8 have);
bool ChangeRom(u64 hash, u32 size, const std::string& name, const std::vector<u8>& save);
void SendChat(const std::string& text);
void SendChatMedia(const std::string& format, const std::vector<u8>& data);

SessionInfo Info();
bool Active();
bool WaitAndGo(std::string& error);
void FrameInput(int inst, u32 frame, u32& keymask, bool& touching, u16& tx, u16& ty, bool& mic);
void ReportRAMHash(int inst, u32 frame, u32 hash);
bool Aborted();
int ConsumeLagSlot();
u32 DesyncCount();
std::string StatusText();

void Abort();
void Stop();

}

#endif
