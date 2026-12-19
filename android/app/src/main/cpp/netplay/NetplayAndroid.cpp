// JNI bridge of me.magnum.melonds.MelonNetplay and the data the emulator needs to boot a netplay game.
#include "NetplayAndroid.h"

#include <atomic>
#include <cstdio>
#include <jni.h>
#include <mutex>

#include "Platform.h"
#include "NetplaySession.h"

using namespace Netplay;

namespace NetplayAndroid
{

static std::mutex gDataMutex;
static SystemFiles gFiles;
static std::vector<u8> gRom;
static std::string gRomName;
static std::string gSavePath;
static bool gRunning = false;
static std::atomic<bool> gMicHeld = false;
static u64 gRomHash = 0;
static std::string gSlotRomPath[kMaxPlayers];

bool GameStarting() { return GetPhase() == Phase::Started && !gRunning; }
bool GameRunning() { return gRunning; }
void SetGameRunning(bool running) { gRunning = running; }
const SystemFiles& Files() { return gFiles; }
const std::vector<u8>& Rom() { return gRom; }
const std::string& RomName() { return gRomName; }
const std::string& SavePath() { return gSavePath; }
bool MicHeld() { return gMicHeld; }
const std::string& SlotRomPath(int slot) { static const std::string none; return (slot >= 0 && slot < kMaxPlayers) ? gSlotRomPath[slot] : none; }

void ReleaseRom()
{
    std::vector<u8>().swap(gRom);
}

static void ClearData()
{
    std::lock_guard<std::mutex> lock(gDataMutex);
    gFiles = SystemFiles();
    std::vector<u8>().swap(gRom);
    gRomName.clear();
    gSavePath.clear();
}

void EndGame()
{
    Stop();
    gRunning = false;
    gMicHeld = false;
    gRomHash = 0;
    for (auto& p : gSlotRomPath) p.clear();
    ClearData();
}

bool ReadFileData(const std::string& path, std::vector<u8>& out);
static bool ReadAll(const std::string& path, std::vector<u8>& out) { return ReadFileData(path, out); }

bool ReadFileData(const std::string& path, std::vector<u8>& out)
{
    using namespace melonDS::Platform;
    out.clear();
    if (path.empty()) return false;
    FileHandle* f = OpenFile(path, FileMode::Read);
    if (!f) return false;
    u64 len = FileLength(f);
    FileRewind(f);
    out.resize((size_t)len);
    bool ok = len == 0 || FileRead(out.data(), len, 1, f) == 1;
    CloseFile(f);
    return ok;
}

}

using namespace NetplayAndroid;

static std::string JStr(JNIEnv* env, jstring s)
{
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

static jobjectArray JStrArray(JNIEnv* env, const std::vector<std::string>& items)
{
    jclass stringClass = env->FindClass("java/lang/String");
    jobjectArray arr = env->NewObjectArray((jsize)items.size(), stringClass, nullptr);
    for (size_t i = 0; i < items.size(); i++)
    {
        jstring s = env->NewStringUTF(items[i].c_str());
        env->SetObjectArrayElement(arr, (jsize)i, s);
        env->DeleteLocalRef(s);
    }
    return arr;
}

static std::string PrepareLocal(JNIEnv* env, jstring romPath, jstring romName, jstring savePath, jstring bios7, jstring bios9,
                                jstring firmware, jstring name, jstring logPath, LocalInfo& local)
{
    EndGame();
    SetLogFile(JStr(env, logPath));

    std::lock_guard<std::mutex> lock(gDataMutex);
    if (!ReadAll(JStr(env, bios7), gFiles.bios7) || gFiles.bios7.size() != 0x4000 ||
        !ReadAll(JStr(env, bios9), gFiles.bios9) || gFiles.bios9.size() != 0x1000)
        return "BIOS";
    if (!ReadAll(JStr(env, firmware), gFiles.firmware) || gFiles.firmware.size() < 0x20000)
        return "FIRMWARE";
    if (!ReadAll(JStr(env, romPath), gRom) || gRom.size() < 0x200)
        return "ROM";

    gRomName = JStr(env, romName);
    gSavePath = JStr(env, savePath);
    std::vector<u8> save;
    if (!gSavePath.empty() && !ReadAll(gSavePath, save)) save.clear();

    local.name = JStr(env, name);
    if (local.name.empty()) local.name = "Android";
    local.romHash = HashBytes(gRom.data(), gRom.size());
    gRomHash = local.romHash;
    local.romSize = (u32)gRom.size();
    local.romName = gRomName;
    local.bios7Hash = HashBytes(gFiles.bios7.data(), gFiles.bios7.size());
    local.bios9Hash = HashBytes(gFiles.bios9.data(), gFiles.bios9.size());
    local.fwHash = HashBytes(gFiles.firmware.data(), gFiles.firmware.size());
    local.save = std::move(save);
    if (local.save.size() > (size_t)kMaxSaveBytes) local.save.clear();
    return "";
}

extern "C"
{

JNIEXPORT jstring JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeStartHost(JNIEnv* env, jobject, jstring romPath, jstring romName, jstring savePath,
    jstring bios7, jstring bios9, jstring firmware, jstring name, jstring logPath, jint port, jint maxPlayers,
    jstring password, jboolean multiCard, jstring roomId)
{
    LocalInfo local;
    std::string error = PrepareLocal(env, romPath, romName, savePath, bios7, bios9, firmware, name, logPath, local);
    if (error.empty())
    {
        HostOptions opts;
        opts.port = port > 0 ? port : kDefaultPort;
        opts.maxPlayers = maxPlayers;
        opts.password = JStr(env, password);
        opts.multiCard = multiCard;
        opts.roomId = JStr(env, roomId);
        if (!StartHost(local, opts, error) && error.empty()) error = "Could not create the room.";
    }
    if (!error.empty()) EndGame();
    return env->NewStringUTF(error.c_str());
}

JNIEXPORT jstring JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeStartClient(JNIEnv* env, jobject, jstring romPath, jstring romName, jstring savePath,
    jstring bios7, jstring bios9, jstring firmware, jstring name, jstring logPath, jstring address, jint port,
    jstring password, jint localPort)
{
    LocalInfo local;
    std::string error = PrepareLocal(env, romPath, romName, savePath, bios7, bios9, firmware, name, logPath, local);
    if (error.empty())
    {
        ClientOptions opts;
        opts.address = JStr(env, address);
        opts.port = port > 0 ? port : kDefaultPort;
        opts.password = JStr(env, password);
        opts.localPort = localPort;
        if (!StartClient(local, opts, error) && error.empty()) error = "Could not connect.";
    }
    if (!error.empty()) EndGame();
    return env->NewStringUTF(error.c_str());
}

JNIEXPORT jobjectArray JNICALL
Java_me_magnum_melonds_MelonNetplay_nativePollEvents(JNIEnv* env, jobject)
{
    std::vector<std::string> out;
    for (const Event& ev : PollEvents())
    {
        if (ev.type == Event::ChatMedia) continue;
        out.push_back(std::to_string((int)ev.type) + "\x1F" + std::to_string(ev.value) + "\x1F" + ev.sender + "\x1F" + ev.text);
    }
    return JStrArray(env, out);
}

JNIEXPORT jobjectArray JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeRoster(JNIEnv* env, jobject)
{
    std::vector<std::string> out;
    auto roster = Roster();
    for (int i = 0; i < kMaxPlayers; i++)
        out.push_back(std::string(roster[i].connected ? "1" : "0") + "\x1F" + roster[i].name + "\x1F" + std::to_string(roster[i].pingMs));
    return JStrArray(env, out);
}

JNIEXPORT jobjectArray JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeHostInfo(JNIEnv* env, jobject)
{
    std::string ip, code;
    u16 port = 0;
    if (GetPublicEndpoint(ip, port))
    {
        unsigned a, b, c, d;
        if (sscanf(ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4)
            code = EncodeRoomID((a << 24) | (b << 16) | (c << 8) | d, port);
    }
    return JStrArray(env, { RoomId(), ip, port ? std::to_string(port) : "", code });
}

JNIEXPORT jint JNICALL
Java_me_magnum_melonds_MelonNetplay_nativePhase(JNIEnv*, jobject) { return (jint)GetPhase(); }

JNIEXPORT jboolean JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeIsHost(JNIEnv*, jobject) { return IsHost(); }

JNIEXPORT jint JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeMaxPlayers(JNIEnv*, jobject) { return MaxPlayers(); }

JNIEXPORT jint JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeConnectedCount(JNIEnv*, jobject) { return ConnectedCount(); }

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeRequestStart(JNIEnv*, jobject) { RequestStart(); }

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeSendChat(JNIEnv* env, jobject, jstring text) { SendChat(JStr(env, text)); }

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeStop(JNIEnv*, jobject) { EndGame(); }

JNIEXPORT jboolean JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeIsGameActive(JNIEnv*, jobject) { return GameStarting() || GameRunning(); }

JNIEXPORT jstring JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeStatusText(JNIEnv* env, jobject) { return env->NewStringUTF(StatusText().c_str()); }

JNIEXPORT jintArray JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeGameInfo(JNIEnv* env, jobject)
{
    SessionInfo info = Info();
    jint v[5] = { info.numPlayers, info.localSlot, info.delay, info.jit ? 1 : 0, info.multiCard ? 1 : 0 };
    jintArray arr = env->NewIntArray(5);
    env->SetIntArrayRegion(arr, 0, 5, v);
    return arr;
}

JNIEXPORT jstring JNICALL
Java_me_magnum_melonds_MelonNetplay_nativePlayerName(JNIEnv* env, jobject, jint slot)
{
    SessionInfo info = Info();
    std::string n = (slot >= 0 && slot < kMaxPlayers) ? info.names[slot] : "";
    return env->NewStringUTF(n.c_str());
}

JNIEXPORT jint JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeConsumeLagSlot(JNIEnv*, jobject) { return ConsumeLagSlot(); }

JNIEXPORT jint JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeDesyncCount(JNIEnv*, jobject) { return (jint)DesyncCount(); }

JNIEXPORT jboolean JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeAborted(JNIEnv*, jobject) { return Aborted(); }

JNIEXPORT jobjectArray JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeGameRoms(JNIEnv* env, jobject)
{
    SessionInfo info = Info();
    std::vector<std::string> out;
    for (int i = 0; i < info.numPlayers; i++)
    {
        char buf[17] = "";
        if (info.romHashes[i]) snprintf(buf, sizeof(buf), "%llx", (unsigned long long)info.romHashes[i]);
        out.push_back(std::string(buf) + "\x1F" + info.romNames[i]);
    }
    return JStrArray(env, out);
}

JNIEXPORT jstring JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeHashFile(JNIEnv* env, jobject, jstring path)
{
    std::vector<u8> data;
    if (!ReadFileData(JStr(env, path), data) || data.empty()) return env->NewStringUTF("");
    char buf[17];
    snprintf(buf, sizeof(buf), "%llx", (unsigned long long)HashBytes(data.data(), data.size()));
    return env->NewStringUTF(buf);
}

JNIEXPORT jboolean JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeRomLobby(JNIEnv*, jobject) { return RomLobby(); }

JNIEXPORT jboolean JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeLobbyMultiCard(JNIEnv*, jobject) { return LobbyMultiCard(); }

JNIEXPORT jint JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeLocalSlot(JNIEnv*, jobject) { return LocalSlot(); }

JNIEXPORT jobjectArray JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeRoms(JNIEnv* env, jobject)
{
    std::vector<std::string> out;
    for (const RomInfo& rom : Roms())
    {
        char buf[17] = "";
        if (rom.hash) snprintf(buf, sizeof(buf), "%llx", (unsigned long long)rom.hash);
        out.push_back(std::string(buf) + "\x1F" + std::to_string(rom.size) + "\x1F" + std::to_string(rom.status) + "\x1F" +
                      std::to_string(rom.have) + "\x1F" + rom.name);
    }
    return JStrArray(env, out);
}

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeRequestVerify(JNIEnv*, jobject) { RequestVerify(); }

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeReportRoms(JNIEnv*, jobject, jint id, jint have) { ReportRoms((u32)id, (u8)have); }

JNIEXPORT jboolean JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeChangeRom(JNIEnv* env, jobject, jstring romPath, jstring romName, jstring savePath)
{
    std::vector<u8> rom, save;
    std::string name = JStr(env, romName), path = JStr(env, savePath);
    if (!ReadAll(JStr(env, romPath), rom) || rom.size() < 0x200) return false;
    if (!path.empty() && !ReadAll(path, save)) save.clear();
    if (save.size() > (size_t)kMaxSaveBytes) save.clear();
    u64 hash = HashBytes(rom.data(), rom.size());

    std::lock_guard<std::mutex> lock(gDataMutex);
    if (!ChangeRom(hash, (u32)rom.size(), name, save)) return false;
    gRom.swap(rom);
    gRomName = name;
    gSavePath = path;
    gRomHash = hash;
    return true;
}

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeSetSlotRom(JNIEnv* env, jobject, jint slot, jstring path)
{
    if (slot >= 0 && slot < kMaxPlayers) gSlotRomPath[slot] = JStr(env, path);
}

JNIEXPORT jstring JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeRomHash(JNIEnv* env, jobject)
{
    char buf[17];
    snprintf(buf, sizeof(buf), "%llx", (unsigned long long)gRomHash);
    return env->NewStringUTF(buf);
}

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeAddPunchTarget(JNIEnv* env, jobject, jstring ip, jint port)
{
    AddPunchTarget(JStr(env, ip), port);
}

JNIEXPORT jobjectArray JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeDiscoverPublicEndpoint(JNIEnv* env, jobject)
{
    std::string ip;
    u16 port = 0, localPort = 0;
    if (!DiscoverPublicEndpoint(ip, port, localPort)) return JStrArray(env, {});
    return JStrArray(env, { ip, std::to_string(port), std::to_string(localPort) });
}

JNIEXPORT void JNICALL
Java_me_magnum_melonds_MelonNetplay_nativeSetMicHeld(JNIEnv*, jobject, jboolean held) { gMicHeld = held; }

}
