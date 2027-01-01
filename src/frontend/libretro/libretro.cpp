/*
    WideDS libretro core (GPLv3+): Nintendo DS games on one wide screen, for
    RetroArch and other programs that can use libretro cores.
*/
#include <algorithm>
#include <memory>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <time.h>
#include <vector>
#include "libretro.h"
#include "Args.h"
#include "NDS.h"
#include "NDSCart.h"
#include "GPU.h"
#include "GPU_OpenGL.h"
#include "GPU_Soft.h"
#include "SPU.h"
#include "Savestate.h"
#include "Platform.h"
#include "OpenGLES.h"
#include "version.h"
#include "../wide/Frontend.h"
#include "../wide/WideView.h"

using namespace melonDS;
using namespace Wide;

#ifndef WIDEDS_VERSION
#define WIDEDS_VERSION "dev"
#endif

static retro_environment_t Env;
static retro_video_refresh_t Video;
static retro_audio_sample_batch_t AudioBatch;
static retro_input_poll_t InputPoll;
static retro_input_state_t InputState;
static retro_log_printf_t LogPrintf;

static std::unique_ptr<NDS> Console;
static retro_hw_render_callback HW;
static bool GLReady = false, GLFailed = false, Bitmasks = false;
static std::string GameName;
static size_t StateSize = 0;
static int SecondScreen = Overlay_Corner;   // the option. a button can change it for a while
static u32 PrevPad = 0;
static float CursorX = 128, CursorY = 96;
static int CursorTime = 0;
static bool PointerDown = false;

static const double FrameRate = 33513982.0 / 560190.0;
static const int SampleRate = 48000;

static void Log(retro_log_level level, const char* fmt, ...)
{
    char text[1100];
    va_list args; va_start(args, fmt); vsnprintf(text, sizeof(text), fmt, args); va_end(args);
    if (LogPrintf) LogPrintf(level, "%s", text); else fputs(text, stderr);
}

static void Message(const char* text)
{
    Log(RETRO_LOG_ERROR, "[WideDS] %s\n", text);
    retro_message m = {text, 600};
    Env(RETRO_ENVIRONMENT_SET_MESSAGE, &m);
}

// ---- options

struct Option { const char* Key; const char* Name; const char* Info; const char* Default; std::vector<std::pair<const char*, const char*>> Values; const char* Category = nullptr; };

static const std::vector<Option> Options =
{
    {"wideds_aspect", "Picture shape", "16:9 shows more of the game's world at the sides. Nothing is stretched.", "16:9",
        {{"16:9", nullptr}, {"4:3", nullptr}}},
    {"wideds_resolution", "Internal resolution", "Higher is sharper, and needs a faster GPU.", "4",
        {{"1", "1x (342x192)"}, {"2", "2x (684x384)"}, {"3", "3x (1026x576)"}, {"4", "4x (1368x768)"}, {"5", "5x (1710x960)"},
         {"6", "6x (2052x1152)"}, {"8", "8x (2736x1536)"}}},
    {"wideds_second_screen", "Second screen", "How the DS's other screen is shown while playing. In menus both screens are next to each other.", "corner",
        {{"corner", "Small, in the corner"}, {"large", "Large, in the corner"}, {"off", "Hidden"}, {"touch", "Only the touch screen"}}},
    {"wideds_second_screen_opacity", "Second screen opacity", nullptr, "85",
        {{"100", "100%"}, {"85", "85%"}, {"70", "70%"}, {"50", "50%"}}},
    // these depend on the game: a program that can should keep them for each one
    {"wideds_place", "Second screen: place", "Where the small second screen goes: the map, in Mario Kart DS.", "auto",
        {{"auto", "Automatic"}, {"top_right", "Top right"}, {"right", "Right"}, {"bottom_right", "Bottom right"}, {"bottom", "Bottom"},
         {"bottom_left", "Bottom left"}, {"left", "Left"}, {"top_left", "Top left"}, {"top", "Top"}}, "game"},
    {"wideds_size", "Second screen: size when small", "The large one stays as it is.", "auto",
        {{"auto", "Automatic"}, {"20", "20%"}, {"25", "25%"}, {"32", "32%"}, {"40", "40%"}, {"50", "50%"}}, "game"},
    {"wideds_elements_left", "Elements at the left", "Such as the item box. In 3D games; wide ones can come apart at the edge.", "auto",
        {{"auto", "Automatic"}, {"edge", "At the edge"}, {"inside", "Where the game puts them"}}, "game"},
    {"wideds_elements_right", "Elements at the right", "Such as the lap counter. In 3D games; wide ones can come apart at the edge.", "auto",
        {{"auto", "Automatic"}, {"edge", "At the edge"}, {"inside", "Where the game puts them"}}, "game"},
#ifdef JIT_ENABLED
    {"wideds_jit", "Fast CPU emulation (JIT)", "Turn off if a game has problems. Needs a restart of the game.", "enabled",
        {{"enabled", nullptr}, {"disabled", nullptr}}},
#endif
};

static void DefineOptions()
{
    unsigned version = 0;
    Env(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version);
    if (version >= 2)
    {
        static std::vector<retro_core_option_v2_definition> defs;
        static retro_core_option_v2_category cats[] = {{"game", "Where things go", "Best set for each game."}, {nullptr, nullptr, nullptr}};
        defs.clear();
        for (auto& o : Options)
        {
            retro_core_option_v2_definition d {};
            d.key = o.Key; d.desc = o.Name; d.info = o.Info; d.default_value = o.Default;
            d.category_key = o.Category;
            for (size_t i = 0; i < o.Values.size(); i++) d.values[i] = {o.Values[i].first, o.Values[i].second};
            defs.push_back(d);
        }
        defs.push_back({});
        retro_core_options_v2 opts = {cats, defs.data()};
        Env(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &opts);
        return;
    }
    // older programs: "Name; default|other|other"
    static std::vector<std::string> text;
    static std::vector<retro_variable> vars;
    text.clear(); vars.clear();
    for (auto& o : Options)
    {
        std::string s = std::string(o.Name) + "; " + o.Default;
        for (auto& v : o.Values) if (strcmp(v.first, o.Default)) s += std::string("|") + v.first;
        text.push_back(s);
    }
    for (size_t i = 0; i < Options.size(); i++) vars.push_back({Options[i].Key, text[i].c_str()});
    vars.push_back({nullptr, nullptr});
    Env(RETRO_ENVIRONMENT_SET_VARIABLES, vars.data());
}

static std::string GetOption(const char* key)
{
    retro_variable v = {key, nullptr};
    if (Env(RETRO_ENVIRONMENT_GET_VARIABLE, &v) && v.value) return v.value;
    for (auto& o : Options) if (!strcmp(o.Key, key)) return o.Default;
    return "";
}

static void FillAVInfo(retro_system_av_info* info)
{
    memset(info, 0, sizeof(*info));
    info->geometry.base_width = info->geometry.max_width = WinW;
    info->geometry.base_height = info->geometry.max_height = WinH;
    info->geometry.aspect_ratio = (float)WinW / WinH;
    info->timing.fps = FrameRate;
    info->timing.sample_rate = SampleRate;
}

static void ReadOptions(bool running)
{
    int scale = std::clamp(atoi(GetOption("wideds_resolution").c_str()), 1, 8);
    bool crop = GetOption("wideds_aspect") == "4:3";
    std::string second = GetOption("wideds_second_screen");
    int screen = second == "large" ? Overlay_Large : second == "off" ? Overlay_Off : second == "touch" ? Overlay_Swapped : Overlay_Corner;
    if (screen != SecondScreen || !running) SecondScreen = Cfg.Overlay = screen;
    Cfg.OverlayAlpha = std::clamp(atoi(GetOption("wideds_second_screen_opacity").c_str()), 10, 100) / 100.f;

    auto side = [](const char* key)
    {
        std::string v = GetOption(key);
        return v == "edge" ? (int)Side_Edge : v == "inside" ? (int)Side_Inside : (int)Side_Auto;
    };
    int left = side("wideds_elements_left"), right = side("wideds_elements_right");
    bool hud = left != Cfg.Side[0] || right != Cfg.Side[1];
    Cfg.Side[0] = left; Cfg.Side[1] = right;
    Cfg.OverlaySize = atoi(GetOption("wideds_size").c_str()) / 100.f;
    std::string place = GetOption("wideds_place");
    auto has = [&](const char* word) { return place.find(word) != std::string::npos; };
    bool set = place != "auto";
    Cfg.PlaceX = !set ? -1 : has("left") ? 0 : has("right") ? 1 : 0.5f;
    Cfg.PlaceY = !set ? -1 : has("top") ? 0 : has("bottom") ? 1 : 0.5f;

    // a small picture still needs enough room for both screens next to each other
    int out = std::max(scale, 3);
    int w = (crop ? 256 : 256 + Cfg.Margin * 2) * out, h = 192 * out;
    bool size = w != WinW || h != WinH, video = scale != Cfg.Scale || crop != Cfg.Crop;
    WinW = w; WinH = h; Cfg.Scale = scale; Cfg.Crop = crop;
    if (!running) return;
    if (video && GLReady) ApplyVideo();
    else if (hud) ApplyHUD();
    if (size)
    {
        retro_system_av_info info;
        FillAVInfo(&info);
        Env(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
    }
}

// ---- OpenGL

// the program that runs the core shares its context with us, and expects to find it tidy
static void TidyGL(GLuint fb)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glBindVertexArray(0);
    glUseProgram(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    for (int i = 7; i >= 0; i--)
    {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    }
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND);
    glDepthFunc(GL_LESS); glDepthMask(GL_TRUE); glStencilMask(0xFF);
    glBlendEquation(GL_FUNC_ADD); glBlendFunc(GL_ONE, GL_ZERO); glBlendColor(0, 0, 0, 0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glLineWidth(1);
    glClearColor(0, 0, 0, 0);
}

// and we can't count on finding it the way we left it either
static void BeginGL()
{
    glDisable(GL_CULL_FACE); glDisable(GL_DITHER); glDisable(GL_POLYGON_OFFSET_FILL);
    if (!OpenGL::IsES) glDisable(GL_FRAMEBUFFER_SRGB);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4); glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0); glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0); glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0); glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    if (glad_glBindSampler) for (int i = 0; i < 8; i++) glBindSampler(i, 0);
    glFrontFace(GL_CCW);
    glDepthRange(0, 1);
}

static void SoftwareRenderer()
{
    if (Console) Console->SetRenderer(std::make_unique<SoftRenderer>(*Console));
}

static void ContextReset()
{
    // after losing a context, its objects are gone too: let the old renderer go first
    if (GLReady) { SoftwareRenderer(); DropGL(); }
    GLReady = GLFailed = false;
    auto err = OpenGL::LoadFunctions([](const char* name) { return (void*)HW.get_proc_address(name); });
    if (err.empty())
    {
        Log(RETRO_LOG_INFO, "[WideDS] %s, %s\n", (const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER));
        while (glGetError() != GL_NO_ERROR) {}
        BeginGL();
        Console->SetRenderer(std::make_unique<GLRenderer>(*Console, false));
        // the console falls back to software rendering, which can't do the wide picture, if that fails
        if (!dynamic_cast<GLRenderer*>(&Console->GetRenderer()) || !Wide::InitGL()) err = "the graphics driver rejected the renderer (see the log)";
    }
    if (!err.empty())
    {
        GLFailed = true;
        Message(("WideDS can't draw here: " + err).c_str());
        return;
    }
    GLReady = true;
    ApplyVideo();
    TidyGL((GLuint)HW.get_current_framebuffer());
}

static void ContextDestroy()
{
    if (!GLReady) return;
    SoftwareRenderer();
    FreeGL();
    GLReady = false;
}

static bool RequestContext()
{
    unsigned preferred = RETRO_HW_CONTEXT_NONE;
    bool known = Env(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
    bool es = known && (preferred == RETRO_HW_CONTEXT_OPENGLES2 || preferred == RETRO_HW_CONTEXT_OPENGLES3 || preferred == RETRO_HW_CONTEXT_OPENGLES_VERSION);
#ifdef __ANDROID__
    es = true;
#endif
    struct Ctx { retro_hw_context_type Type; unsigned Major, Minor; };
    std::vector<Ctx> es3 = {{RETRO_HW_CONTEXT_OPENGLES_VERSION, 3, 2}, {RETRO_HW_CONTEXT_OPENGLES3, 3, 0}};
    std::vector<Ctx> desktop = {{RETRO_HW_CONTEXT_OPENGL_CORE, 3, 3}};
    std::vector<Ctx> tries = es ? es3 : desktop;
#ifndef __ANDROID__
    auto& others = es ? desktop : es3;
    tries.insert(tries.end(), others.begin(), others.end());
#endif
    for (auto& c : tries)
    {
        HW = {};
        HW.context_type = c.Type; HW.version_major = c.Major; HW.version_minor = c.Minor;
        HW.context_reset = ContextReset; HW.context_destroy = ContextDestroy;
        HW.bottom_left_origin = true; HW.cache_context = true;
        if (Env(RETRO_ENVIRONMENT_SET_HW_RENDER, &HW)) return true;
    }
    return false;
}

// ---- the libretro interface

RETRO_API void retro_set_environment(retro_environment_t cb)
{
    Env = cb;
    retro_log_callback log;
    if (Env(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log)) LogPrintf = log.log;
    DefineOptions();
}
RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) { Video = cb; }
RETRO_API void retro_set_audio_sample(retro_audio_sample_t) {}
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { AudioBatch = cb; }
RETRO_API void retro_set_input_poll(retro_input_poll_t cb) { InputPoll = cb; }
RETRO_API void retro_set_input_state(retro_input_state_t cb) { InputState = cb; }
RETRO_API void retro_set_controller_port_device(unsigned, unsigned) {}
RETRO_API unsigned retro_api_version(void) { return RETRO_API_VERSION; }
RETRO_API unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
RETRO_API bool retro_load_game_special(unsigned, const retro_game_info*, size_t) { return false; }

RETRO_API void retro_get_system_info(retro_system_info* info)
{
    memset(info, 0, sizeof(*info));
    info->library_name = "WideDS";
    info->library_version = WIDEDS_VERSION;
    info->valid_extensions = "nds|srl";
}

RETRO_API void retro_get_system_av_info(retro_system_av_info* info) { FillAVInfo(info); }

RETRO_API void retro_init(void)
{
    const char* dir = nullptr;
    if (Env(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir) Frontend::DataDir = dir;
    Bitmasks = Env(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, nullptr);
    Frontend::LogSink = [](int level, const char* text)
    {
        static const retro_log_level map[] = {RETRO_LOG_DEBUG, RETRO_LOG_INFO, RETRO_LOG_WARN, RETRO_LOG_ERROR};
        Log(map[std::clamp(level, 0, 3)], "%s", text);
    };
}

RETRO_API void retro_deinit(void) {}

static void SetClock()
{
    time_t now = time(nullptr);
    if (tm* t = localtime(&now))
        Console->RTC.SetDateTime(t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, std::min(t->tm_sec, 59));
}

static void Boot()
{
    Console->Reset();
    Console->SetupDirectBoot(GameName);
    SetClock();
    Console->Start();
    Frontend::Stopped = false;
    ResetScene();
}

RETRO_API bool retro_load_game(const retro_game_info* game)
{
    if (!game || !game->data) return false;
    auto cart = NDSCart::ParseROM((const u8*)game->data, (u32)game->size);
    if (!cart) { Message("This file isn't a Nintendo DS game that can be loaded."); return false; }

    static const retro_input_descriptor input[] =
    {
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-pad left"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-pad up"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-pad down"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-pad right"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Change the second screen"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Touch at the pointer"},
        {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Blow into the microphone"},
        {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Move the pointer"},
        {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Move the pointer"},
        {}
    };
    Env(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*)input);

    if (!RequestContext()) { Message("WideDS needs OpenGL 3.3 or OpenGL ES 3.2. Choose the gl or glcore video driver."); return false; }

    GameName = "game.nds";
    if (game->path)
    {
        GameName = game->path;
        size_t p = GameName.find_last_of("/\\#");
        if (p != std::string::npos) GameName = GameName.substr(p + 1);
    }

    NDSArgs args {};
    args.OutputSampleRate = SampleRate;
#ifdef JIT_ENABLED
    if (GetOption("wideds_jit") == "disabled") args.JIT = std::nullopt;
#endif
    Console = std::make_unique<NDS>(std::move(args), nullptr);
    DS = Console.get();
    LoadProfile(cart->GetHeader().GameCode);
    ReadOptions(false);
    Console->SetNDSCart(std::move(cart));
    Boot();
    StateSize = 0; PrevPad = 0; CursorTime = 0; PointerDown = false;

    static retro_memory_descriptor ram;
    ram = {};
    ram.flags = RETRO_MEMDESC_SYSTEM_RAM; ram.ptr = Console->MainRAM; ram.start = 0x02000000; ram.len = 0x400000;
    retro_memory_map map = {&ram, 1};
    Env(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
    return true;
}

RETRO_API void retro_unload_game(void)
{
    ContextDestroy();
    DS = nullptr;
    Console.reset();
}

RETRO_API void retro_reset(void) { if (Console) Boot(); }

static void HandleInput()
{
    InputPoll();
    u32 pad = 0;
    if (Bitmasks) pad = (u16)InputState(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
    else for (int i = 0; i < 16; i++) if (InputState(0, RETRO_DEVICE_JOYPAD, 0, i)) pad |= 1u << i;
    auto held = [&](int id) { return (pad >> id) & 1; };
    auto axis = [](int stick, int id) { return InputState(0, RETRO_DEVICE_ANALOG, stick, id) / 32767.f; };

    // the DS's keys, from bit 0
    static const int keys[12] = {RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START,
        RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
        RETRO_DEVICE_ID_JOYPAD_R, RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y};
    u32 mask = 0;
    for (int i = 0; i < 12; i++) if (held(keys[i])) mask |= 1u << i;
    if (!(mask & 0xF0))
    {
        // the left stick works as the D-pad
        float x = axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X), y = axis(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
        if (x > 0.4f) mask |= 1u << 4; else if (x < -0.4f) mask |= 1u << 5;
        if (y < -0.4f) mask |= 1u << 6; else if (y > 0.4f) mask |= 1u << 7;
    }
    Console->SetKeyMask(~mask & 0xFFF);

    if (held(RETRO_DEVICE_ID_JOYPAD_L2) && !((PrevPad >> RETRO_DEVICE_ID_JOYPAD_L2) & 1))
        Cfg.Overlay = Cfg.Overlay == Overlay_Corner ? Overlay_Large : Cfg.Overlay == Overlay_Large ? Overlay_Swapped : Overlay_Corner;
    Frontend::MicBlow = held(RETRO_DEVICE_ID_JOYPAD_L3);
    PrevPad = pad;

    // touching the picture (or the mouse)
    bool touch = false;
    bool down = InputState(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED);
    if (down && TouchArea.w > 0)
    {
        float px = (InputState(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X) + 32767) / 65534.f * WinW;
        float py = (InputState(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y) + 32767) / 65534.f * WinH;
        float x = (px - TouchArea.x) / TouchArea.w * 256, y = (py - TouchArea.y) / TouchArea.h * 192;
        bool inside = x >= 0 && y >= 0 && x < 256 && y < 192;
        if (inside || PointerDown) // keep dragging when it leaves the screen
        {
            touch = PointerDown = true;
            CursorX = std::clamp(x, 0.f, 255.f); CursorY = std::clamp(y, 0.f, 191.f);
            CursorTime = 0;
        }
    }
    if (!down) PointerDown = false;

    // or moving a pointer with the right stick
    float x = axis(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X), y = axis(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
    bool press = held(RETRO_DEVICE_ID_JOYPAD_R2);
    if (x * x + y * y > 0.03f || press)
    {
        auto speed = [](float v) { return v * (1 + 2 * std::abs(v)); };
        if (x * x + y * y > 0.03f)
        {
            CursorX = std::clamp(CursorX + speed(x), 0.f, 255.f);
            CursorY = std::clamp(CursorY + speed(y), 0.f, 191.f);
        }
        CursorTime = 120;
        touch |= press;
    }
    else if (CursorTime) CursorTime--;

    if (touch) Console->TouchScreen((u16)CursorX, (u16)CursorY); else Console->ReleaseScreen();
}

RETRO_API void retro_run(void)
{
    bool updated = false;
    if (Env(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated) ReadOptions(true);
    HandleInput();
    if (!GLReady)
    {
        // without its renderer the console waits, so nothing is missed
        static const s16 silence[(int)(SampleRate / 59) * 2] = {};
        Video(nullptr, WinW, WinH, 0);
        AudioBatch(silence, SampleRate / 60);
        return;
    }

    BeginGL();
    if (!Frontend::Stopped)
    {
        ApplyGamePatches();
        Console->RunFrame();
        UpdateScene();
    }
    GLuint fb = (GLuint)HW.get_current_framebuffer();
    Present(fb);
    if (CursorTime) DrawCursor(fb, CursorX, CursorY, (PrevPad >> RETRO_DEVICE_ID_JOYPAD_R2) & 1);
    TidyGL(fb);
    Video(RETRO_HW_FRAME_BUFFER_VALID, WinW, WinH, 0);

    static s16 audio[2048 * 2];
    int n;
    while ((n = Console->SPU.ReadOutput(audio, 2048)) > 0)
    {
        for (int done = 0; done < n;)
        {
            size_t took = AudioBatch(audio + done * 2, n - done);
            if (!took) break;
            done += (int)took;
        }
    }
}

// ---- savestates, saves and cheats

static bool SaveTo(Savestate& st)
{
    if (st.Error) return false;
    if (GLReady) BeginGL(); // pictures that the game captured are read back
    bool ok = Console->DoSavestate(&st);
    if (GLReady) TidyGL((GLuint)HW.get_current_framebuffer());
    st.Finish();
    return ok && !st.Error;
}

RETRO_API size_t retro_serialize_size(void)
{
    if (!Console) return 0;
    if (!StateSize)
    {
        // the size of a state varies a little. programs expect it to stay the same
        Savestate st;
        if (SaveTo(st)) StateSize = (st.Length() + 0x1FFFF) & ~(size_t)0xFFFF;
    }
    return StateSize;
}

RETRO_API bool retro_serialize(void* data, size_t size)
{
    if (!Console) return false;
    Savestate st;
    if (!SaveTo(st)) return false;
    if (st.Length() > size) { StateSize = 0; return false; }
    memcpy(data, st.Buffer(), st.Length());
    memset((u8*)data + st.Length(), 0, size - st.Length());
    return true;
}

RETRO_API bool retro_unserialize(const void* data, size_t size)
{
    if (!Console || size < 16) return false;
    u32 len; memcpy(&len, (const u8*)data + 8, 4);
    if (len > size) return false;
    std::vector<u8> copy((const u8*)data, (const u8*)data + len);
    Savestate st(copy.data(), len, false);
    if (st.Error) return false;
    if (GLReady) BeginGL();
    bool ok = Console->DoSavestate(&st) && !st.Error;
    if (GLReady) TidyGL((GLuint)HW.get_current_framebuffer());
    SetClock();
    return ok;
}

RETRO_API void* retro_get_memory_data(unsigned id)
{
    if (!Console) return nullptr;
    if (id == RETRO_MEMORY_SAVE_RAM) return Console->GetNDSSave();
    if (id == RETRO_MEMORY_SYSTEM_RAM) return Console->MainRAM;
    return nullptr;
}

RETRO_API size_t retro_get_memory_size(unsigned id)
{
    if (!Console) return 0;
    if (id == RETRO_MEMORY_SAVE_RAM) return Console->GetNDSSaveLength();
    if (id == RETRO_MEMORY_SYSTEM_RAM) return 0x400000;
    return 0;
}

RETRO_API void retro_cheat_reset(void) { if (Console) Console->AREngine.Cheats.clear(); }

// Action Replay codes: pairs of 8 hexadecimal digits, with anything in between
RETRO_API void retro_cheat_set(unsigned, bool enabled, const char* code)
{
    if (!Console || !enabled || !code) return;
    std::vector<u32> words;
    std::string digits;
    for (const char* c = code; ; c++)
    {
        if (*c && isxdigit((unsigned char)*c)) digits += *c;
        if (digits.size() == 8) { words.push_back((u32)strtoul(digits.c_str(), nullptr, 16)); digits.clear(); }
        if (!*c) break;
    }
    if (words.empty() || words.size() % 2 || !digits.empty()) { Log(RETRO_LOG_WARN, "[WideDS] cheat code not understood\n"); return; }
    ARCode cheat {};
    cheat.Name = "cheat"; cheat.Enabled = true; cheat.Code = words;
    Console->AREngine.Cheats.push_back(cheat);
}
