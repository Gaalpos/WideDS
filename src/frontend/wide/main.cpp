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
#include "NDS.h"
#include "NDSCart.h"
#include "GPU.h"
#include "GPU_OpenGL.h"
#include "SPU.h"
#include "Args.h"
#include "Savestate.h"
#include "Platform.h"
#include "Frontend.h"

using namespace melonDS;
namespace fs = std::filesystem;

namespace Frontend
{
std::string DataDir;
int MinLogLevel = Platform::LogLevel::Warn;
bool Stopped = false;
std::vector<u8> SaveData;
bool SaveDirty = false;
}

// ---- options and state

enum { Overlay_Corner, Overlay_Large, Overlay_Off, Overlay_Swapped, Overlay_Count };

struct Rect { float x, y, w, h; };

struct InputEvent { int From, To; u32 Keys; int TouchX, TouchY; };

static struct
{
    std::wstring Rom;
    int Margin = 43;            // 342x192 = 16:9
    int Scale = 4;
    int Overlay = Overlay_Corner;
    float OverlayAlpha = 0.85f;
    int HUD[4] = {0, 256, 192, 192};
    bool HUDSet = false, NoPatch = false;
    bool Headless = false, Raw = false;
    bool Mute = false;
    int WideBG = -1;
    std::wstring DataDir;
    int PokeFrames = 0;         // testing: stop writing --poke values after this many frames
    u32 Autopilot = 0;          // testing: address of the pointer to the kart array
    int PilotSign = 1;
    bool Crop = false;          // show only the original 4:3 part
    int Frames = 0, Seconds = 0;
    std::vector<int> Shots;
    std::vector<InputEvent> Script;
    std::wstring OutDir = L".", LoadState, SaveState, Dump;
    std::vector<std::pair<u32, u32>> Pokes;
} Opt;

static std::unique_ptr<NDS> DS;
static HWND Window;
static HDC DC;
static int WinW = 1366, WinH = 768;
static bool Quit, Fullscreen;
static GLuint BlitProg, BlitVAO;
static GLint LocRect, LocSrc, LocLayer, LocAlpha;
static Rect TouchArea {};

// ---- per-game settings

// a camera aspect ratio (fixed point, 0x1000 = 1.0) in the game's memory, to make
// the game itself use the wide view. this way it doesn't leave out objects that
// are only visible in the extra area. only touched if the words around it match,
// so other versions of the game are left alone.
struct AspectPatch { u32 Addr, Before, After; };

struct Profile { const char* Code; int HUD[4]; std::vector<AspectPatch> Aspect; std::vector<GPU::WideTag> Tags; float OverlayY; int WideBG; };
// OverlayY: height of the small screen, from 0 (top) to 1 (bottom)
// WideBG: 2D background layers that continue outside of the regular picture
static const Profile Profiles[] =
{
    // Mario Kart DS: item box and position on the left, lap counter on the right.
    // the countdown and finish messages stay in the middle
    {"AMC", {64, 176, 64, 136},
     {{0x020775D0, 0x0215D4B4, 0x02175620}}, // Europe rev 1: race camera
     // name tags of the other karts: line, name, emblem, emblem frame
     {{196608, -191700}, {135168, -168837}, {41861, -339163}, {49393, -339163}},
     1, 0},
    // New Super Mario Bros.: the levels are 2D and the game keeps enough of them loaded.
    // the small screen goes below the timer
    {"A2D", {0, 256, 192, 192}, {}, {}, 0.12f, 1<<1 | 1<<2 | 1<<3},
};

static const Profile* CurProfile = nullptr;

static void LoadProfile(const char* gamecode)
{
    for (auto& p : Profiles)
        if (!strncmp(p.Code, gamecode, 3)) CurProfile = &p;
    if (CurProfile && !Opt.HUDSet) memcpy(Opt.HUD, CurProfile->HUD, sizeof(Opt.HUD));
}

static void ApplyGamePatches()
{
    if (!CurProfile || Opt.NoPatch) return;
    u32 aspect = Opt.Margin ? ((256 + Opt.Margin * 2) * 0x1000 + 96) / 192 : 0x1555;
    for (auto& p : CurProfile->Aspect)
    {
        auto word = [](u32 addr) { u32 v; memcpy(&v, &DS->MainRAM[addr & 0x3FFFFC], 4); return v; };
        u32 cur = word(p.Addr);
        if (word(p.Addr - 4) == p.Before && word(p.Addr + 4) == p.After && cur != aspect && cur >= 0x1000 && cur < 0x4000)
            DS->ARM9Write32(p.Addr, aspect);
    }
}

// ---- what the main screen is showing

enum Scene { Scene_Menu, Scene_World, Scene_DualWorld };

static Scene CurScene = Scene_Menu;
static bool SidesFilled(int layer, bool& uniform);
static int WorldScreen = 0;         // which screen has the world: 0 = top, 1 = bottom

static void UpdateScene()
{
    u32 cnt = DS->GPU.GPU2D_A.DispCnt;
    bool cap = DS->GPU.CaptureCnt & (1u << 31);
    static int dualframes = 0, pending = 0;
    static Scene last = Scene_Menu;
    // 3D on both screens works by capturing every frame. hold it for a few frames
    if (cap && (cnt & (1<<3))) dualframes = 4; else if (dualframes) dualframes--;

    Scene s = Scene_Menu;
    if (dualframes) s = Scene_DualWorld;
    else if (((cnt >> 16) & 3) == 1 && ((cnt & (1<<3)) || (DS->GPU.WideBG & 1)))
    {
        // 3D is also used for menus and models in front of a 2D background. it is only a
        // world that can be shown wide if there is something to see in the extra area
        static bool world = false;
        static int frames = 0, against = 0;
        if (++frames % 2 == 0)
        {
            bool uniform, filled = SidesFilled(DS->GPU.ScreenSwap ? 0 : 1, uniform);
            // no way to know while the picture is faded out
            if (uniform || filled == world) against = 0;
            else if (++against >= (world ? 4 : 2)) { world = filled; against = 0; }
        }
        if (world) s = Scene_World;
    }

    // don't let the layout flicker during transitions
    pending = (s == last) ? pending + 1 : 0;
    last = s;
    if (pending >= 3) CurScene = s;
    WorldScreen = (CurScene == Scene_World && !DS->GPU.ScreenSwap) ? 1 : 0;
}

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

static bool InitGL()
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
    if (!gladLoadGL()) return false;
    auto swapint = (BOOL(WINAPI*)(int))wglGetProcAddress("wglSwapIntervalEXT");
    if (swapint) swapint(0);

    const char* vs = "#version 330\nuniform vec4 uRect; uniform vec4 uSrc; out vec2 uv;"
        "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); uv = uSrc.xy + p * uSrc.zw;"
        "gl_Position = vec4(uRect.x + p.x * uRect.z, uRect.y - p.y * uRect.w, 0, 1); }";
    const char* fs_ = "#version 330\nuniform sampler2DArray uTex; uniform float uLayer; uniform float uAlpha; in vec2 uv; out vec4 o;"
        "void main(){ o = vec4(texture(uTex, vec3(uv, uLayer)).rgb, uAlpha); }";
    BlitProg = glCreateProgram();
    for (auto [type, src] : {std::pair{GL_VERTEX_SHADER, vs}, {GL_FRAGMENT_SHADER, fs_}})
    {
        GLuint s = glCreateShader(type); glShaderSource(s, 1, &src, nullptr); glCompileShader(s);
        glAttachShader(BlitProg, s); glDeleteShader(s);
    }
    glLinkProgram(BlitProg);
    GLint ok; glGetProgramiv(BlitProg, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    LocRect = glGetUniformLocation(BlitProg, "uRect"); LocSrc = glGetUniformLocation(BlitProg, "uSrc");
    LocLayer = glGetUniformLocation(BlitProg, "uLayer"); LocAlpha = glGetUniformLocation(BlitProg, "uAlpha");
    glGenVertexArrays(1, &BlitVAO);
    return true;
}

static void ApplyVideo()
{
    DS->GPU.WideMargin = Opt.Margin;
    const int nohud[4] = {0, 256, 192, 192};
    if (CurProfile) DS->GPU.WideTags = CurProfile->Tags;
    DS->GPU.WideBG = Opt.WideBG >= 0 ? Opt.WideBG : CurProfile ? CurProfile->WideBG : 0;
    memcpy(DS->GPU.WideHUD, Opt.Crop ? nohud : Opt.HUD, sizeof(Opt.HUD));
    RendererSettings rs {};
    rs.ScaleFactor = Opt.Scale;
    rs.HiresCoordinates = true;
    rs.BetterPolygons = true;
    DS->GetRenderer().SetRenderSettings(rs);
}

// draws a DS screen into a rectangle given in window pixels
static void Blit(int layer, const Rect& r, bool wide, float alpha)
{
    float total = 256.f + Opt.Margin * 2;
    glUniform4f(LocRect, r.x / WinW * 2 - 1, 1 - r.y / WinH * 2, r.w / WinW * 2, r.h / WinH * 2);
    if (wide) glUniform4f(LocSrc, 0, 0, 1, 1);
    else glUniform4f(LocSrc, Opt.Margin / total, 0, 256 / total, 1);
    glUniform1f(LocLayer, (float)layer);
    glUniform1f(LocAlpha, alpha);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static Rect Fit(float aspect)
{
    float w = (float)WinW, h = w / aspect;
    if (h > WinH) { h = (float)WinH; w = h * aspect; }
    return {(WinW - w) / 2, (WinH - h) / 2, w, h};
}

static void BeginBlit()
{
    void *tex = nullptr, *unused = nullptr;
    DS->GPU.GetFramebuffers(&tex, &unused);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(BlitProg);
    glBindVertexArray(BlitVAO);
    glActiveTexture(GL_TEXTURE0);
    if (tex) glBindTexture(GL_TEXTURE_2D_ARRAY, *(GLuint*)tex);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
}

// reads a small copy of a screen
static const int SmallW = 342, SmallH = 48;
static const u8* ReadSmall(int layer, bool wide)
{
    static GLuint fb = 0, tex = 0;
    static u8 px[SmallW * SmallH * 4];
    GLint oldfb; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldfb);
    if (!fb)
    {
        glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SmallW, SmallH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glViewport(0, 0, SmallW, SmallH);
    Blit(layer, {0, 0, (float)WinW, (float)WinH}, wide, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, SmallW, SmallH, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_FRAMEBUFFER, oldfb);
    glViewport(0, 0, WinW, WinH);
    return px;
}

static bool OneColor(const u8* px, int x0, int x1)
{
    for (int y = 0; y < SmallH; y++)
        for (int x = x0; x < x1; x++)
            for (int c = 0; c < 3; c++)
                if (abs(px[(y * SmallW + x) * 4 + c] - px[x0 * 4 + c]) > 6) return false;
    return true;
}

// how much of an area has the same color, the one that is most common in it (0-1)
static float MainColorShare(const u8* px, int x0, int x1)
{
    std::map<u32, int> count; int most = 0;
    for (int y = 0; y < SmallH; y++)
        for (int x = x0; x < x1; x++)
        {
            const u8* p = &px[(y * SmallW + x) * 4];
            most = std::max(most, ++count[(p[0] >> 3) | ((p[1] >> 3) << 8) | ((p[2] >> 3) << 16)]);
        }
    return (float)most / (SmallH * (x1 - x0));
}

// whether the areas left and right of the regular picture are a part of it. they aren't if
// they are mostly empty and the picture ends where they begin. just being empty is fine, for
// example around a small room.
static bool SidesFilled(int layer, bool& uniform)
{
    BeginBlit();
    const u8* px = ReadSmall(layer, true);
    uniform = OneColor(px, 0, SmallW);
    int side = SmallW * Opt.Margin / (256 + Opt.Margin * 2);
    if (side < 4) return false;

    int cut = 0;
    for (int y = 0; y < SmallH; y++)
    {
        const u8* row = &px[y * SmallW * 4];
        auto differs = [&](int x0, int x1)
        {
            int d = 0;
            for (int c = 0; c < 3; c++) d = std::max(d, abs(row[x0 * 4 + c] - row[x1 * 4 + c]));
            return d > 24;
        };
        cut += differs(side - 2, side + 1) + differs(SmallW - side + 1, SmallW - side - 2);
    }
    bool empty = MainColorShare(px, 0, side - 1) + MainColorShare(px, SmallW - side + 1, SmallW) > 1.4f;
    return !(empty && cut > SmallH * 2 * 0.4f);
}

// whether a screen is just one color, for example because the game isn't using it.
// checks a small copy of the picture, a few times per second
static bool IsBlank(int layer)
{
    static GLuint fb = 0, tex = 0;
    static int wait = 0, lastlayer = -1;
    static bool blank = false;
    if (!Opt.Headless && layer == lastlayer && wait-- > 0) return blank;
    lastlayer = layer; wait = 5;

    blank = OneColor(ReadSmall(layer, false), 0, SmallW);
    return blank;
}

static void Present(GLuint target)
{
    void *tex = nullptr, *unused = nullptr;
    DS->GPU.GetFramebuffers(&tex, &unused);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, WinW, WinH);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    if (tex)
    {
        glUseProgram(BlitProg);
        glBindVertexArray(BlitVAO);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, *(GLuint*)tex);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glEnable(GL_BLEND); glBlendEquation(GL_FUNC_ADD); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        float wide = Opt.Crop ? 256.f / 192.f : (256.f + Opt.Margin * 2) / 192.f;
        TouchArea = {};
        if (Opt.Overlay == Overlay_Swapped)
        {
            TouchArea = Fit(256.f / 192.f);
            Blit(1, TouchArea, false, 1);
        }
        else
        {
            Rect m = Fit(wide);
            if (CurScene == Scene_Menu && Opt.Overlay != Overlay_Off && (float)WinW / WinH > 1.5f)
            {
                // menus: both screens next to each other, as large as possible
                Rect both = Fit(2 * 256.f / 192.f);
                Rect left = {both.x, both.y, both.w / 2, both.h};
                TouchArea = {both.x + both.w / 2, both.y, both.w / 2, both.h};
                Blit(0, left, false, 1);
                Blit(1, TouchArea, false, 1);
            }
            else Blit(WorldScreen, m, !Opt.Crop, 1);
            if (WorldScreen == 1)
            {
                // the touch screen is the middle of the main picture
                float w = m.h * 4 / 3;
                TouchArea = {m.x + (m.w - w) / 2, m.y, w, m.h};
            }
            if (CurScene == Scene_World && Opt.Overlay != Overlay_Off && !IsBlank(1 - WorldScreen))
            {
                float h = m.h * (Opt.Overlay == Overlay_Large ? 0.6f : 0.32f), w = h * 4 / 3, pad = m.h * 0.02f;
                // text is usually at the bottom, so stay clear of it
                float y = CurProfile ? CurProfile->OverlayY : 0;
                Rect o = {m.x + m.w - w - pad, m.y + pad + (m.h - h - pad * 2) * y, w, h};
                if (WorldScreen == 0) TouchArea = o;
                Blit(1 - WorldScreen, o, false, Opt.OverlayAlpha);
            }
        }
        glDisable(GL_BLEND);
    }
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
        if (w == VK_TAB) Opt.Overlay = (Opt.Overlay + 1) % Overlay_Count;
        else if (w == VK_F1) { Opt.Crop = !Opt.Crop; ApplyVideo(); }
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
        if (a == L"--margin") Opt.Margin = std::clamp(_wtoi(next()), 0, 128);
        else if (a == L"--scale") Opt.Scale = std::clamp(_wtoi(next()), 1, 16);
        else if (a == L"--overlay") Opt.Overlay = std::clamp(_wtoi(next()), 0, Overlay_Count - 1);
        else if (a == L"--hud") Opt.HUDSet = swscanf(next(), L"%d,%d,%d,%d", &Opt.HUD[0], &Opt.HUD[1], &Opt.HUD[2], &Opt.HUD[3]) >= 2;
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
        else if (a == L"--nopatch") Opt.NoPatch = true;
        else if (a == L"--autopilot") swscanf(next(), L"%x,%d", &Opt.Autopilot, &Opt.PilotSign);
        else if (a == L"--pokeframes") Opt.PokeFrames = _wtoi(next());
        else if (a == L"--mute") Opt.Mute = true;
        else if (a == L"--data") Opt.DataDir = next();
        else if (a == L"--widebg") Opt.WideBG = _wtoi(next());
        else if (a == L"--crop") Opt.Crop = true;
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
    if (!Window || !InitGL()) return Fail(L"This program needs a graphics driver with OpenGL 4.3.");

    auto rom = ReadAll(Opt.Rom);
    auto cart = rom.empty() ? nullptr : NDSCart::ParseROM(rom.data(), (u32)rom.size());
    if (!cart) return Fail(L"This file could not be loaded as a Nintendo DS game.");

    DS = std::make_unique<NDS>(NDSArgs {}, nullptr);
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
    DS.reset();
    return 0;
}
