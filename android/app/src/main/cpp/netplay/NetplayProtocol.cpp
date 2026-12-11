// Netplay wire protocol, byte-compatible with the PC version (NetSync).
#include "NetplayProtocol.h"

namespace Netplay
{

static const char kCrockford[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
static const u64 kRoomMask = 0x5A3C96E1B472D8ULL;

static std::string IPv4ToString(u32 ipHostOrder)
{
    return std::to_string((ipHostOrder >> 24) & 0xFF) + "." + std::to_string((ipHostOrder >> 16) & 0xFF) + "." +
           std::to_string((ipHostOrder >> 8) & 0xFF) + "." + std::to_string(ipHostOrder & 0xFF);
}

std::string EncodeRoomID(u32 ipHostOrder, u16 port)
{
    u8 bytes[7] = {
        (u8)((ipHostOrder >> 24) & 0xFF), (u8)((ipHostOrder >> 16) & 0xFF),
        (u8)((ipHostOrder >> 8) & 0xFF),  (u8)(ipHostOrder & 0xFF),
        (u8)((port >> 8) & 0xFF),         (u8)(port & 0xFF),
        0
    };
    u8 crc = 0x5D;
    for (int i = 0; i < 6; i++) crc = (u8)((crc * 31) ^ bytes[i]);
    bytes[6] = crc;

    u64 v = 0;
    for (int i = 0; i < 7; i++) v = (v << 8) | bytes[i];
    v ^= kRoomMask;

    char chars[12];
    for (int i = 11; i >= 0; i--)
    {
        chars[i] = kCrockford[v & 31];
        v >>= 5;
    }
    std::string out = "MP-";
    out.append(chars, 4); out.push_back('-');
    out.append(chars + 4, 4); out.push_back('-');
    out.append(chars + 8, 4);
    return out;
}

bool DecodeRoomID(const std::string& text, std::string& outIp, u16& outPort)
{
    std::string clean;
    for (char ch : text)
    {
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        if (ch == 'I' || ch == 'L') ch = '1';
        if (ch == 'O') ch = '0';
        if (ch == '-' || ch == ' ' || ch == '\t') continue;
        clean.push_back(ch);
    }
    if (clean.size() == 14 && clean[0] == 'M' && clean[1] == 'P')
        clean = clean.substr(2);
    if (clean.size() != 12) return false;

    u64 v = 0;
    for (char ch : clean)
    {
        const char* p = std::strchr(kCrockford, ch);
        if (!p || !*p) return false;
        v = (v << 5) | (u64)(p - kCrockford);
    }
    v ^= kRoomMask;

    u8 bytes[7];
    for (int i = 6; i >= 0; i--) { bytes[i] = (u8)(v & 0xFF); v >>= 8; }
    u8 crc = 0x5D;
    for (int i = 0; i < 6; i++) crc = (u8)((crc * 31) ^ bytes[i]);
    if (crc != bytes[6]) return false;

    outPort = (u16)((bytes[4] << 8) | bytes[5]);
    outIp = std::to_string(bytes[0]) + "." + std::to_string(bytes[1]) + "." +
            std::to_string(bytes[2]) + "." + std::to_string(bytes[3]);
    return true;
}

bool ParseStunBindingResponse(const u8* p, size_t len, std::string& outIp, u16& outPort)
{
    if (!p || len < 20) return false;
    if (p[0] != 0x01 || p[1] != 0x01) return false;
    if (p[4] != 0x21 || p[5] != 0x12 || p[6] != 0xA4 || p[7] != 0x42) return false;
    size_t pos = 20;
    while (pos + 4 <= len)
    {
        u16 atype = (u16)((p[pos] << 8) | p[pos + 1]);
        u16 alen = (u16)((p[pos + 2] << 8) | p[pos + 3]);
        pos += 4;
        if (pos + alen > len) break;
        if ((atype == 0x0020 || atype == 0x0001) && alen >= 8 && p[pos + 1] == 0x01)
        {
            u16 port = (u16)((p[pos + 2] << 8) | p[pos + 3]);
            u32 ip = ((u32)p[pos + 4] << 24) | ((u32)p[pos + 5] << 16) | ((u32)p[pos + 6] << 8) | p[pos + 7];
            if (atype == 0x0020) { port ^= 0x2112; ip ^= 0x2112A442U; }
            outPort = port;
            outIp = IPv4ToString(ip);
            return true;
        }
        pos += (alen + 3) & ~3;
    }
    return false;
}

}
