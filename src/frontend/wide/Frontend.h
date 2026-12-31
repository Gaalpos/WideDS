#pragma once
#include <string>
#include <vector>
#include "types.h"

namespace Frontend
{
extern std::string DataDir;              // saves and savestates go here
extern int MinLogLevel;
extern void (*LogSink)(int level, const char* text); // null: stderr
extern bool Stopped;
extern std::vector<melonDS::u8> SaveData;
extern bool SaveDirty;
extern bool MicBlow;                     // the player is "blowing" into the microphone
}
