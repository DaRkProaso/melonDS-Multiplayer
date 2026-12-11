// Lockstep emulation for netplay: every device runs every player's DS with the same inputs, like the PC.
#ifndef NETPLAY_LOCKSTEP_H
#define NETPLAY_LOCKSTEP_H

#include <memory>
#include <string>
#include <vector>
#include "NetplayProtocol.h"

namespace melonDS
{
class NDS;
struct NDSArgs;
}

namespace Netplay
{

struct SystemFiles
{
    std::vector<u8> bios7;
    std::vector<u8> bios9;
    std::vector<u8> firmware;
};

std::unique_ptr<melonDS::NDSArgs> BuildArgs(const SystemFiles& files, int slot, const std::string& nickname,
                                            bool jit, std::string& error);

bool BootROM(melonDS::NDS& nds, std::unique_ptr<u8[]> rom, u32 romLength, const std::string& romFileName,
             void* userdata, std::string& error);
bool BootFirmware(melonDS::NDS& nds, std::string& error);

struct SlotInput
{
    u32 keys = 0xFFF;
    bool touching = false;
    u16 x = 0, y = 0;
    bool mic = false;
};

class Lockstep
{
public:
    void Begin(const std::vector<melonDS::NDS*>& instances, int localSlot, bool withSession);
    void End();

    int Count() const { return count; }
    int LocalSlot() const { return localSlot; }
    u32 Frame() const { return frame; }

    void ApplyInputs(const SlotInput* inputs);
    void ApplySessionInputs(const SlotInput& local);

    u32 RunFrame();

    static u32 HashRAM(melonDS::NDS& nds);

    void MicStart(int slot);
    int ReadMic(int slot, s16* data, int maxlength);

private:
    melonDS::NDS* nds[kMaxPlayers] = {};
    int count = 0;
    int localSlot = 0;
    bool session = false;
    u32 frame = 0;
    bool micHeld[kMaxPlayers] = {};
    int micPos[kMaxPlayers] = {};
};

}

#endif
