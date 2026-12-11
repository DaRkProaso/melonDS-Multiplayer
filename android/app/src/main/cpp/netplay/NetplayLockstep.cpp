// Lockstep emulation for netplay: every device runs every player's DS with the same inputs, like the PC.
#include "NetplayLockstep.h"

#include <algorithm>
#include <cstring>

#include "Args.h"
#include "NDS.h"
#include "NDSCart.h"
#include "RTC.h"
#include "SPI.h"
#include "SPI_Firmware.h"
#include "mic_blow.h"

#include "NetplaySession.h"

namespace Netplay
{

static constexpr u64 kSliceCycles = 1072;

static std::u16string Utf8ToUtf16(const std::string& in)
{
    std::u16string out;
    size_t i = 0;
    while (i < in.size())
    {
        u8 c = (u8)in[i];
        u32 cp;
        int extra;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { out.push_back(0xFFFD); i++; continue; }

        if (i + extra >= in.size()) { out.push_back(0xFFFD); break; }
        bool ok = true;
        for (int k = 1; k <= extra; k++)
        {
            u8 cc = (u8)in[i + k];
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { out.push_back(0xFFFD); i++; continue; }
        i += extra + 1;

        if (cp >= 0x10000)
        {
            cp -= 0x10000;
            out.push_back((char16_t)(0xD800 + (cp >> 10)));
            out.push_back((char16_t)(0xDC00 + (cp & 0x3FF)));
        }
        else
            out.push_back((char16_t)cp);
    }
    return out;
}

static void CustomizeFirmware(melonDS::Firmware& firmware, int slot, const std::string& nickname)
{
    std::u16string name = Utf8ToUtf16(nickname);
    if (!name.empty())
    {
        auto& user = firmware.GetEffectiveUserData();
        size_t len = std::min<size_t>(name.size(), 10);
        user.NameLength = (u16)len;
        memcpy(user.Nickname, name.data(), len * sizeof(char16_t));
    }

    auto& header = firmware.GetHeader();
    melonDS::MacAddress mac;
    memcpy(&mac, header.MacAddr.data(), sizeof(melonDS::MacAddress));
    if (slot > 0)
    {
        mac[3] += slot;
        mac[4] += slot * 0x44;
        mac[5] += slot * 0x10;
        mac[0] &= 0xFC;
        header.MacAddr = mac;
        header.UpdateChecksum();
    }

    firmware.UpdateChecksums();
}

std::unique_ptr<melonDS::NDSArgs> BuildArgs(const SystemFiles& files, int slot, const std::string& nickname,
                                            bool jit, std::string& error)
{
    if (files.bios7.empty() || files.bios9.empty() || files.firmware.empty())
    {
        error = "Missing BIOS or firmware (bios7.bin, bios9.bin, firmware.bin).";
        return nullptr;
    }

    auto args = std::make_unique<melonDS::NDSArgs>();

    args->ARM9BIOS = std::make_unique<melonDS::ARM9BIOSImage>();
    args->ARM9BIOS->fill(0);
    memcpy(args->ARM9BIOS->data(), files.bios9.data(), std::min(files.bios9.size(), args->ARM9BIOS->size()));

    args->ARM7BIOS = std::make_unique<melonDS::ARM7BIOSImage>();
    args->ARM7BIOS->fill(0);
    memcpy(args->ARM7BIOS->data(), files.bios7.data(), std::min(files.bios7.size(), args->ARM7BIOS->size()));

    melonDS::Firmware firmware(files.firmware.data(), (u32)files.firmware.size());
    if (!firmware.Buffer())
    {
        error = "Could not read the firmware (firmware.bin).";
        return nullptr;
    }
    CustomizeFirmware(firmware, slot, nickname);
    args->Firmware = std::move(firmware);

    if (jit)
    {
        melonDS::JITArgs jitArgs;
        jitArgs.MaxBlockSize = 32;
        jitArgs.LiteralOptimizations = true;
        jitArgs.BranchOptimizations = true;
        args->JIT = jitArgs;
    }
    else
        args->JIT = std::nullopt;

    args->BitDepth = melonDS::AudioBitDepth::_16Bit;
    args->Interpolation = melonDS::AudioInterpolation::Linear;
    args->GDB = std::nullopt;
    return args;
}

static void ApplyFixedRTC(melonDS::NDS& nds)
{
    melonDS::RTC::StateData state;
    memset(&state, 0, sizeof(state));
    state.DateTime[1] = 1;
    state.DateTime[2] = 1;
    nds.RTC.SetState(state);
    nds.RTC.SetDateTime(2026, 1, 1, 20, 0, 0);
}

static void ApplyBattery(melonDS::NDS& nds)
{
    nds.SPI.GetPowerMan()->SetBatteryLevelOkay(true);
}

bool BootROM(melonDS::NDS& nds, std::unique_ptr<u8[]> rom, u32 romLength, const std::string& romFileName,
             void* userdata, std::string& error)
{
    melonDS::NDSCart::NDSCartArgs cartArgs {};
    auto cart = melonDS::NDSCart::ParseROM(std::move(rom), romLength, userdata, std::move(cartArgs));
    if (!cart)
    {
        error = "Failed to load the DS ROM.";
        return false;
    }

    nds.Reset();
    nds.SetNDSCart(std::move(cart));
    nds.SetGBACart(nullptr);
    nds.Reset();
    nds.SetupDirectBoot(romFileName);
    ApplyBattery(nds);
    ApplyFixedRTC(nds);
    nds.Start();
    return true;
}

bool BootFirmware(melonDS::NDS& nds, std::string& error)
{
    nds.Reset();
    if (nds.NeedsDirectBoot())
    {
        error = "This firmware is not bootable.";
        return false;
    }
    nds.Reset();
    ApplyBattery(nds);
    ApplyFixedRTC(nds);
    nds.Start();
    return true;
}

void Lockstep::Begin(const std::vector<melonDS::NDS*>& instances, int local, bool withSession)
{
    count = std::min((int)instances.size(), kMaxPlayers);
    for (int i = 0; i < kMaxPlayers; i++)
    {
        nds[i] = (i < count) ? instances[i] : nullptr;
        micHeld[i] = false;
        micPos[i] = 0;
    }
    localSlot = local;
    session = withSession;
    frame = 0;

    for (int i = 0; i < count; i++)
    {
        if (!nds[i]) continue;
        nds[i]->GPU.SetSkipRender(i != localSlot);
        nds[i]->SPU.SetSkipOutput(i != localSlot);
    }
}

void Lockstep::End()
{
    for (int i = 0; i < kMaxPlayers; i++) nds[i] = nullptr;
    count = 0;
}

void Lockstep::ApplyInputs(const SlotInput* inputs)
{
    for (int i = 0; i < count; i++)
    {
        micHeld[i] = inputs[i].mic;
        if (!nds[i]) continue;
        nds[i]->SetKeyMask(inputs[i].keys);
        if (inputs[i].touching)
            nds[i]->TouchScreen(inputs[i].x, inputs[i].y);
        else
            nds[i]->ReleaseScreen();
    }
}

void Lockstep::ApplySessionInputs(const SlotInput& local)
{
    SlotInput inputs[kMaxPlayers];
    for (int i = 0; i < count; i++)
    {
        SlotInput in;
        if (i == localSlot) in = local;
        FrameInput(i, frame, in.keys, in.touching, in.x, in.y, in.mic);
        inputs[i] = in;
    }
    ApplyInputs(inputs);
}

u32 Lockstep::RunFrame()
{
    u32 nlines = 263;

    if (nds[0])
        nds[0]->BeginFrame();
    for (int i = 1; i < count; i++)
    {
        if (nds[i] && (frame == 0 || nds[i]->GPU.TotalScanlines != 0))
            nds[i]->BeginFrame();
    }

    while (!(session && Aborted()))
    {
        u64 minSys = UINT64_MAX;
        for (int i = 0; i < count; i++)
        {
            if (nds[i] && nds[i]->IsRunning() && nds[i]->GetSysTimestamp() < minSys)
                minSys = nds[i]->GetSysTimestamp();
        }
        if (minSys == UINT64_MAX) break;

        u64 target = minSys + kSliceCycles;
        bool hostDone = nds[0] ? nds[0]->RunSlice(target) : true;
        for (int i = 1; i < count; i++)
        {
            if (!nds[i]) continue;
            if (nds[i]->RunSlice(target))
            {
                u32 l = nds[i]->EndFrame();
                if (i == localSlot) nlines = l;
                if (nds[i]->IsRunning())
                {
                    nds[i]->BeginFrame();
                    nds[i]->RunSlice(target);
                }
            }
        }
        if (hostDone) break;
    }

    if (nds[0])
    {
        u32 l = nds[0]->EndFrame();
        if (localSlot == 0) nlines = l;
    }

    frame++;
    if (session && (frame % kHashInterval) == 0)
    {
        for (int i = 0; i < count; i++)
        {
            if (nds[i]) ReportRAMHash(i, frame, HashRAM(*nds[i]));
        }
    }
    return nlines;
}

u32 Lockstep::HashRAM(melonDS::NDS& ds)
{
    return HashMainRAM(ds.MainRAM, ds.MainRAMMask + 1);
}

void Lockstep::MicStart(int slot)
{
    if (slot >= 0 && slot < kMaxPlayers) micPos[slot] = 0;
}

int Lockstep::ReadMic(int slot, s16* data, int maxlength)
{
    if (slot < 0 || slot >= kMaxPlayers || !micHeld[slot])
    {
        if (slot >= 0 && slot < kMaxPlayers) micPos[slot] = 0;
        memset(data, 0, maxlength * sizeof(s16));
        return maxlength;
    }

    const s16* buffer = (const s16*)&mic_blow[0];
    const int length = (int)(sizeof(mic_blow) / sizeof(s16));
    int& pos = micPos[slot];
    int read = 0;
    while (read < maxlength)
    {
        int n = maxlength - read;
        if (pos + n > length) n = length - pos;
        if (!n) break;
        memcpy(data, &buffer[pos], n * sizeof(s16));
        data += n;
        pos += n;
        if (pos >= length) pos -= length;
        read += n;
    }
    return read;
}

}
