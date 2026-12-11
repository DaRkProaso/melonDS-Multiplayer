#include <atomic>
#include <cstring>
#include <utility>
#include <android/asset_manager.h>
#include <oboe/Oboe.h>
#include "EmulatorArgsBuilder.h"
#include "MelonDS.h"
#include "MelonDSAudio.h"
#include "OboeCallback.h"
#include "MicInputOboeCallback.h"
#include "OpenGLContext.h"
#include "mic_blow.h"
#include "NDS.h"
#include "GPU.h"
#include "GPU3D.h"
#include "GBACart.h"
#include "SPU.h"
#include "Platform.h"
#include "Savestate.h"
#include "MelonInstance.h"
#include "RewindManager.h"
#include "ROMManager.h"
#include "MPInterface.h"
#include "AndroidCameraHandler.h"
#include "renderer/ScreenshotRenderer.h"
#include "renderer/FrameQueue.h"
#include "retroachievements/RetroAchievementsManager.h"
#include "net/Net.h"
#include "net/Net_Slirp.h"
#include <fstream>
#include "netplay/NetplayAndroid.h"
#include "netplay/NetplayLockstep.h"
#include "netplay/NetplaySession.h"

namespace MelonDSAndroid
{
    OpenGLContext *openGlContext;
    AndroidFileHandler* fileHandler;
    AndroidCameraHandler* cameraHandler;
    std::string internalFilesDir;
    std::shared_ptr<MelonEventMessenger> eventMessenger;
    std::shared_ptr<EmulatorConfiguration> currentConfiguration;
    std::shared_ptr<Net> net;

    std::shared_ptr<MelonInstance> instance;

    std::vector<std::shared_ptr<MelonInstance>> netplayInstances;
    static Netplay::Lockstep netplayLockstepRunner;
    Netplay::Lockstep* netplayLockstep = nullptr;
    static u32* screenshotBuffer = nullptr;
    static bool netplaySession = false;
    static std::atomic<u32> netplayGame{0};
    static thread_local u32 netplayThreadGame = 0;

    bool setupOpenGlContext();
    void cleanupOpenGlContext();

    static int bootNetplay()
    {
        using namespace Netplay;
        Netplay::SessionInfo info = Netplay::Info();
        std::string error;

        melonDS::MPInterface::Set(melonDS::MPInterface_Deterministic);
        netplaySession = true;

        const auto& rom = NetplayAndroid::Rom();
        std::vector<melonDS::NDS*> list;
        for (int i = 0; i < info.numPlayers; i++)
        {
            auto args = Netplay::BuildArgs(NetplayAndroid::Files(), i, info.names[i], info.jit, error);
            if (!args)
            {
                Netplay::Log("netplay boot: %s\n", error.c_str());
                return 3;
            }
            auto inst = std::make_shared<MelonInstance>(i, currentConfiguration, std::move(args), net,
                                                        std::make_unique<ScreenshotRenderer>(screenshotBuffer), 0, true);
            bool ok;
            if (i == 0 || info.multiCard)
            {
                const std::vector<u8>* slotRom = &rom;
                std::vector<u8> otherRom;
                std::string romName = NetplayAndroid::RomName();
                if (info.multiCard && info.romHashes[i] && info.romHashes[i] != info.romHashes[info.localSlot])
                {
                    if (!NetplayAndroid::ReadFileData(NetplayAndroid::SlotRomPath(i), otherRom) || otherRom.empty())
                    {
                        Netplay::Log("netplay boot: missing ROM of %s (%s)\n", info.names[i].c_str(), info.romNames[i].c_str());
                        return 2;
                    }
                    slotRom = &otherRom;
                    romName = info.romNames[i];
                }
                std::unique_ptr<u8[]> copy(new u8[slotRom->size()]);
                memcpy(copy.get(), slotRom->data(), slotRom->size());
                ok = Netplay::BootROM(*inst->getNDS(), std::move(copy), (u32)slotRom->size(), romName, inst.get(), error);
            }
            else
                ok = Netplay::BootFirmware(*inst->getNDS(), error);
            Netplay::Log("netplay boot: DS %d (%s%s): %s\n", i, info.names[i].c_str(), i == info.localSlot ? ", this device" : "",
                ok ? ((i == 0 || info.multiCard) ? "ROM" : "firmware (Download Play)") : error.c_str());
            if (!ok) return 2;
            netplayInstances.push_back(inst);
            list.push_back(inst->getNDS());
        }

        for (int i = 0; i < info.numPlayers; i++)
        {
            if (!info.saves[i].empty())
                netplayInstances[i]->getNDS()->SetNDSSave(info.saves[i].data(), (u32)info.saves[i].size());
        }
        NetplayAndroid::ReleaseRom();

        instance = netplayInstances[info.localSlot];
        if (info.localSlot == 0 || info.multiCard)
            instance->setNetplaySave(NetplayAndroid::SavePath());

        netplayLockstepRunner.Begin(list, info.localSlot, true);
        netplayLockstep = &netplayLockstepRunner;
        netplayGame++;
        NetplayAndroid::SetGameRunning(true);
        setAudioActiveInstance(instance);
        return 0;
    }

    /**
     * Used to set the emulator's initial configuration, before boot. To update the configuration during runtime, use @updateEmulatorConfiguration.
     *
     * @param emulatorConfiguration The emulator configuration during the next emulator run
     */
    void setConfiguration(EmulatorConfiguration emulatorConfiguration) {
        currentConfiguration = std::make_shared<EmulatorConfiguration>(std::move(emulatorConfiguration));
        internalFilesDir = currentConfiguration->internalFilesDir;

        net = std::make_shared<Net>();
        net->SetDriver(std::make_unique<Net_Slirp>([](const u8* data, int len) {
            net->RXEnqueue(data, len);
        }));
    }

    void setup(AndroidCameraHandler* androidCameraHandler, std::shared_ptr<MelonEventMessenger> androidEventMessenger, u32* screenshotBufferPointer, int instanceId)
    {
        cameraHandler = androidCameraHandler;
        eventMessenger = androidEventMessenger;
        RetroAchievements::RetroAchievementsManager::EventMessenger = androidEventMessenger;
        screenshotBuffer = screenshotBufferPointer;

        if (NetplayAndroid::GameStarting())
        {
            instance = nullptr;
            setupAudio(currentConfiguration->audioSettings);
            return;
        }

        auto instanceArgs = BuildArgsFromConfiguration(*currentConfiguration, instanceId);
        if (!instanceArgs.has_value())
        {
            // TODO: Handle this somehow?
            instance = nullptr;
            return;
        }
        instance = std::make_shared<MelonInstance>(
            instanceId,
            currentConfiguration,
            std::move(instanceArgs.value()),
            net,
            std::make_unique<ScreenshotRenderer>(screenshotBufferPointer),
            currentConfiguration->consoleType
        );

        setupAudio(currentConfiguration->audioSettings);
        setAudioActiveInstance(instance);
    }

    void setCodeList(std::list<Cheat> cheats)
    {
        instance->loadCheats(std::move(cheats));
    }

    void setupAchievements(
        std::list<RetroAchievements::RAAchievement> achievements,
        std::list<RetroAchievements::RALeaderboard> leaderboards,
        std::optional<std::string> richPresenceScript
    )
    {
        instance->setupAchievements(std::move(achievements), std::move(leaderboards), std::move(richPresenceScript));
    }

    void unloadRetroAchievementsData()
    {
        instance->unloadRetroAchievementsData();
    }

    std::string getRichPresenceStatus()
    {
        return instance->getRichPresenceStatus();
    }

    std::vector<RetroAchievements::RARuntimeAchievement> getRuntimeAchievements()
    {
        return instance->getRuntimeAchievements();
    }

    /**
     * Used to update the emulator's configuration during runtime. Will only update the configurations that can actually change during runtime without causing issues,
     *
     * @param emulatorConfiguration The new emulator configuration
     */
    void updateEmulatorConfiguration(std::unique_ptr<EmulatorConfiguration> emulatorConfiguration) {
        std::shared_ptr<EmulatorConfiguration> sharedConfig = std::move(emulatorConfiguration);
        instance->updateConfiguration(sharedConfig);
        updateAudioSettings(sharedConfig->audioSettings);

        currentConfiguration = sharedConfig;
    }

    int loadRom(std::string romPath, std::string sramPath, RomGbaSlotConfig* gbaSlotConfig)
    {
        if (NetplayAndroid::GameStarting())
            return bootNetplay();
        if (!instance)
            return 3;

        if (!instance->loadRom(std::move(romPath), std::move(sramPath)))
            return 2;

        if (gbaSlotConfig->type == GBA_ROM)
        {
            RomGbaSlotConfigGbaRom* gbaRomConfig = (RomGbaSlotConfigGbaRom*) gbaSlotConfig;
            if (!instance->loadGbaRom(gbaRomConfig->romPath, gbaRomConfig->savePath))
                return 1;
        }
        else if (gbaSlotConfig->type == RUMBLE_PAK)
        {
            instance->loadRumblePak();
        }
        else if (gbaSlotConfig->type == MEMORY_EXPANSION)
        {
            instance->loadGbaMemoryExpansion();
        }
        else if (gbaSlotConfig->type == MOTION_PAK_HOMEBREW)
        {
            instance->loadMotionPakHomebrew();
        }
        else if (gbaSlotConfig->type == MOTION_PAK_RETAIL)
        {
            instance->loadMotionPakRetail();
        }

        return 0;
    }

    int bootFirmware()
    {
        // TODO: Maybe validate BIOS and firmware?
        if (instance->bootFirmware())
            return ROMManager::SUCCESS;
        else
            return ROMManager::FIRMWARE_NOT_BOOTABLE;
    }

    void touchScreen(u16 x, u16 y)
    {
        if (instance)
            instance->touchScreen(x, y);
    }

    void releaseScreen()
    {
        if (instance)
            instance->releaseScreen();
    }

    void pressKey(u32 key)
    {
        if (instance)
            instance->pressKey(key);
    }

    void releaseKey(u32 key)
    {
        if (instance)
            instance->releaseKey(key);
    }

    void updateMotionData(float ax, float ay, float az, float rx, float ry, float rz)
    {
        if (instance)
            instance->updateMotionData(ax, ay, az, rx, ry, rz);
    }

    void start()
    {
        startAudio();
        setupOpenGlContext();

        instance->start();

        if (netplayLockstep)
        {
            netplayThreadGame = netplayGame.load();
            std::string error;
            if (!Netplay::WaitAndGo(error))
                Netplay::Log("netplay: %s\n", error.c_str());
        }
    }

    u32 loop()
    {
        MPInterface::Get().Process();
        if (netplayLockstep)
        {
            if (Netplay::Aborted() || netplayThreadGame != netplayGame.load())
                return 263;

            Netplay::SlotInput local;
            local.keys = instance->getNetplayKeys() & 0xFFF;
            local.touching = instance->getNetplayTouch(local.x, local.y);
            local.mic = NetplayAndroid::MicHeld();
            netplayLockstep->ApplySessionInputs(local);
            return instance->runNetplayFrame([] { return netplayLockstep->RunFrame(); });
        }
        return instance->runFrame();
    }

    Frame* getPresentationFrame(std::optional<std::chrono::time_point<std::chrono::steady_clock>> deadline)
    {
        if (!instance)
            return nullptr;

        return instance->getPresentationFrame(deadline);
    }

    void pause()
    {
        pauseAudio();
    }

    void resume()
    {
        if (instance && currentConfiguration && currentConfiguration->syncRtcOnResume)
            instance->syncRtcToSystem();

        startAudio();
    }

    void reset()
    {
        if (netplayLockstep) return;
        instance->reset();
    }

    bool saveState(const char* path)
    {
        if (netplayLockstep) return false;
        Platform::FileHandle* saveStateFile = Platform::OpenFile(path, Platform::FileMode::Write);

        if (!saveStateFile)
            return false;

        Savestate state;
        if (state.Error)
        {
            Platform::CloseFile(saveStateFile);
            return false;
        }

        instance->saveState(&state);

        if (state.Error)
        {
            Platform::CloseFile(saveStateFile);
            return false;
        }

        if (Platform::FileWrite(state.Buffer(), state.Length(), 1, saveStateFile) == 0)
        {
            Platform::Log(Platform::Error, "Failed to write %d-byte savestate to %s\n", state.Length(), path);
            Platform::CloseFile(saveStateFile);
            return false;
        }

        Platform::CloseFile(saveStateFile);
        return true;
    }

    bool loadState(const char* path)
    {
        if (netplayLockstep) return false;
        auto saveStateFile = Platform::OpenFile(path, Platform::FileMode::Read);
        if (!saveStateFile)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to open state file \"%s\"\n", path);
            return false;
        }

        std::unique_ptr<Savestate> backup = std::make_unique<Savestate>(Savestate::DEFAULT_SIZE);
        if (backup->Error)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to allocate memory for state backup\n");
            Platform::CloseFile(saveStateFile);
            return false;
        }

        if (!instance->saveState(backup.get()) || backup->Error)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to back up state, aborting load (from \"%s\")\n", path);
            Platform::CloseFile(saveStateFile);
            return false;
        }

        size_t size = Platform::FileLength(saveStateFile);

        // Allocate exactly as much memory as we need for the savestate
        std::vector<u8> buffer(size);
        if (Platform::FileRead(buffer.data(), size, 1, saveStateFile) == 0)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to read %u-byte state file \"%s\"\n", size, path);
            Platform::CloseFile(saveStateFile);
            return false;
        }
        Platform::CloseFile(saveStateFile);

        std::unique_ptr<Savestate> state = std::make_unique<Savestate>(buffer.data(), size, false);

        if (!instance->loadState(state.get()) || state->Error)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to load state file \"%s\" into emulator\n", path);
            // Restore backup
            if (!instance->loadState(backup.get()) || state->Error)
                Platform::Log(Platform::LogLevel::Error, "Failed to load backup state\n", path);
            else
                Platform::Log(Platform::LogLevel::Info, "Backup state loaded\n", path);

            return false;
        }
        return true;
    }

    bool loadRewindState(melonDS::RewindSaveState rewindSaveState)
    {
        if (netplayLockstep) return false;
        std::unique_ptr<Savestate> backup = std::make_unique<Savestate>(Savestate::DEFAULT_SIZE);
        if (backup->Error)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to allocate memory for state backup");
            return false;
        }

        if (!instance->saveState(backup.get()) || backup->Error)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to back up state, aborting rewind state load");
            return false;
        }

        bool result = instance->loadRewindState(rewindSaveState);
        if (!result)
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to load rewind state");
            // Restore backup
            if (!instance->loadState(backup.get()) || backup->Error)
                Platform::Log(Platform::LogLevel::Error, "Failed to load backup state");
            else
                Platform::Log(Platform::LogLevel::Info, "Backup state loaded");
        }

        return result;
    }

    RewindWindow getRewindWindow()
    {
        return instance->getRewindWindow();
    }

    bool takeScreenshot()
    {
        if (instance)
            return instance->takeScreenshot();

        return false;
    }

    void stop()
    {
        instance->stop();
        cleanupOpenGlContext();
    }

    void cleanup()
    {
        cleanupAudio();

        if (netplayLockstep)
        {
            netplayLockstep->End();
            netplayLockstep = nullptr;
        }
        instance = nullptr;
        netplayInstances.clear();
        if (netplaySession || NetplayAndroid::GameStarting())
        {
            NetplayAndroid::EndGame();
            melonDS::MPInterface::Set(melonDS::MPInterface_Dummy);
            netplaySession = false;
        }
        eventMessenger = nullptr;
    }

    bool setupOpenGlContext()
    {
        if (openGlContext == nullptr)
            return false;

        if (!openGlContext->Use())
        {
            Platform::Log(Platform::LogLevel::Error, "Failed to use OpenGL context");
            return false;
        }

        return true;
    }

    void cleanupOpenGlContext()
    {
        if (openGlContext == nullptr)
            return;

        openGlContext->Release();
    }
}
