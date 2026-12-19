// Netplay wire protocol, byte-compatible with the PC version (NetSync).
#ifndef NETPLAY_PROTOCOL_H
#define NETPLAY_PROTOCOL_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace Netplay
{

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s16 = std::int16_t;

constexpr u32 kMagic = 0x434E5953;
constexpr u32 kVersion = 11;
constexpr int kMaxPlayers = 4;
constexpr u32 kMaxSaveBytes = 16 * 1024 * 1024;
constexpr u32 kMaxChatMediaBytes = 1024 * 1024;
constexpr u32 kMaxAvatarBytes = 16384;
constexpr int kRing = 4096;
constexpr int kRedundantFrames = 16;
constexpr int kDefaultPort = 7090;
constexpr int kLanDiscoveryPort = 7091;
constexpr int kHashInterval = 120;
constexpr const char* kDefaultLobbyUrl = "http://92.5.184.40:8787";

enum MsgType : u8
{
    Msg_Hello = 1,
    Msg_Welcome,
    Msg_Reject,
    Msg_Go,
    Msg_InputBatch,
    Msg_Hash,
    Msg_Desync,
    Msg_Ready,
    Msg_ResendReq,
    Msg_LobbyStart,
    Msg_Ping,
    Msg_Pong,
    Msg_LobbyState,
    Msg_Chat,
    Msg_ChatMedia,
    Msg_RomChange,
    Msg_RomState,
    Msg_RomVerify,
    Msg_RomResult,
};

enum RomStatus : u8
{
    Rom_Unknown = 0,
    Rom_Checking,
    Rom_OK,
    Rom_Bad,
    Rom_NoAnswer,
    Rom_Legacy,
};

inline u8 LocalArch()
{
#if defined(__x86_64__) || defined(_M_X64)
    return 1;
#elif defined(__aarch64__) || defined(_M_ARM64)
    return 2;
#else
    return 0;
#endif
}

inline const char* ArchName(u8 a)
{
    switch (a) { case 1: return "x86_64"; case 2: return "arm64"; default: return "other"; }
}

struct Writer
{
    std::vector<u8> b;
    void u8_(u8 v) { b.push_back(v); }
    void u16_(u16 v) { b.push_back(v & 0xFF); b.push_back(v >> 8); }
    void u32_(u32 v) { for (int i = 0; i < 4; i++) b.push_back((v >> (8 * i)) & 0xFF); }
    void u64_(u64 v) { for (int i = 0; i < 8; i++) b.push_back((v >> (8 * i)) & 0xFF); }
    void bytes(const u8* d, size_t n) { b.insert(b.end(), d, d + n); }
    void str(const std::string& s) { u32_((u32)s.size()); bytes((const u8*)s.data(), s.size()); }
    void blob(const std::vector<u8>& v) { u32_((u32)v.size()); if (!v.empty()) bytes(v.data(), v.size()); }
};

struct Reader
{
    const u8* p; size_t n; size_t pos = 0; bool ok = true;
    Reader(const u8* d, size_t len) : p(d), n(len) {}
    bool has(size_t k) const { return pos + k <= n; }
    bool need(size_t k) { if (pos + k > n) { ok = false; return false; } return true; }
    u8 u8_() { if (!need(1)) return 0; return p[pos++]; }
    u16 u16_() { if (!need(2)) return 0; u16 v = (u16)(p[pos] | (p[pos + 1] << 8)); pos += 2; return v; }
    u32 u32_() { if (!need(4)) return 0; u32 v = 0; for (int i = 0; i < 4; i++) v |= (u32)p[pos + i] << (8 * i); pos += 4; return v; }
    u64 u64_() { if (!need(8)) return 0; u64 v = 0; for (int i = 0; i < 8; i++) v |= (u64)p[pos + i] << (8 * i); pos += 8; return v; }
    bool str(std::string& out, u32 maxLen)
    {
        u32 len = has(4) ? u32_() : 0;
        if (len == 0 || len > maxLen || !need(len)) return false;
        out.assign((const char*)p + pos, len);
        pos += len;
        return true;
    }
    bool blob(std::vector<u8>& out, u32 maxLen)
    {
        u32 len = has(4) ? u32_() : 0;
        if (len == 0 || len > maxLen || !need(len)) return false;
        out.assign(p + pos, p + pos + len);
        pos += len;
        return true;
    }
};

inline u64 HashBytes(const u8* data, size_t size)
{
    u64 h = 1469598103934665603ULL;
    for (size_t i = 0; i < size; i++) { h ^= data[i]; h *= 1099511628211ULL; }
    return h ^ (u64)size;
}

inline u64 HashPassword(const std::string& pass)
{
    if (pass.empty()) return 0;
    u64 h = 1469598103934665603ULL ^ 0x4D504453ULL;
    for (unsigned char c : pass) { h ^= c; h *= 1099511628211ULL; }
    return h ? h : 1;
}

inline u32 HashMainRAM(const u8* ram, u32 sizeBytes)
{
    u64 h = 14695981039346656037ULL;
    u32 count = sizeBytes / 8;
    for (u32 i = 0; i < count; i++)
    {
        u64 w;
        std::memcpy(&w, ram + i * 8, 8);
        h ^= w;
        h *= 1099511628211ULL;
    }
    return (u32)(h ^ (h >> 32));
}

std::string EncodeRoomID(u32 ipHostOrder, u16 port);
bool DecodeRoomID(const std::string& text, std::string& outIp, u16& outPort);

constexpr u8 kStunRequest[20] = {
    0x00, 0x01, 0x00, 0x00,
    0x21, 0x12, 0xA4, 0x42,
    0x4D, 0x50, 0x44, 0x53, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08
};
bool ParseStunBindingResponse(const u8* p, size_t len, std::string& outIp, u16& outPort);

}

#endif
