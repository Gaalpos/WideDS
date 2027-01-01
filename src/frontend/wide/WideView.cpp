/*
    WideDS (GPLv3+): what makes a DS game fit one wide screen. See WideView.h.
*/
#include <algorithm>
#include <map>
#include <math.h>
#include <memory>
#include <stdlib.h>
#include <string.h>
#include "WideView.h"
#include "GPU_OpenGL.h"
#include "OpenGLES.h"
#include "Platform.h"

namespace Wide
{

Settings Cfg;
NDS* DS = nullptr;
int WinW = 1366, WinH = 768;
Rect TouchArea {};
Scene CurScene = Scene_Menu;

static GLuint BlitProg, BlitVAO, CursorProg, SmallFB, SmallTex;
static GLint LocRect, LocSrc, LocLayer, LocAlpha, LocCursorRect, LocCursorColor;

// ---- per-game settings

// a camera aspect ratio (fixed point, 0x1000 = 1.0) in the game's memory, to make
// the game itself use the wide view. this way it doesn't leave out objects that
// are only visible in the extra area. only touched if the words around it match,
// so other versions of the game are left alone.
struct AspectPatch { u32 Addr, Before, After; };

struct Profile { const char* Code; int HUD[4]; std::vector<AspectPatch> Aspect; std::vector<GPU::WideTag> Tags; float OverlayY; int WideBG; int MainScreen; bool OnlyMain; bool Flat = false; bool Menus = false; };
// OverlayY: height of the small screen, from 0 (top) to 1 (bottom)
// WideBG: 2D background layers that continue outside of the regular picture
// MainScreen: where the action is when the world spans both screens: 0 = top, 1 = bottom
// OnlyMain: the other screen has nothing but more of the same view, so it can be left out
// Menus: the town of Animal Crossing moves to the top screen while the touch screen has a menu. see UpdateMenu
// Flat: a 2D game that uses 3D only for effects. always shows both screens side by side
static const Profile Profiles[] =
{
    // Mario Kart DS: item box and position on the left, lap counter on the right.
    // the countdown and finish messages stay in the middle
    {"AMC", {64, 176, 64, 136},
     {{0x020775D0, 0x0215D4B4, 0x02175620}}, // Europe: race camera
     // name tags of the other karts: line, name, emblem, emblem frame
     {{196608, -191700}, {135168, -168837}, {41861, -339163}, {49393, -339163}},
     1, 0, 0, true},
    // New Super Mario Bros.: the levels are 2D and the game keeps enough of them loaded.
    // the small screen goes below the timer
    {"A2D", {0, 256, 192, 192}, {}, {}, 0.12f, 1<<1 | 1<<2 | 1<<3, 0, false},
    // Dragon Quest IV, V and VI: the party is on the bottom screen
    {"YIV", {0, 256, 192, 192}, {}, {}, 0, 0, 1, false},
    {"YV5", {0, 256, 192, 192}, {}, {}, 0, 0, 1, false},
    {"YVI", {0, 256, 192, 192}, {}, {}, 0, 0, 1, false},
    // Contra 4: the levels span both screens
    {"YCT", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    // Castlevania: Dawn of Sorrow, Portrait of Ruin and Order of Ecclesia
    {"ACV", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"ACB", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"YR9", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    // Rune Factory 1 to 3: places are 2D pictures with 3D objects in them
    {"ARF", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"A6N", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"BRF", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    // Phoenix Wright 1 to 3 and Miles Edgeworth: the title of an episode stays while the other screen tells the story
    {"AGY", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"A2G", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"YG3", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"C32", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    // N+, Space Invaders Extreme 1 and 2
    {"YNX", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"YXX", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    {"CV8", {0, 256, 192, 192}, {}, {}, 0, 0, 0, false, true},
    // Animal Crossing: Wild World
    {"ADM", {0, 256, 192, 192}, {}, {}, 0, 0, 1, false, false, true},
};

static const Profile* CurProfile = nullptr;

void LoadProfile(const char* gamecode)
{
    CurProfile = nullptr;
    for (auto& p : Profiles)
        if (!strncmp(p.Code, gamecode, 3)) CurProfile = &p;
    if (CurProfile && !Cfg.HUDSet) memcpy(Cfg.HUD, CurProfile->HUD, sizeof(Cfg.HUD));
}

void ApplyGamePatches()
{
    if (!CurProfile || Cfg.NoPatch) return;
    u32 aspect = Cfg.Margin ? ((256 + Cfg.Margin * 2) * 0x1000 + 96) / 192 : 0x1555;
    for (auto& p : CurProfile->Aspect)
    {
        auto word = [](u32 addr) { u32 v; memcpy(&v, &DS->MainRAM[addr & 0x3FFFFC], 4); return v; };
        u32 cur = word(p.Addr);
        if (word(p.Addr - 4) == p.Before && word(p.Addr + 4) == p.After && cur != aspect && cur >= 0x1000 && cur < 0x4000)
            DS->ARM9Write32(p.Addr, aspect);
    }
}

// ---- what the main screen is showing

static bool SidesFilled(const u8* px, bool& uniform);
static int WorldScreen = 0;         // which screen has the world: 0 = top, 1 = bottom

// a small copy of a screen on its way from the GPU. waiting for it would be slow, so it's used a few frames later
struct Probe { GLuint PBO = 0; int Layer = 0, Wait = 0; bool Busy = false; };
static Probe WorldProbe, ScreenProbe[2];
static const u8* ReadSmall(Probe& p, int layer, bool wide);

// when both screens show 3D, they take turns: only one of them is drawn in each frame, and the
// other one repeats a copy that has no extra area. this keeps the last wide picture of the main one
static struct { GLuint Tex = 0, FB = 0; int W = 0, H = 0; bool Valid = false; } Held;
static void HoldScreen(int layer);

static struct
{
    int DualFrames, Pending, Frames, Against;
    Scene Last;
    bool World;
    struct { bool Empty; int Wait, For; } Screen[2];
    int Wipe;   // Animal Crossing: for how long a pattern may still be moving over the town, before or after a menu
    int Dots;   // Animal Crossing: for how long the touch screen may still have nothing but that pattern
    int Panel;  // Animal Crossing: size of the menu, from 0 (everything) to PanelSteps (a part of the picture)
    int Single; // menus: 1 + the only screen that is worth showing, or 0 for both
} State;

void ResetScene()
{
    State = {};
    CurScene = Scene_Menu;
    WorldScreen = 0;
    TouchArea = {};
}

static int BaseWideBG() { return Cfg.WideBG >= 0 ? Cfg.WideBG : CurProfile ? CurProfile->WideBG : 0; }

// Animal Crossing opens a menu like this: a pattern of dots covers the town on the touch screen, the town
// moves to the top screen (the camera comes down from the sky), and the menu slides in over the dots. closing
// it is the same backwards. here the dots cover the whole wide picture, and then shrink to the size of the menu
static const int PanelSteps = 14;
static bool MenuOpen() { return CurProfile && CurProfile->Menus && CurScene == Scene_World && WorldScreen == 0; }

static void UpdateMenu()
{
    auto& st = State;
    u32 a = DS->GPU.GPU2D_A.DispCnt, b = DS->GPU.GPU2D_B.DispCnt;
    bool top = DS->GPU.DrawnScreenSwap;
    // the dots are on layer 2. text is there too, but it doesn't use window 1
    bool layer = !top && (a & (1<<10)), window = a & (1<<14);
    // these settings change shortly before the screens do
    if (top && ((b >> 8) & 0xF) == 4) st.Dots = 3; else if (st.Dots) st.Dots--;
    bool dots = top && st.Dots;
    // it takes some frames without the window until the town is on the other screen
    if (top || (layer && window)) st.Wipe = 8;
    else if (st.Wipe) st.Wipe--;
    if (!top) st.Panel = st.Wipe ? 0 : PanelSteps;
    else if (dots) st.Panel = std::max(st.Panel - 1, 0);
    else st.Panel = std::min(st.Panel + 1, PanelSteps);
    // for both screens, so they are ready when the town goes to the other one
    DS->GPU.WideBG = BaseWideBG() | ((layer && st.Wipe) || dots ? 1<<0 | 1<<2 | 1<<4 : 0);
    DS->GPU.WideBGSub = (top ? st.Panel < PanelSteps : st.Wipe > 0) ? 1<<0 | 1<<2 : 0;
}

void UpdateScene()
{
    auto& st = State;
    u32 cnt = DS->GPU.GPU2D_A.DispCnt;
    bool menus = CurProfile && CurProfile->Menus;
    if (menus) UpdateMenu();
    // the sky looks like a picture without anything at the sides
    bool sky = menus && st.World && DS->GPU.DrawnScreenSwap && (cnt & 7) == 1;
    bool cap = DS->GPU.CaptureCnt & (1u << 31);
    // 3D on both screens works by capturing every frame. hold it for a few frames
    if (cap && (cnt & (1<<3))) st.DualFrames = 4; else if (st.DualFrames) st.DualFrames--;

    Scene s = Scene_Menu;
    if (st.DualFrames) s = Scene_DualWorld;
    else if (!(CurProfile && CurProfile->Flat) && ((cnt >> 16) & 3) == 1 && ((cnt & (1<<3)) || (DS->GPU.WideBG & 1)))
    {
        // 3D is also used for menus and models in front of a 2D background. it is only a
        // world that can be shown wide if there is something to see in the extra area
        const u8* px = sky || (menus && !DS->GPU.DrawnScreenSwap && st.Wipe) || (Cfg.EveryFrame && ++st.Frames % 2) ? nullptr : ReadSmall(WorldProbe, DS->GPU.DrawnScreenSwap ? 0 : 1, true);
        if (px)
        {
            bool uniform, filled = SidesFilled(px, uniform);
            // no way to know while the picture is faded out
            if (uniform || filled == st.World) st.Against = 0;
            else if (++st.Against >= (st.World ? 4 : 2)) { st.World = filled; st.Against = 0; }
        }
        if (st.World) s = Scene_World;
    }

    // don't let the layout flicker during transitions
    st.Pending = (s == st.Last) ? st.Pending + 1 : 0;
    st.Last = s;
    if (st.Pending >= 3) CurScene = s;
    int live = DS->GPU.DrawnScreenSwap ? 0 : 1;
    if (CurScene == Scene_DualWorld)
    {
        WorldScreen = CurProfile ? CurProfile->MainScreen : 0;
        if (cap && live == WorldScreen) HoldScreen(live);
    }
    else
    {
        WorldScreen = CurScene == Scene_World ? live : 0;
        Held.Valid = false;
    }
}

// ---- drawing

static GLuint BuildProgram(const char* vs, const char* fs)
{
    GLuint prog = glCreateProgram();
    for (auto [type, src] : {std::pair{GL_VERTEX_SHADER, vs}, {GL_FRAGMENT_SHADER, fs}})
    {
        const char* parts[2] = {OpenGL::IsES ? "#version 300 es\nprecision highp float; precision highp int; precision highp sampler2DArray;\n" : "#version 330\n", src};
        GLuint s = glCreateShader(type); glShaderSource(s, 2, parts, nullptr); glCompileShader(s);
        glAttachShader(prog, s); glDeleteShader(s);
    }
    glLinkProgram(prog);
    GLint ok; glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok) return prog;
    char log[512] = ""; glGetProgramInfoLog(prog, sizeof(log), nullptr, log);
    Platform::Log(Platform::LogLevel::Error, "WideDS: shader error: %s\n", log);
    glDeleteProgram(prog);
    return 0;
}

bool InitGL()
{
    BlitProg = BuildProgram("uniform vec4 uRect; uniform vec4 uSrc; out vec2 uv;"
        "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); uv = uSrc.xy + p * uSrc.zw;"
        "gl_Position = vec4(uRect.x + p.x * uRect.z, uRect.y - p.y * uRect.w, 0, 1); }",
        "uniform sampler2DArray uTex; uniform float uLayer; uniform float uAlpha; in vec2 uv; out vec4 o;"
        "void main(){ o = vec4(texture(uTex, vec3(uv, uLayer)).rgb, uAlpha); }");
    CursorProg = BuildProgram("uniform vec4 uRect;"
        "void main(){ vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);"
        "gl_Position = vec4(uRect.x + p.x * uRect.z, uRect.y - p.y * uRect.w, 0, 1); }",
        "uniform vec4 uColor; out vec4 o; void main(){ o = uColor; }");
    if (!BlitProg || !CursorProg) return false;
    LocRect = glGetUniformLocation(BlitProg, "uRect"); LocSrc = glGetUniformLocation(BlitProg, "uSrc");
    LocLayer = glGetUniformLocation(BlitProg, "uLayer"); LocAlpha = glGetUniformLocation(BlitProg, "uAlpha");
    LocCursorRect = glGetUniformLocation(CursorProg, "uRect"); LocCursorColor = glGetUniformLocation(CursorProg, "uColor");
    glGenVertexArrays(1, &BlitVAO);
    return true;
}

void DropGL()
{
    BlitProg = CursorProg = BlitVAO = SmallFB = SmallTex = 0;
    Held = {};
    WorldProbe = ScreenProbe[0] = ScreenProbe[1] = {};
}

void FreeGL()
{
    if (BlitProg) glDeleteProgram(BlitProg);
    if (CursorProg) glDeleteProgram(CursorProg);
    if (BlitVAO) glDeleteVertexArrays(1, &BlitVAO);
    if (SmallFB) glDeleteFramebuffers(1, &SmallFB);
    if (SmallTex) glDeleteTextures(1, &SmallTex);
    if (Held.FB) glDeleteFramebuffers(1, &Held.FB);
    if (Held.Tex) glDeleteTextures(1, &Held.Tex);
    for (Probe* p : {&WorldProbe, &ScreenProbe[0], &ScreenProbe[1]}) if (p->PBO) glDeleteBuffers(1, &p->PBO);
    DropGL();
}

// which elements move out to the edges, with the choices for each side
void ApplyHUD()
{
    int hud[4] = {0, 256, 192, 192};
    if (!Cfg.Crop)
    {
        memcpy(hud, Cfg.HUD, sizeof(hud));
        // for games without a profile: a quarter of the picture at each side
        if (Cfg.Side[0] == Side_Inside) hud[0] = 0;
        else if (Cfg.Side[0] == Side_Edge && hud[0] <= 0) hud[0] = 64;
        if (Cfg.Side[1] == Side_Inside) hud[1] = 256 + Cfg.Margin;
        else if (Cfg.Side[1] == Side_Edge && hud[1] >= 256) hud[1] = 192;
    }
    memcpy(DS->GPU.WideHUD, hud, sizeof(hud));
}

void ApplyVideo()
{
    DS->GPU.WideMargin = Cfg.Margin;
    DS->GPU.WideTags.clear();
    if (CurProfile) DS->GPU.WideTags = CurProfile->Tags;
    DS->GPU.WideBG = BaseWideBG();
    DS->GPU.WideBGSub = 0;
    ApplyHUD();
    RendererSettings rs {};
    rs.ScaleFactor = Cfg.Scale;
    rs.HiresCoordinates = true;
    rs.BetterPolygons = true;
    DS->GetRenderer().SetRenderSettings(rs);
}

// draws a DS screen into a rectangle given in window pixels, with this much of the extra area at each side
static void BlitPart(int layer, const Rect& r, float margin, float alpha)
{
    float total = 256.f + Cfg.Margin * 2;
    glUniform4f(LocRect, r.x / WinW * 2 - 1, 1 - r.y / WinH * 2, r.w / WinW * 2, r.h / WinH * 2);
    glUniform4f(LocSrc, (Cfg.Margin - margin) / total, 0, (256 + margin * 2) / total, 1);
    glUniform1f(LocLayer, (float)layer);
    glUniform1f(LocAlpha, alpha);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void Blit(int layer, const Rect& r, bool wide, float alpha) { BlitPart(layer, r, wide ? (float)Cfg.Margin : 0, alpha); }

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

static void HoldScreen(int layer)
{
    BeginBlit();
    int w = (256 + Cfg.Margin * 2) * Cfg.Scale, h = 192 * Cfg.Scale;
    if (!Held.Tex) { glGenTextures(1, &Held.Tex); glGenFramebuffers(1, &Held.FB); }
    glBindFramebuffer(GL_FRAMEBUFFER, Held.FB);
    if (Held.W != w || Held.H != h)
    {
        GLint before; glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &before);
        glBindTexture(GL_TEXTURE_2D_ARRAY, Held.Tex);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, w, h, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, Held.Tex, 0, 0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, before);
        Held.W = w; Held.H = h;
    }
    glViewport(0, 0, w, h);
    // upside down, like the screens themselves
    Blit(layer, {0, (float)WinH, (float)WinW, -(float)WinH}, true, 1);
    Held.Valid = true;
}

// reads a small copy of a screen. returns null while there is no new one
static const int SmallW = 342, SmallH = 48;
static const u8* ReadSmall(Probe& p, int layer, bool wide)
{
    static u8 px[SmallW * SmallH * 4];
    if (!p.Busy)
    {
        BeginBlit();
        if (!SmallFB)
        {
            glGenTextures(1, &SmallTex); glBindTexture(GL_TEXTURE_2D, SmallTex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SmallW, SmallH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glBindTexture(GL_TEXTURE_2D, 0);
            glGenFramebuffers(1, &SmallFB); glBindFramebuffer(GL_FRAMEBUFFER, SmallFB);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, SmallTex, 0);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, SmallFB);
        glViewport(0, 0, SmallW, SmallH);
        Blit(layer, {0, 0, (float)WinW, (float)WinH}, wide, 1);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        if (Cfg.EveryFrame)
        {
            glReadPixels(0, 0, SmallW, SmallH, GL_RGBA, GL_UNSIGNED_BYTE, px);
            return px;
        }
        if (!p.PBO)
        {
            glGenBuffers(1, &p.PBO);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, p.PBO);
            glBufferData(GL_PIXEL_PACK_BUFFER, sizeof(px), nullptr, GL_STREAM_READ);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, p.PBO);
        glReadPixels(0, 0, SmallW, SmallH, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        p.Busy = true; p.Wait = 3; p.Layer = layer;
        return nullptr;
    }
    if (--p.Wait > 0) return nullptr;
    p.Busy = false;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, p.PBO);
    void* data = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, sizeof(px), GL_MAP_READ_BIT);
    if (data) memcpy(px, data, sizeof(px));
    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return data && p.Layer == layer ? px : nullptr;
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
static bool SidesFilled(const u8* px, bool& uniform)
{
    uniform = OneColor(px, 0, SmallW);
    int side = SmallW * Cfg.Margin / (256 + Cfg.Margin * 2);
    if (side < 4) return false;

    int cut = 0;
    std::map<u32, int> bare; // rows with nothing but one bright color at both sides, by color
    for (int y = 0; y < SmallH; y++)
    {
        const u8* row = &px[y * SmallW * 4];
        auto differs = [&](int x0, int x1)
        {
            int d = 0;
            for (int c = 0; c < 3; c++) d = std::max(d, abs(row[x0 * 4 + c] - row[x1 * 4 + c]));
            return d > 24;
        };
        bool cutl = differs(side - 2, side + 1), cutr = differs(SmallW - side + 1, SmallW - side - 2);
        cut += cutl + cutr;
        if (cutl && cutr && std::max({row[0], row[1], row[2]}) > 40)
        {
            bool same = true;
            for (int x = 0; x < side - 1 && same; x++)
                for (int c = 0; c < 3; c++)
                    if (abs(row[x * 4 + c] - row[c]) > 6 || abs(row[(SmallW - 1 - x) * 4 + c] - row[c]) > 6) same = false;
            if (same) bare[(row[0] >> 3) | ((row[1] >> 3) << 8) | ((row[2] >> 3) << 16)]++;
        }
    }
    bool empty = MainColorShare(px, 0, side - 1) + MainColorShare(px, SmallW - side + 1, SmallW) > 1.4f;
    for (auto& [color, rows] : bare) if (rows > SmallH * 0.3f) return false;
    return !(empty && cut > SmallH * 2 * 0.4f);
}

// whether there is nothing to see on a screen, for example because the game isn't using it:
// every row has just one color, or colors that change slowly
static bool NothingToSee(const u8* px)
{
    for (int y = 0; y < SmallH; y++)
        for (int x = 0; x + 1 < SmallW; x++)
        {
            const u8* p = &px[(y * SmallW + x) * 4];
            for (int c = 0; c < 3; c++) if (abs(p[c] - p[c + 4]) > 6) return false;
        }
    return true;
}

static bool IsEmpty(int layer)
{
    auto& st = State.Screen[layer];
    if (st.Empty) st.For++; else st.For = 0;
    if (!Cfg.EveryFrame && !ScreenProbe[layer].Busy && st.Wait-- > 0) return st.Empty;
    if (const u8* px = ReadSmall(ScreenProbe[layer], layer, false))
    {
        st.Empty = NothingToSee(px);
        st.Wait = 5;
    }
    return st.Empty;
}

// in menus, both screens are next to each other. if the game leaves one of them empty for a
// while, the other can have all the room
static int SingleScreen()
{
    bool empty[2] = {IsEmpty(0), IsEmpty(1)};
    if (empty[0] && empty[1]) return State.Single; // fading
    for (int i = 0; i < 2; i++)
    {
        if (empty[i] && State.Screen[i].For >= 60) State.Single = 1 + (1 - i);
        else if (!empty[i] && State.Single == 1 + (1 - i)) State.Single = 0;
    }
    return State.Single;
}

void Present(GLuint target)
{
    // checked first because it draws elsewhere
    bool wantoverlay = Cfg.Overlay == Overlay_Corner || Cfg.Overlay == Overlay_Large ||
                       (Cfg.Overlay == Overlay_Off && MenuOpen()); // can't be used without seeing it
    bool screenratio43 = (float)WinW / WinH <= 1.5f;
    // on a 4:3 screen, menus don't have room for both screens at full size either
    bool overlay = wantoverlay && (CurScene != Scene_Menu || screenratio43) &&
                   !(CurScene == Scene_DualWorld && CurProfile && CurProfile->OnlyMain) && !IsEmpty(1 - WorldScreen) && !(State.Wipe && WorldScreen == 1);
    int single = wantoverlay && CurScene == Scene_Menu && !screenratio43 ? SingleScreen() : 0;
    // the game may leave the main screen empty for a while, and show a message on the other one
    if (overlay && !MenuOpen() && CurScene == Scene_World && IsEmpty(WorldScreen) && State.Screen[WorldScreen].For >= 80)
    {
        single = 2 - WorldScreen;
        overlay = false;
    }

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

        float wide = Cfg.Crop ? 256.f / 192.f : (256.f + Cfg.Margin * 2) / 192.f;
        TouchArea = {};
        if (Cfg.Overlay == Overlay_Swapped)
        {
            TouchArea = Fit(256.f / 192.f);
            Blit(1, TouchArea, false, 1);
        }
        else
        {
            Rect m = Fit(wide);
            if (single)
            {
                TouchArea = Fit(256.f / 192.f);
                Blit(single - 1, TouchArea, false, 1);
            }
            else if (CurScene == Scene_Menu && Cfg.Overlay != Overlay_Off && !screenratio43)
            {
                // menus: both screens next to each other, as large as possible
                Rect both = Fit(2 * 256.f / 192.f);
                Rect left = {both.x, both.y, both.w / 2, both.h};
                TouchArea = {both.x + both.w / 2, both.y, both.w / 2, both.h};
                Blit(0, left, false, 1);
                Blit(1, TouchArea, false, 1);
            }
            else if (CurScene == Scene_DualWorld && Held.Valid)
            {
                glBindTexture(GL_TEXTURE_2D_ARRAY, Held.Tex);
                Blit(0, m, !Cfg.Crop, 1);
                glBindTexture(GL_TEXTURE_2D_ARRAY, *(GLuint*)tex);
            }
            else Blit(WorldScreen, m, !Cfg.Crop, 1);
            if (WorldScreen == 1 && !single)
            {
                // the touch screen is the middle of the main picture
                float w = m.h * 4 / 3;
                TouchArea = {m.x + (m.w - w) / 2, m.y, w, m.h};
            }
            if (overlay && MenuOpen())
            {
                // as large as possible without covering the town's messages, which are at the bottom
                float t = (float)State.Panel / PanelSteps; t = t * t * (3 - 2 * t);
                float h = m.h * 0.6f, w = h * 4 / 3, pad = m.h * 0.015f, margin = Cfg.Crop ? 0 : Cfg.Margin * (1 - t);
                auto mix = [t](float from, float to) { return from + (to - from) * t; };
                Rect r = {mix(m.x, m.x + m.w - w - pad), mix(m.y, m.y + pad), mix(m.w, w), mix(m.h, h)};
                BlitPart(1, r, margin, 1);
                float px = r.w / (256 + margin * 2);
                TouchArea = {r.x + margin * px, r.y, 256 * px, r.h};
            }
            else if (overlay)
            {
                float h = m.h * (Cfg.Overlay == Overlay_Large ? 0.6f : Cfg.OverlaySize > 0 ? Cfg.OverlaySize : 0.32f), w = h * 4 / 3, pad = m.h * 0.02f;
                // text is usually at the bottom, so stay clear of it
                float x = Cfg.PlaceX >= 0 ? Cfg.PlaceX : 1;
                float y = Cfg.PlaceY >= 0 ? Cfg.PlaceY : CurProfile ? CurProfile->OverlayY : 0;
                Rect o = {m.x + pad + (m.w - w - pad * 2) * x, m.y + pad + (m.h - h - pad * 2) * y, w, h};
                if (WorldScreen == 0) TouchArea = o;
                Blit(1 - WorldScreen, o, false, Cfg.OverlayAlpha);
            }
        }
        glDisable(GL_BLEND);
    }
}

void DrawCursor(GLuint target, float x, float y, bool pressed)
{
    if (TouchArea.w <= 0) return;
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glViewport(0, 0, WinW, WinH);
    glUseProgram(CursorProg);
    glBindVertexArray(BlitVAO);
    float cx = TouchArea.x + x / 256 * TouchArea.w, cy = TouchArea.y + y / 192 * TouchArea.h;
    float len = std::max(WinH / 48.f, 3.f), thin = std::max(WinH / 240.f, 1.f);
    auto bar = [&](float w, float h, float c)
    {
        glUniform4f(LocCursorColor, c, pressed ? c * 0.5f : c, pressed ? c * 0.2f : c, 1);
        glUniform4f(LocCursorRect, (cx - w) / WinW * 2 - 1, 1 - (cy - h) / WinH * 2, w * 4 / WinW, h * 4 / WinH);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    };
    bar(len + thin, thin * 2, 0); bar(thin * 2, len + thin, 0);
    bar(len, thin, 1); bar(thin, len, 1);
}

}
