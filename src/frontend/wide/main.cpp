/*
    Widescreen single-window DS frontend, built on the melonDS core (GPLv3+).

    The main screen is rendered 342 pixels wide instead of 256, showing more of
    the 3D world, and the second screen is drawn over it.
*/
#include <windows.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <xinput.h>
#include <algorithm>
#include <filesystem>
#include <map>
#include <math.h>
#include <memory>
#include <stdio.h>
#include "PlatformOGL.h"
#include "OpenGLES.h"
#include "NDS.h"
#include "NDSCart.h"
#include "GPU.h"
#include "GPU_OpenGL.h"
#include "SPU.h"
#include "Args.h"
#include "Savestate.h"
#include "Platform.h"
#include "Frontend.h"
#include "WideView.h"

using namespace melonDS;
using namespace Wide;
namespace fs = std::filesystem;

// ---- options and state

struct InputEvent { int From, To; u32 Keys; int TouchX, TouchY; };

static struct
{
    std::wstring Rom;
    bool Headless = false, Raw = false;
    bool Mute = false;
    std::wstring DataDir;
    int PokeFrames = 0;         // testing: stop writing --poke values after this many frames
    u32 Autopilot = 0;          // testing: address of the pointer to the kart array
    int PilotSign = 1;
    int Frames = 0, Seconds = 0;
    std::vector<int> Shots;
    std::vector<InputEvent> Script;
    std::wstring OutDir = L".", LoadState, SaveState, Dump;
    std::vector<std::pair<u32, u32>> Pokes;
} Opt;

static std::unique_ptr<NDS> Console;
static HWND Window;
static HDC DC;
static bool Quit, Fullscreen;

static int Fail(const wchar_t* msg)
{
    fwprintf(stderr, L"%ls\n", msg);
    if (!Opt.Headless) MessageBoxW(Window, msg, L"WideDS", MB_ICONERROR);
    return 1;
}

static std::vector<u8> ReadAll(const std::wstring& path)
{
    std::vector<u8> d;
    if (FILE* f = _wfopen(path.c_str(), L"rb"))
    {
        _fseeki64(f, 0, SEEK_END); d.resize(_ftelli64(f)); rewind(f);
        d.resize(fread(d.data(), 1, d.size(), f));
        fclose(f);
    }
    return d;
}

static bool WriteAll(const std::wstring& path, const void* data, size_t len)
{
    // write to a temporary file first so a crash can't truncate a save
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

static std::wstring DataPath(const wchar_t* ext)
{
    return (fs::u8path(Frontend::DataDir) / (fs::path(Opt.Rom).stem().wstring() + ext)).wstring();
}

// ---- PNG writer (uncompressed), for screenshots

static void WritePNG(const std::wstring& path, const std::vector<u8>& rgb, int w, int h)
{
    std::vector<u8> out = {0x89,'P','N','G',13,10,26,10};
    static u32 table[256];
    if (!table[1]) for (u32 i = 0; i < 256; i++) { u32 c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1; table[i] = c; }
    auto be = [](std::vector<u8>& v, u32 x) { for (int i = 24; i >= 0; i -= 8) v.push_back(x >> i); };
    auto chunk = [&](const char* type, const std::vector<u8>& d)
    {
        be(out, (u32)d.size());
        size_t s = out.size();
        out.insert(out.end(), type, type + 4); out.insert(out.end(), d.begin(), d.end());
        u32 c = ~0u; for (size_t i = s; i < out.size(); i++) c = table[(c ^ out[i]) & 0xFF] ^ (c >> 8);
        be(out, ~c);
    };
    std::vector<u8> hdr; be(hdr, w); be(hdr, h); hdr.insert(hdr.end(), {8, 2, 0, 0, 0});
    chunk("IHDR", hdr);
    std::vector<u8> raw;
    for (int y = 0; y < h; y++) { raw.push_back(0); raw.insert(raw.end(), &rgb[y * w * 3], &rgb[y * w * 3] + w * 3); }
    std::vector<u8> z = {0x78, 1};
    u32 a = 1, b = 0; for (u8 v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    for (size_t p = 0; p < raw.size(); p += 65535)
    {
        u32 n = (u32)std::min<size_t>(65535, raw.size() - p);
        z.push_back(p + n >= raw.size()); z.push_back(n); z.push_back(n >> 8); z.push_back(~n); z.push_back(~n >> 8);
        z.insert(z.end(), raw.begin() + p, raw.begin() + p + n);
    }
    be(z, (b << 16) | a);
    chunk("IDAT", z); chunk("IEND", {});
    WriteAll(path, out.data(), out.size());
}

// ---- OpenGL

static bool InitWindowGL()
{
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    DC = GetDC(Window);
    if (!SetPixelFormat(DC, ChoosePixelFormat(DC, &pfd), &pfd)) return false;
    HGLRC tmp = wglCreateContext(DC);
    if (!tmp || !wglMakeCurrent(DC, tmp)) return false;
    auto create = (HGLRC(WINAPI*)(HDC, HGLRC, const int*))wglGetProcAddress("wglCreateContextAttribsARB");
    if (!create) return false;
    const int attribs[] = {0x2091, 4, 0x2092, 3, 0x9126, 1, 0}; // 4.3 core
    HGLRC ctx = create(DC, nullptr, attribs);
    if (!ctx) return false;
    wglMakeCurrent(DC, ctx);
    wglDeleteContext(tmp);
    static HMODULE gl = LoadLibraryW(L"opengl32.dll");
    auto err = OpenGL::LoadFunctions([](const char* name) { auto p = (void*)wglGetProcAddress(name); return p ? p : (void*)GetProcAddress(gl, name); });
    if (!err.empty()) { fprintf(stderr, "%s\n", err.c_str()); return false; }
    auto swapint = (BOOL(WINAPI*)(int))wglGetProcAddress("wglSwapIntervalEXT");
    if (swapint) swapint(0);

    return Wide::InitGL();
}

static void Screenshot(const std::wstring& path)
{
    // render into an offscreen buffer: a hidden window's own buffer isn't readable
    GLuint fb, tex;
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, WinW, WinH, 0, GL_RGB, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    Present(fb);
    std::vector<u8> px(WinW * WinH * 3), flip(px.size());
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, WinW, WinH, GL_RGB, GL_UNSIGNED_BYTE, px.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    for (int y = 0; y < WinH; y++) memcpy(&flip[y * WinW * 3], &px[(WinH - 1 - y) * WinW * 3], WinW * 3);
    WritePNG(path, flip, WinW, WinH);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb); glDeleteTextures(1, &tex);
}

// ---- savestates and saves

static void SaveStateTo(const std::wstring& path)
{
    Savestate st;
    if (st.Error || !DS->DoSavestate(&st)) { fprintf(stderr, "savestate failed\n"); return; }
    st.Finish();
    WriteAll(path, st.Buffer(), st.Length());
}

static void LoadStateFrom(const std::wstring& path)
{
    auto d = ReadAll(path);
    if (d.empty()) { fprintf(stderr, "no savestate found\n"); return; }
    Savestate st(d.data(), (u32)d.size(), false);
    if (st.Error || !DS->DoSavestate(&st) || st.Error) fprintf(stderr, "loading the savestate failed\n");
}

static void FlushSave()
{
    if (!Frontend::SaveDirty || Opt.Headless) return;
    Frontend::SaveDirty = false;
    if (!WriteAll(DataPath(L".sav"), Frontend::SaveData.data(), Frontend::SaveData.size()))
        fprintf(stderr, "could not write the save file\n");
}

// ---- audio

static struct
{
    HWAVEOUT Out = nullptr;
    WAVEHDR Hdr[8] {};
    s16 Data[8][2048 * 2];
    int Next = 0, Skipped = 0;

    void Open()
    {
        WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0};
        if (waveOutOpen(&Out, WAVE_MAPPER, &f, 0, 0, 0) != MMSYSERR_NOERROR) Out = nullptr;
    }
    void Push()
    {
        auto& h = Hdr[Next];
        if (Out && (h.dwFlags & WHDR_PREPARED) && !(h.dwFlags & WHDR_DONE)) { Skipped++; return; } // queue full: let it drain
        int n = DS->SPU.ReadOutput(Data[Next], 2048);
        if (!Out || n <= 0) return;
        if (h.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(Out, &h, sizeof(h));
        h = {}; h.lpData = (LPSTR)Data[Next]; h.dwBufferLength = n * 4;
        waveOutPrepareHeader(Out, &h, sizeof(h));
        waveOutWrite(Out, &h, sizeof(h));
        Next = (Next + 1) % 8;
    }
    void Close() { if (Out) { waveOutReset(Out); waveOutClose(Out); } }
} Audio;

// ---- input

enum { K_A, K_B, K_SELECT, K_START, K_RIGHT, K_LEFT, K_UP, K_DOWN, K_R, K_L, K_X, K_Y };

static u32 ReadKeys()
{
    if (GetForegroundWindow() != Window) return 0;
    static const std::pair<int, int> map[] = {
        {'X', K_A}, {'Z', K_B}, {'S', K_X}, {'A', K_Y}, {'Q', K_L}, {'W', K_R}, {VK_RETURN, K_START}, {VK_RSHIFT, K_SELECT},
        {VK_LEFT, K_LEFT}, {VK_RIGHT, K_RIGHT}, {VK_UP, K_UP}, {VK_DOWN, K_DOWN}};
    u32 keys = 0;
    for (auto [vk, k] : map) if (GetAsyncKeyState(vk) & 0x8000) keys |= 1u << k;

    XINPUT_STATE st;
    static int retry = 0; // polling a missing pad is slow
    if (retry > 0) retry--;
    else if (XInputGetState(0, &st) != ERROR_SUCCESS) retry = 120;
    else
    {
        static const std::pair<int, int> pad[] = {
            {XINPUT_GAMEPAD_B, K_A}, {XINPUT_GAMEPAD_A, K_B}, {XINPUT_GAMEPAD_Y, K_X}, {XINPUT_GAMEPAD_X, K_Y},
            {XINPUT_GAMEPAD_LEFT_SHOULDER, K_L}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, K_R},
            {XINPUT_GAMEPAD_START, K_START}, {XINPUT_GAMEPAD_BACK, K_SELECT},
            {XINPUT_GAMEPAD_DPAD_LEFT, K_LEFT}, {XINPUT_GAMEPAD_DPAD_RIGHT, K_RIGHT}, {XINPUT_GAMEPAD_DPAD_UP, K_UP}, {XINPUT_GAMEPAD_DPAD_DOWN, K_DOWN}};
        for (auto [b, k] : pad) if (st.Gamepad.wButtons & b) keys |= 1u << k;
        const int dead = 10000;
        if (st.Gamepad.sThumbLX < -dead) keys |= 1u << K_LEFT;
        if (st.Gamepad.sThumbLX > dead) keys |= 1u << K_RIGHT;
        if (st.Gamepad.sThumbLY > dead) keys |= 1u << K_UP;
        if (st.Gamepad.sThumbLY < -dead) keys |= 1u << K_DOWN;
        if (st.Gamepad.bLeftTrigger > 60) keys |= 1u << K_L;
        if (st.Gamepad.bRightTrigger > 60) keys |= 1u << K_R;
    }
    return keys;
}

static void ApplyInput(u32 keys, bool touch, int tx, int ty)
{
    DS->SetKeyMask(~keys & 0xFFF);
    if (touch) DS->TouchScreen(tx, ty); else DS->ReleaseScreen();
}

static bool MouseTouch(int& x, int& y)
{
    if (GetForegroundWindow() != Window || !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) || TouchArea.w <= 0) return false;
    POINT p; GetCursorPos(&p); ScreenToClient(Window, &p);
    float fx = (p.x - TouchArea.x) / TouchArea.w, fy = (p.y - TouchArea.y) / TouchArea.h;
    if (fx < 0 || fy < 0 || fx >= 1 || fy >= 1) return false;
    x = (int)(fx * 256); y = (int)(fy * 192);
    return true;
}

// script: "300 A", "400-900 A+RIGHT", "950 T128,96"; ';' or newline between events
static void ParseScript(const std::string& text)
{
    static const char* names[] = {"A","B","SELECT","START","RIGHT","LEFT","UP","DOWN","R","L","X","Y"};
    size_t p = 0;
    while (p < text.size())
    {
        size_t e = text.find_first_of(";\n", p); if (e == std::string::npos) e = text.size();
        std::string line = text.substr(p, e - p); p = e + 1;
        InputEvent ev {0, 0, 0, -1, -1}; char keys[128] {};
        if (sscanf(line.c_str(), " %d-%d %127s", &ev.From, &ev.To, keys) != 3)
        {
            if (sscanf(line.c_str(), " %d %127s", &ev.From, keys) != 2) continue;
            ev.To = ev.From + 6;
        }
        if (keys[0] == 'T' && sscanf(keys, "T%d,%d", &ev.TouchX, &ev.TouchY) == 2) { Opt.Script.push_back(ev); continue; }
        for (char* t = strtok(keys, "+"); t; t = strtok(nullptr, "+"))
            for (int i = 0; i < 12; i++) if (!strcmp(t, names[i])) ev.Keys |= 1u << i;
        Opt.Script.push_back(ev);
    }
}

// ---- autopilot (Mario Kart DS), only used to test whole laps in headless mode
// follows the path that a computer controlled kart took

static u32 Autopilot()
{
    struct Pt { float x, z; };
    static std::vector<Pt> trail[8];
    static size_t idx = 0;
    static int kart = 0, slow = 0, reverse = 0;
    static Pt last {}, dir {0, 1};

    auto rd = [](u32 a) { u32 v; memcpy(&v, &DS->MainRAM[a & 0x3FFFFC], 4); return v; };
    u32 base = rd(Opt.Autopilot);
    if ((base >> 24) != 2) { for (auto& t : trail) t.clear(); idx = 0; kart = 0; return 0; }
    auto pos = [&](int k) { u32 p = base + k * 0x5A8 + 0x80; return Pt {(s32)rd(p) / 4096.f, (s32)rd(p + 8) / 4096.f}; };
    auto dist = [](Pt a, Pt b) { return hypotf(a.x - b.x, a.z - b.z); };

    for (int k = 1; k < 8; k++)
    {
        Pt p = pos(k);
        if (trail[k].empty() || dist(trail[k].back(), p) > 4) trail[k].push_back(p);
    }
    if (!kart)
    {
        for (int k = 1; k < 8; k++) if (trail[k].size() > 30 && (!kart || trail[k].size() > trail[kart].size())) kart = k;
        last = pos(0);
        return 1u << K_A;
    }

    Pt me = pos(0);
    float speed = dist(me, last);
    if (speed > 0.3f && speed < 60) dir = {me.x - last.x, me.z - last.z};
    bool jumped = speed >= 60;
    last = me;
    auto& t = trail[kart];
    if (jumped || idx == 0)
    {
        // start, or put back on the track: continue from the closest point
        for (size_t i = 0; i < t.size(); i++) if (dist(me, t[i]) < dist(me, t[idx])) idx = i;
    }
    float look = std::clamp(speed * 18, 45.f, 160.f);
    while (idx + 1 < t.size() && dist(me, t[idx]) < look) idx++;

    if (reverse > 0) { reverse--; return (1u << K_B) | (1u << K_LEFT); }
    slow = speed < 0.4f ? slow + 1 : 0;
    if (slow > 100) { slow = 0; reverse = 45; }

    Pt to = {t[idx].x - me.x, t[idx].z - me.z};
    float angle = atan2f(dir.x * to.z - dir.z * to.x, dir.x * to.x + dir.z * to.z) * Opt.PilotSign;
    u32 keys = 1u << K_A;
    if (angle > 0.07f) keys |= 1u << K_RIGHT;
    else if (angle < -0.07f) keys |= 1u << K_LEFT;
    return keys;
}

// ---- window

static void ToggleFullscreen()
{
    static WINDOWPLACEMENT prev = {sizeof(prev)};
    Fullscreen = !Fullscreen;
    if (Fullscreen)
    {
        GetWindowPlacement(Window, &prev);
        MONITORINFO mi = {sizeof(mi)}; GetMonitorInfo(MonitorFromWindow(Window, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtr(Window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(Window, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
    }
    else
    {
        SetWindowLongPtr(Window, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPlacement(Window, &prev);
        SetWindowPos(Window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m)
    {
    case WM_CLOSE: Quit = true; return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (!Opt.Headless && w != SIZE_MINIMIZED) { WinW = std::max<int>(1, LOWORD(l)); WinH = std::max<int>(1, HIWORD(l)); }
        return 0;
    case WM_KEYDOWN:
        if (l & (1 << 30)) return 0; // key repeat
        if (w == VK_TAB) Cfg.Overlay = (Cfg.Overlay + 1) % Overlay_Count;
        else if (w == VK_F1) { Cfg.Crop = !Cfg.Crop; ApplyVideo(); }
        else if (w == VK_F5) SaveStateTo(DataPath(L".state"));
        else if (w == VK_F7) LoadStateFrom(DataPath(L".state"));
        else if (w == VK_F11) ToggleFullscreen();
        else if (w == VK_ESCAPE) { if (Fullscreen) ToggleFullscreen(); }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool ParseArgs()
{
    int argc; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    auto narrow = [](const wchar_t* s) { std::string r; for (; *s; s++) r += (char)*s; return r; };
    for (int i = 1; i < argc; i++)
    {
        std::wstring a = argv[i];
        auto next = [&]() -> const wchar_t* { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"--margin") Cfg.Margin = std::clamp(_wtoi(next()), 0, 128);
        else if (a == L"--scale") Cfg.Scale = std::clamp(_wtoi(next()), 1, 16);
        else if (a == L"--overlay") Cfg.Overlay = std::clamp(_wtoi(next()), 0, Overlay_Count - 1);
        else if (a == L"--hud") Cfg.HUDSet = swscanf(next(), L"%d,%d,%d,%d", &Cfg.HUD[0], &Cfg.HUD[1], &Cfg.HUD[2], &Cfg.HUD[3]) >= 2;
        else if (a == L"--size") swscanf(next(), L"%dx%d", &WinW, &WinH);
        else if (a == L"--headless") Opt.Headless = true;
        else if (a == L"--frames") Opt.Frames = _wtoi(next());
        else if (a == L"--shots") { std::string s = narrow(next()); for (char* t = strtok(s.data(), ","); t; t = strtok(nullptr, ",")) Opt.Shots.push_back(atoi(t)); }
        else if (a == L"--input") ParseScript(narrow(next()));
        else if (a == L"--out") Opt.OutDir = next();
        else if (a == L"--loadstate") Opt.LoadState = next();
        else if (a == L"--savestate") Opt.SaveState = next();
        else if (a == L"--dump") Opt.Dump = next();
        else if (a == L"--poke") { u32 ad, v; if (swscanf(next(), L"%x=%x", &ad, &v) == 2) Opt.Pokes.push_back({ad, v}); }
        else if (a == L"--nopatch") Cfg.NoPatch = true;
        else if (a == L"--autopilot") swscanf(next(), L"%x,%d", &Opt.Autopilot, &Opt.PilotSign);
        else if (a == L"--pokeframes") Opt.PokeFrames = _wtoi(next());
        else if (a == L"--mute") Opt.Mute = true;
        else if (a == L"--data") Opt.DataDir = next();
        else if (a == L"--widebg") Cfg.WideBG = _wtoi(next());
        else if (a == L"--crop") Cfg.Crop = true;
        else if (a == L"--seconds") Opt.Seconds = _wtoi(next());
        else if (a == L"--log") Frontend::MinLogLevel = 0;
        else Opt.Rom = a;
    }
    if (Opt.Rom.empty() && !Opt.Headless)
    {
        wchar_t path[1024] = L"";
        OPENFILENAMEW o = {sizeof(o)}; o.lpstrFile = path; o.nMaxFile = 1024;
        o.lpstrFilter = L"Nintendo DS games (*.nds)\0*.nds\0"; o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&o)) Opt.Rom = path;
    }
    return !Opt.Rom.empty();
}

int main()
{
    SetProcessDPIAware();
    if (!ParseArgs()) return 1;

    wchar_t exe[1024]; GetModuleFileNameW(nullptr, exe, 1024);
    fs::path data = Opt.DataDir.empty() ? fs::path(exe).parent_path() / "data" : fs::path(Opt.DataDir);
    fs::create_directories(data);
    auto u8 = data.u8string(); Frontend::DataDir.assign(u8.begin(), u8.end());

    WNDCLASSW wc = {CS_OWNDC, WndProc}; wc.hInstance = GetModuleHandle(nullptr); wc.lpszClassName = L"WideDS";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    RECT r = {0, 0, WinW, WinH}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    std::wstring title = L"WideDS - " + fs::path(Opt.Rom).stem().wstring() + L"   (Tab: second screen, F1: 16:9 / 4:3, F11: fullscreen)";
    Window = CreateWindowW(L"WideDS", title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                           nullptr, nullptr, wc.hInstance, nullptr);
    if (!Window || !InitWindowGL()) return Fail(L"This program needs a graphics driver with OpenGL 4.3.");

    auto rom = ReadAll(Opt.Rom);
    auto cart = rom.empty() ? nullptr : NDSCart::ParseROM(rom.data(), (u32)rom.size());
    if (!cart) return Fail(L"This file could not be loaded as a Nintendo DS game.");

    Console = std::make_unique<NDS>(NDSArgs {}, nullptr);
    DS = Console.get();
    Cfg.EveryFrame = Opt.Headless;
    LoadProfile(cart->GetHeader().GameCode);
    DS->SetRenderer(std::make_unique<GLRenderer>(*DS, false));
    ApplyVideo();
    DS->SetNDSCart(std::move(cart));
    auto save = ReadAll(DataPath(L".sav"));
    if (!save.empty() && !Opt.Headless) DS->SetNDSSave(save.data(), (u32)save.size());
    DS->Reset();
    DS->SetupDirectBoot(fs::path(Opt.Rom).filename().string());
    DS->Start();
    if (!Opt.LoadState.empty()) LoadStateFrom(Opt.LoadState);

    if (Opt.Headless)
    {
        LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
        s16 sink[4096]; u32 maxpoly = 0; std::map<int, int> aspects;
        for (int n = 0; n <= Opt.Frames && !Frontend::Stopped; n++)
        {
            u32 keys = 0; int tx = -1, ty = -1;
            for (auto& e : Opt.Script) if (n >= e.From && n < e.To) { keys |= e.Keys; if (e.TouchX >= 0) { tx = e.TouchX; ty = e.TouchY; } }
            if (Opt.Autopilot && !keys && tx < 0 && CurScene == Scene_World) keys = Autopilot();
            ApplyInput(keys, tx >= 0, tx, ty);
            if (!Opt.PokeFrames || n < Opt.PokeFrames)
                for (auto [ad, v] : Opt.Pokes) DS->ARM9Write32(ad, v);
            ApplyGamePatches();
            DS->RunFrame();
            UpdateScene();
            maxpoly = std::max(maxpoly, DS->GPU.GPU3D.RenderNumPolygons);
            if (auto& m = DS->GPU.GPU3D.ProjMatrix; CurScene == Scene_World && m[15] == 0 && m[0] > 0) aspects[(m[5] * 100 + m[0] / 2) / m[0]]++;
            while (DS->SPU.ReadOutput(sink, 2048) > 0) {}
            if (std::find(Opt.Shots.begin(), Opt.Shots.end(), n) != Opt.Shots.end())
            {
                wchar_t name[64]; swprintf(name, 64, L"%05d.png", n);
                Screenshot((fs::path(Opt.OutDir) / name).wstring());
                printf("frame %d: %u polygons, dispcnt A %08X B %08X, capture %08X, swap %d, scene %d\n", n, DS->GPU.GPU3D.RenderNumPolygons,
                       DS->GPU.GPU2D_A.DispCnt, DS->GPU.GPU2D_B.DispCnt, DS->GPU.CaptureCnt, (int)DS->GPU.ScreenSwap, (int)CurScene);
            }
        }
        QueryPerformanceCounter(&t1);
        double s = double(t1.QuadPart - t0.QuadPart) / f.QuadPart;
        printf("%d frames in %.1f s (%.0f fps), max %u polygons, GL error %u\n", Opt.Frames, s, Opt.Frames / s, maxpoly, glGetError());
        printf("camera aspects during races:"); for (auto [a, n] : aspects) printf(" %.2f (%d frames)", a / 100.0, n); printf("\n");
        auto& pm = DS->GPU.GPU3D.ProjMatrix;
        printf("projection: x %d, y %d, w %d, aspect %.3f\n", pm[0], pm[5], pm[15], pm[0] ? (double)pm[5] / pm[0] : 0.0);
        if (!Opt.SaveState.empty()) SaveStateTo(Opt.SaveState);
        if (!Opt.Dump.empty()) { WriteAll(Opt.Dump, DS->MainRAM, 0x400000); WriteAll(Opt.Dump + L".dtcm", DS->ARM9.DTCM, 0x4000); WriteAll(Opt.Dump + L".itcm", DS->ARM9.ITCM, 0x8000); WriteAll(Opt.Dump + L".oam", DS->GPU.OAM, 0x800); }
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 0); // nothing to save, skip GL teardown
    }

    ShowWindow(Window, SW_SHOW);
    if (!Opt.Mute) Audio.Open();
    timeBeginPeriod(1);
    LARGE_INTEGER freq, now; QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&now);
    const double period = freq.QuadPart * (560190.0 / 33513982.0); // one DS frame
    double due = (double)now.QuadPart;
    int frame = 0;
    const LARGE_INTEGER start = now;
    LONGLONG worst = 0;
    while (!Quit && !Frontend::Stopped)
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        int tx = 0, ty = 0; bool touch = MouseTouch(tx, ty);
        ApplyInput(ReadKeys(), touch, tx, ty);
        ApplyGamePatches();
        DS->RunFrame();
        UpdateScene();
        Audio.Push();
        Present(0);
        SwapBuffers(DC);
        LARGE_INTEGER done; QueryPerformanceCounter(&done);
        if (frame > 60) worst = std::max(worst, done.QuadPart - now.QuadPart);
        if (++frame % 60 == 0) FlushSave();
        if (Opt.Seconds && frame >= Opt.Seconds * 60)
        {
            LARGE_INTEGER end; QueryPerformanceCounter(&end);
            printf("%d frames, %.2f fps, slowest frame %.1f ms of work, audio buffers skipped: %d\n", frame,
                   frame / (double(end.QuadPart - start.QuadPart) / freq.QuadPart), worst * 1000.0 / freq.QuadPart, Audio.Skipped);
            break;
        }

        due += period;
        QueryPerformanceCounter(&now);
        if (now.QuadPart > due + period * 4) due = (double)now.QuadPart; // fell behind: don't fast-forward
        while (now.QuadPart < due)
        {
            if (due - now.QuadPart > freq.QuadPart * 0.002) ::Sleep(1);
            QueryPerformanceCounter(&now);
        }
    }
    FlushSave();
    Audio.Close();
    timeEndPeriod(1);
    Console.reset();
    return 0;
}
