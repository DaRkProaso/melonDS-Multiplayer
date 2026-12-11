// Bridge between the Android app and the netplay session: JNI lobby API and netplay game boot data.
#ifndef NETPLAY_ANDROID_H
#define NETPLAY_ANDROID_H

#include <string>
#include <vector>
#include "NetplayLockstep.h"

namespace NetplayAndroid
{

bool GameStarting();
bool GameRunning();
void SetGameRunning(bool running);

const Netplay::SystemFiles& Files();
const std::vector<Netplay::u8>& Rom();
const std::string& RomName();
const std::string& SavePath();
void ReleaseRom();

const std::string& SlotRomPath(int slot);
bool ReadFileData(const std::string& path, std::vector<Netplay::u8>& out);

bool MicHeld();

void EndGame();

}

#endif
