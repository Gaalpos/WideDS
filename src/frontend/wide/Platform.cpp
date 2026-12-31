// Platform layer for the widescreen frontends: plain C++, with the few parts that
// depend on the system for Windows and for Linux/Android.
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <thread>
#include "Platform.h"
#include "SPI_Firmware.h"
#include "Frontend.h"

namespace fs = std::filesystem;

namespace Frontend
{
std::string DataDir;
int MinLogLevel = melonDS::Platform::LogLevel::Warn;
void (*LogSink)(int level, const char* text) = nullptr;
bool Stopped = false;
std::vector<melonDS::u8> SaveData;
bool SaveDirty = false;
bool MicBlow = false;
}

namespace melonDS::Platform
{

static fs::path U8(const std::string& s) { return fs::u8path(s); }
static FILE* Open(const std::string& path, const char* mode)
{
#ifdef _WIN32
    return _wfopen(U8(path).c_str(), std::wstring(mode, mode + strlen(mode)).c_str());
#else
    return fopen(path.c_str(), mode);
#endif
}

void SignalStop(StopReason reason, void*) { Log(LogLevel::Warn, "Emulation stopped (reason %d)\n", (int)reason); Frontend::Stopped = true; }

std::string GetLocalFilePath(const std::string& filename)
{
    if (U8(filename).is_absolute()) return filename;
    auto full = (U8(Frontend::DataDir) / U8(filename)).u8string();
    return std::string(full.begin(), full.end());
}

FileHandle* OpenFile(const std::string& path, FileMode mode)
{
    bool exists = FileExists(path);
    if ((mode & FileMode::Write) && (mode & FileMode::NoCreate) && !exists) return nullptr;
    std::string m;
    if (mode & FileMode::Append) m = "a";
    else if (!(mode & FileMode::Write)) m = "r";
    else if ((mode & FileMode::NoCreate) || ((mode & FileMode::Preserve) && exists)) m = "r";
    else m = "w";
    if ((mode & FileMode::ReadWrite) == FileMode::ReadWrite) m += "+";
    if (!(mode & FileMode::Text)) m += "b";
    return (FileHandle*)Open(path, m.c_str());
}

FileHandle* OpenLocalFile(const std::string& path, FileMode mode) { return OpenFile(GetLocalFilePath(path), mode); }
bool FileExists(const std::string& name) { std::error_code e; return fs::exists(U8(name), e); }
bool LocalFileExists(const std::string& name) { return FileExists(GetLocalFilePath(name)); }
bool CheckFileWritable(const std::string& p)
{
    bool existed = FileExists(p);
    FILE* f = Open(p, "ab");
    if (!f) return false;
    fclose(f);
    if (!existed) { std::error_code e; fs::remove(U8(p), e); }
    return true;
}
bool CheckLocalFileWritable(const std::string& p) { return CheckFileWritable(GetLocalFilePath(p)); }

#define F ((FILE*)file)
bool CloseFile(FileHandle* file) { return fclose(F) == 0; }
bool IsEndOfFile(FileHandle* file) { return feof(F) != 0; }
bool FileReadLine(char* str, int count, FileHandle* file) { return fgets(str, count, F) != nullptr; }
u64 FilePosition(FileHandle* file) { return _ftelli64(F); }
bool FileSeek(FileHandle* file, s64 offset, FileSeekOrigin origin)
{
    int o = origin == FileSeekOrigin::Start ? SEEK_SET : origin == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END;
    return _fseeki64(F, offset, o) == 0;
}
void FileRewind(FileHandle* file) { rewind(F); }
u64 FileRead(void* data, u64 size, u64 count, FileHandle* file) { return fread(data, size, count, F); }
bool FileFlush(FileHandle* file) { return fflush(F) == 0; }
u64 FileWrite(const void* data, u64 size, u64 count, FileHandle* file) { return fwrite(data, size, count, F); }
u64 FileWriteFormatted(FileHandle* file, const char* fmt, ...)
{
    va_list args; va_start(args, fmt);
    int r = vfprintf(F, fmt, args);
    va_end(args);
    return r < 0 ? 0 : r;
}
u64 FileLength(FileHandle* file)
{
    s64 pos = _ftelli64(F); _fseeki64(F, 0, SEEK_END);
    s64 len = _ftelli64(F); _fseeki64(F, pos, SEEK_SET);
    return len;
}
#undef F

void Log(LogLevel level, const char* fmt, ...)
{
    if (level < Frontend::MinLogLevel) return;
    va_list args; va_start(args, fmt);
    if (Frontend::LogSink)
    {
        char text[1024]; vsnprintf(text, sizeof(text), fmt, args);
        Frontend::LogSink((int)level, text);
    }
    else vfprintf(stderr, fmt, args);
    va_end(args);
}

Thread* Thread_Create(std::function<void()> func) { return (Thread*)new std::thread(std::move(func)); }
void Thread_Wait(Thread* t) { auto* th = (std::thread*)t; if (th->joinable()) th->join(); }
void Thread_Free(Thread* t) { Thread_Wait(t); delete (std::thread*)t; }

struct Sema { std::mutex m; std::condition_variable cv; int count = 0; };
Semaphore* Semaphore_Create() { return (Semaphore*)new Sema; }
void Semaphore_Free(Semaphore* s) { delete (Sema*)s; }
void Semaphore_Reset(Semaphore* s) { auto* x = (Sema*)s; std::lock_guard l(x->m); x->count = 0; }
void Semaphore_Wait(Semaphore* s) { auto* x = (Sema*)s; std::unique_lock l(x->m); x->cv.wait(l, [&]{ return x->count > 0; }); x->count--; }
bool Semaphore_TryWait(Semaphore* s, int ms)
{
    auto* x = (Sema*)s; std::unique_lock l(x->m);
    if (!x->cv.wait_for(l, std::chrono::milliseconds(ms), [&]{ return x->count > 0; })) return false;
    x->count--; return true;
}
void Semaphore_Post(Semaphore* s, int count) { auto* x = (Sema*)s; { std::lock_guard l(x->m); x->count += count; } x->cv.notify_all(); }

Mutex* Mutex_Create() { return (Mutex*)new std::mutex; }
void Mutex_Free(Mutex* m) { delete (std::mutex*)m; }
void Mutex_Lock(Mutex* m) { ((std::mutex*)m)->lock(); }
void Mutex_Unlock(Mutex* m) { ((std::mutex*)m)->unlock(); }
bool Mutex_TryLock(Mutex* m) { return ((std::mutex*)m)->try_lock(); }

void Sleep(u64 usecs) { std::this_thread::sleep_for(std::chrono::microseconds(usecs)); }
u64 GetUSCount() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
u64 GetMSCount() { return GetUSCount() / 1000; }

void WriteNDSSave(const u8* data, u32 len, u32, u32, void*) { Frontend::SaveData.assign(data, data + len); Frontend::SaveDirty = true; }
void WriteGBASave(const u8*, u32, u32, u32, void*) {}
void WriteFirmware(const Firmware&, u32, u32, void*) {}
void WriteDateTime(int, int, int, int, int, int, void*) {}

// local multiplayer, network, camera, mic, AAC (DSi only) and addons: not supported yet
void MP_Begin(void*) {}
void MP_End(void*) {}
int MP_SendPacket(u8*, int, u64, void*) { return 0; }
int MP_RecvPacket(u8*, u64*, void*) { return 0; }
int MP_SendCmd(u8*, int, u64, void*) { return 0; }
int MP_SendReply(u8*, int, u64, u16, void*) { return 0; }
int MP_SendAck(u8*, int, u64, void*) { return 0; }
int MP_RecvHostPacket(u8*, u64*, void*) { return 0; }
u16 MP_RecvReplies(u8*, u64, u16, void*) { return 0; }
int Net_SendPacket(u8*, int, void*) { return 0; }
int Net_RecvPacket(u8*, void*) { return 0; }
void Camera_Start(int, void*) {}
void Camera_Stop(int, void*) {}
void Camera_CaptureFrame(int, u32*, int, int, bool, void*) {}
void Mic_Start(void*) {}
void Mic_Stop(void*) {}
int Mic_ReadInput(s16* out, int len, void*)
{
    // no real microphone, but games that want to be blown at can have that
    static u32 noise = 1;
    for (int i = 0; i < len; i++)
    {
        noise = noise * 1664525 + 1013904223;
        out[i] = Frontend::MicBlow ? (s16)(noise >> 16) : 0;
    }
    return len;
}
AACDecoder* AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder*) {}
bool AAC_Configure(AACDecoder*, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder*, const void*, int, void*, int) { return false; }
bool Addon_KeyDown(KeyType, void*) { return false; }
void Addon_RumbleStart(u32, void*) {}
void Addon_RumbleStop(void*) {}
float Addon_MotionQuery(MotionQueryType, void*) { return 0; }
#ifdef _WIN32
DynamicLibrary* DynamicLibrary_Load(const char* lib) { return (DynamicLibrary*)LoadLibraryA(lib); }
void DynamicLibrary_Unload(DynamicLibrary* lib) { FreeLibrary((HMODULE)lib); }
void* DynamicLibrary_LoadFunction(DynamicLibrary* lib, const char* name) { return (void*)GetProcAddress((HMODULE)lib, name); }
#else
DynamicLibrary* DynamicLibrary_Load(const char* lib) { return (DynamicLibrary*)dlopen(lib, RTLD_NOW | RTLD_LOCAL); }
void DynamicLibrary_Unload(DynamicLibrary* lib) { dlclose(lib); }
void* DynamicLibrary_LoadFunction(DynamicLibrary* lib, const char* name) { return dlsym(lib, name); }
#endif

}
