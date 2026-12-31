/*
    Runs a libretro core without a frontend or a window, for tests:
    coretest <core> <game> [--gl desktop|es|angle] [--angle <folder with libEGL and libGLESv2>]
             [--frames n] [--shots 100,200] [--out folder] [--input "300-310 A;400 T128,96"]
             [--set key=value] [--load state] [--save state] [--sram file] [--statetest] [--time from] [--every n]
    Touches are given in pixels of the picture, as T<x>,<y> with 0-1000 for each direction.
*/
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif
#include <chrono>
#include <map>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "glad.h"
#include "libretro.h"

typedef std::vector<uint8_t> Bytes;

static std::string GLKind = "desktop", AngleDir, OutDir = ".";
static std::map<std::string, std::string> Vars;
static bool VarsChanged = false, HWAsked = false, Frame = false, Quiet = false;
static int Errors = 0;
static unsigned Width, Height, FBW, FBH;
static retro_hw_render_callback HW;
static retro_system_av_info AV;
static GLuint FB, Color;
static double AudioFrames = 0, AudioPower = 0;
struct Event { int From, To; unsigned Pad; int X, Y; float RX, RY; };
static std::vector<Event> Script;
static int FrameNo = 0;

static void APIENTRY DebugMessage(GLenum, GLenum type, GLuint, GLenum, GLsizei, const GLchar* text, const void*)
{
    static std::map<std::string, int> seen;
    if (type == 0x824C /*ERROR*/ && seen[text]++ == 0) printf("  OpenGL, frame %d: %s\n", FrameNo, text);
}

static Bytes ReadFile(const std::string& path)
{
    Bytes d;
    if (FILE* f = fopen(path.c_str(), "rb")) { uint8_t buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof(buf), f)) > 0) d.insert(d.end(), buf, buf + n); fclose(f); }
    return d;
}
static void WriteFile(const std::string& path, const void* data, size_t len) { if (FILE* f = fopen(path.c_str(), "wb")) { fwrite(data, 1, len, f); fclose(f); } }

static void WritePNG(const std::string& path, const uint8_t* rgba, int w, int h) // rows from the bottom
{
    Bytes out = {0x89,'P','N','G',13,10,26,10}, raw;
    static uint32_t table[256];
    if (!table[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1; table[i] = c; }
    auto be = [](Bytes& v, uint32_t x) { for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s)); };
    auto chunk = [&](const char* type, const Bytes& data)
    {
        be(out, (uint32_t)data.size()); size_t at = out.size();
        out.insert(out.end(), type, type + 4); out.insert(out.end(), data.begin(), data.end());
        uint32_t c = ~0u; for (size_t i = at; i < out.size(); i++) c = table[(c ^ out[i]) & 255] ^ (c >> 8);
        be(out, ~c);
    };
    Bytes hd; be(hd, w); be(hd, h); for (uint8_t v : {8, 2, 0, 0, 0}) hd.push_back(v);
    chunk("IHDR", hd);
    for (int y = h - 1; y >= 0; y--) { raw.push_back(0); for (int x = 0; x < w; x++) raw.insert(raw.end(), rgba + (y * w + x) * 4, rgba + (y * w + x) * 4 + 3); }
    Bytes z = {0x78, 1};
    uint32_t a = 1, b = 0; for (uint8_t v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    for (size_t p = 0; p < raw.size(); p += 65535)
    {
        uint32_t n = (uint32_t)(raw.size() - p < 65535 ? raw.size() - p : 65535);
        z.push_back(p + n >= raw.size()); z.push_back(uint8_t(n)); z.push_back(uint8_t(n >> 8)); z.push_back(uint8_t(~n)); z.push_back(uint8_t(~n >> 8));
        z.insert(z.end(), raw.begin() + p, raw.begin() + p + n);
    }
    be(z, (b << 16) | a);
    chunk("IDAT", z); chunk("IEND", {});
    WriteFile(path, out.data(), out.size());
}

// ---- an OpenGL context without a window

static void* (*GetProc)(const char*);
static std::string MakeContext();

#ifdef _WIN32
typedef void* (__stdcall* EglGetProc)(const char*);
static EglGetProc AngleGetProc; static HMODULE AngleGL;

static std::string MakeAngle()
{
    SetDllDirectoryA(AngleDir.c_str());
    HMODULE egl = LoadLibraryA((AngleDir + "\\libEGL.dll").c_str());
    AngleGL = LoadLibraryA((AngleDir + "\\libGLESv2.dll").c_str());
    if (!egl || !AngleGL) return "ANGLE not found";
    typedef void* P; typedef int I;
    AngleGetProc = (EglGetProc)GetProcAddress(egl, "eglGetProcAddress");
    #define EGLF(ret, name, ...) auto name = (ret(__stdcall*)(__VA_ARGS__))GetProcAddress(egl, #name)
    EGLF(P, eglGetDisplay, P); EGLF(I, eglInitialize, P, I*, I*); EGLF(I, eglChooseConfig, P, const I*, P*, I, I*);
    EGLF(P, eglCreateContext, P, P, P, const I*); EGLF(P, eglCreatePbufferSurface, P, P, const I*); EGLF(I, eglMakeCurrent, P, P, P, P); EGLF(I, eglGetError);
    P dpy = eglGetDisplay(nullptr); I maj, min;
    if (!eglInitialize(dpy, &maj, &min)) return "eglInitialize failed";
    const I cfg[] = {0x3040 /*RENDERABLE_TYPE*/, 0x40, 0x3033 /*SURFACE_TYPE*/, 1, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3038};
    P config; I n = 0;
    if (!eglChooseConfig(dpy, cfg, &config, 1, &n) || !n) return "no EGL config";
    P ctx = nullptr;
    for (I minor = 2; minor >= 0 && !ctx; minor--) { const I at[] = {0x3098, 3, 0x30FB, minor, 0x3038}; ctx = eglCreateContext(dpy, config, nullptr, at); }
    const I sz[] = {0x3057, 16, 0x3056, 16, 0x3038};
    P surf = eglCreatePbufferSurface(dpy, config, sz);
    if (!ctx || !eglMakeCurrent(dpy, surf, surf, ctx)) return "no ANGLE context";
    GetProc = [](const char* n) { void* p = (void*)GetProcAddress(AngleGL, n); return p ? p : AngleGetProc(n); };
    return "";
}

static std::string MakeContext()
{
    if (GLKind == "angle") return MakeAngle();
    WNDCLASSA wc = {CS_OWNDC, DefWindowProcA}; wc.hInstance = GetModuleHandle(nullptr); wc.lpszClassName = "coretest";
    RegisterClassA(&wc);
    HWND win = CreateWindowA("coretest", "", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr); // never shown
    HDC dc = GetDC(win);
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC tmp = wglCreateContext(dc); wglMakeCurrent(dc, tmp);
    auto create = (HGLRC(WINAPI*)(HDC, HGLRC, const int*))wglGetProcAddress("wglCreateContextAttribsARB");
    if (!create) return "no wglCreateContextAttribsARB";
    bool es = GLKind == "es";
    const int at[] = {0x2091, 3, 0x2092, es ? 2 : 3, 0x9126, es ? 4 : 1, 0};
    HGLRC ctx = create(dc, nullptr, at);
    if (!ctx || !wglMakeCurrent(dc, ctx)) return "no context of this kind";
    static HMODULE gl = LoadLibraryA("opengl32.dll");
    GetProc = [](const char* n) { auto p = (void*)wglGetProcAddress(n); return p ? p : (void*)GetProcAddress(gl, n); };
    return "";
}
#define OPENLIB(p) (void*)LoadLibraryA(p)
#define SYMBOL(l, n) (void*)GetProcAddress((HMODULE)l, n)
#else
static std::string MakeContext()
{
    bool es = GLKind != "desktop";
    EGLDisplay dpy = EGL_NO_DISPLAY;
    if (auto plat = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT"))
        dpy = plat(0x31DD /*SURFACELESS_MESA*/, EGL_DEFAULT_DISPLAY, nullptr);
    if (dpy == EGL_NO_DISPLAY) dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, nullptr, nullptr)) return "eglInitialize failed";
    eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API);
    const EGLint cfg[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, es ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT, EGL_NONE};
    EGLConfig config; EGLint n = 0;
    if (!eglChooseConfig(dpy, cfg, &config, 1, &n) || !n) return "no EGL config";
    const EGLint ates[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLint atgl[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, es ? ates : atgl);
    if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) return "no context of this kind";
    GetProc = [](const char* n) { return (void*)eglGetProcAddress(n); };
    return "";
}
#define OPENLIB(p) dlopen(p, RTLD_NOW | RTLD_LOCAL)
#define SYMBOL(l, n) dlsym(l, n)
#endif

static void MakeFB()
{
    if (!FB) { glGenFramebuffers(1, &FB); glGenTextures(1, &Color); }
    FBW = AV.geometry.max_width; FBH = AV.geometry.max_height;
    glBindTexture(GL_TEXTURE_2D, Color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, FBW, FBH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, FB);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Color, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// ---- the frontend's side

static void CoreLog(enum retro_log_level level, const char* fmt, ...)
{
    if (level < RETRO_LOG_INFO) return;
    va_list a; va_start(a, fmt); printf("  core: "); vprintf(fmt, a); va_end(a);
}

static bool Environment(unsigned cmd, void* data)
{
    switch (cmd)
    {
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: ((retro_log_callback*)data)->log = CoreLog; return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: *(unsigned*)data = 2; return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
        for (auto* d = ((retro_core_options_v2*)data)->definitions; d->key; d++)
        {
            bool found = false;
            for (auto& v : d->values) if (v.value && !strcmp(v.value, d->default_value)) found = true;
            if (!found) { printf("option %s: the default isn't one of its values\n", d->key); Errors++; }
            Vars.insert({d->key, d->default_value});
        }
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE:
    {
        auto* v = (retro_variable*)data; auto it = Vars.find(v->key);
        v->value = it == Vars.end() ? nullptr : it->second.c_str();
        return v->value != nullptr;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool*)data = VarsChanged; VarsChanged = false; return true;
    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER: *(unsigned*)data = GLKind == "desktop" ? RETRO_HW_CONTEXT_OPENGL_CORE : RETRO_HW_CONTEXT_OPENGLES3; return true;
    case RETRO_ENVIRONMENT_SET_HW_RENDER:
    {
        auto* cb = (retro_hw_render_callback*)data;
        bool es = cb->context_type == RETRO_HW_CONTEXT_OPENGLES3 || cb->context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION;
        if (es != (GLKind != "desktop")) return false;
        cb->get_current_framebuffer = []() -> uintptr_t { return FB; };
        cb->get_proc_address = [](const char* n) { return (retro_proc_address_t)GetProc(n); };
        HW = *cb; HWAsked = true;
        return true;
    }
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: AV = *(retro_system_av_info*)data; MakeFB(); return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS: return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char**)data = OutDir.c_str(); return true;
    case RETRO_ENVIRONMENT_SET_MESSAGE: printf("  message: %s\n", ((retro_message*)data)->msg); return true;
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS: case RETRO_ENVIRONMENT_SET_MEMORY_MAPS: return true;
    }
    return false;
}

static void VideoRefresh(const void* data, unsigned w, unsigned h, size_t) { Frame = data == RETRO_HW_FRAME_BUFFER_VALID; Width = w; Height = h; }
static size_t Audio(const int16_t* d, size_t n) { AudioFrames += n; for (size_t i = 0; i < n * 2; i++) AudioPower += fabs(d[i] / 32768.0); return n; }

static int16_t Input(unsigned port, unsigned device, unsigned index, unsigned id)
{
    if (port) return 0;
    for (auto& e : Script)
    {
        if (FrameNo < e.From || FrameNo >= e.To) continue;
        if (device == RETRO_DEVICE_JOYPAD) { if (id == RETRO_DEVICE_ID_JOYPAD_MASK) { if (e.Pad) return (int16_t)e.Pad; } else if ((e.Pad >> id) & 1) return 1; }
        if (device == RETRO_DEVICE_POINTER && e.X >= 0)
        {
            if (id == RETRO_DEVICE_ID_POINTER_X) return (int16_t)(e.X * 65534 / 1000 - 32767);
            if (id == RETRO_DEVICE_ID_POINTER_Y) return (int16_t)(e.Y * 65534 / 1000 - 32767);
            return 1;
        }
        if (device == RETRO_DEVICE_ANALOG && index == RETRO_DEVICE_INDEX_ANALOG_RIGHT) { float v = id ? e.RY : e.RX; if (v) return (int16_t)(v * 32767); }
    }
    return 0;
}

static void ParseScript(const char* text)
{
    static const char* names[] = {"B","Y","SELECT","START","UP","DOWN","LEFT","RIGHT","A","X","L","R","L2","R2","L3","R3"};
    for (std::string s = text; !s.empty();)
    {
        size_t p = s.find(';'); std::string line = s.substr(0, p); s = p == std::string::npos ? "" : s.substr(p + 1);
        Event e = {0, 0, 0, -1, -1, 0, 0}; char what[128];
        if (sscanf(line.c_str(), " %d-%d %127s", &e.From, &e.To, what) != 3) { if (sscanf(line.c_str(), " %d %127s", &e.From, what) != 2) continue; e.To = e.From + 6; }
        if (sscanf(what, "T%d,%d", &e.X, &e.Y) != 2 && sscanf(what, "STICK%f,%f", &e.RX, &e.RY) != 2)
            for (char* t = strtok(what, "+"); t; t = strtok(nullptr, "+")) for (int i = 0; i < 16; i++) if (!strcmp(t, names[i])) e.Pad |= 1u << i;
        Script.push_back(e);
    }
}

int main(int argc, char** argv)
{
    if (argc < 3) { printf("coretest <core> <game> [options]\n"); return 2; }
    setvbuf(stdout, nullptr, _IONBF, 0);
    int frames = 600, timefrom = 0, every = 0; std::vector<int> shots; std::string load, save, sram, option; bool statetest = false, reset = false;
    std::vector<std::pair<int, std::string>> later;
    for (int i = 3; i < argc; i++)
    {
        std::string a = argv[i]; auto next = [&] { return i + 1 < argc ? argv[++i] : (char*)""; };
        if (a == "--gl") GLKind = next(); else if (a == "--angle") { GLKind = "angle"; AngleDir = next(); }
        else if (a == "--frames") frames = atoi(next()); else if (a == "--out") OutDir = next();
        else if (a == "--shots") { for (char* t = strtok(next(), ","); t; t = strtok(nullptr, ",")) shots.push_back(atoi(t)); }
        else if (a == "--input") ParseScript(next()); else if (a == "--load") load = next(); else if (a == "--save") save = next();
        else if (a == "--sram") sram = next(); else if (a == "--statetest") statetest = true; else if (a == "--contexttest") reset = true;
        else if (a == "--time") timefrom = atoi(next()); else if (a == "--every") every = atoi(next());
        else if (a == "--set" || a == "--later") // --later 300:key=value
        {
            std::string v = next(); int at = 0; if (a == "--later") { at = atoi(v.c_str()); v = v.substr(v.find(':') + 1); }
            size_t p = v.find('='); if (p == std::string::npos) continue;
            if (at) later.push_back({at, v}); else Vars[v.substr(0, p)] = v.substr(p + 1);
        }
    }
    void* lib = OPENLIB(argv[1]);
#ifndef _WIN32
    if (!lib) printf("%s\n", dlerror());
#endif
    if (!lib) { printf("the core couldn't be loaded\n"); return 1; }
    #define CORE(name) auto name = (decltype(&::name))SYMBOL(lib, #name); if (!name) { printf("missing: %s\n", #name); return 1; }
    CORE(retro_set_environment) CORE(retro_set_video_refresh) CORE(retro_set_audio_sample) CORE(retro_set_audio_sample_batch)
    CORE(retro_set_input_poll) CORE(retro_set_input_state) CORE(retro_init) CORE(retro_deinit) CORE(retro_api_version)
    CORE(retro_get_system_info) CORE(retro_get_system_av_info) CORE(retro_set_controller_port_device) CORE(retro_reset) CORE(retro_run)
    CORE(retro_serialize_size) CORE(retro_serialize) CORE(retro_unserialize) CORE(retro_cheat_reset) CORE(retro_cheat_set)
    CORE(retro_load_game) CORE(retro_load_game_special) CORE(retro_unload_game) CORE(retro_get_region) CORE(retro_get_memory_data) CORE(retro_get_memory_size)

    std::string err = MakeContext();
    if (!err.empty()) { printf("OpenGL (%s): %s\n", GLKind.c_str(), err.c_str()); return 1; }
    gladLoadGLLoader((GLADloadproc)GetProc);
    printf("%s, %s\n", (const char*)glGetString(GL_VERSION), (const char*)glGetString(GL_RENDERER));
    for (const char* n : {"glDebugMessageCallback", "glDebugMessageCallbackKHR"})
        if (auto cb = (PFNGLDEBUGMESSAGECALLBACKPROC)GetProc(n)) { glEnable(0x92E0); glEnable(0x8242); cb(DebugMessage, nullptr); break; }

    retro_set_environment(Environment);
    retro_init();
    retro_set_video_refresh(VideoRefresh); retro_set_audio_sample([](int16_t, int16_t) {}); retro_set_audio_sample_batch(Audio);
    retro_set_input_poll([] {}); retro_set_input_state(Input);
    retro_system_info si; retro_get_system_info(&si); printf("%s %s\n", si.library_name, si.library_version);
    Bytes rom = ReadFile(argv[2]);
    retro_game_info game = {argv[2], rom.data(), rom.size(), nullptr};
    if (!retro_load_game(&game)) { printf("the game couldn't be loaded\n"); return 1; }
    retro_get_system_av_info(&AV);
    printf("%ux%u, %.4f fps, %.0f Hz, save memory %zu, state %zu\n", AV.geometry.base_width, AV.geometry.base_height, AV.timing.fps, AV.timing.sample_rate,
           retro_get_memory_size(RETRO_MEMORY_SAVE_RAM), retro_serialize_size());
    if (!sram.empty()) { Bytes d = ReadFile(sram); size_t n = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM); if (d.size() && n) memcpy(retro_get_memory_data(RETRO_MEMORY_SAVE_RAM), d.data(), d.size() < n ? d.size() : n); }
    if (!HWAsked) { printf("no hardware context was asked for\n"); return 1; }
    MakeFB(); HW.context_reset();
    if (!load.empty()) { Bytes d = ReadFile(load); bool ok = retro_unserialize(d.data(), d.size()); printf("state loaded: %d\n", ok); Errors += !ok; }

    auto grab = [&]
    {
        Bytes px(Width * Height * 4);
        glBindFramebuffer(GL_FRAMEBUFFER, FB);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, Width, Height, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        return px;
    };
    int missing = 0; double worst = 0, sum = 0; int timed = 0;
    for (FrameNo = 0; FrameNo <= frames; FrameNo++)
    {
        for (auto& [at, v] : later) if (at == FrameNo) { size_t p = v.find('='); Vars[v.substr(0, p)] = v.substr(p + 1); VarsChanged = true; }
        if (reset && FrameNo == frames / 2) { HW.context_destroy(); HW.context_reset(); printf("new context at %d\n", FrameNo); }
        // what a frontend may leave behind
        for (int i = 0; i < 20; i++) glBindBufferBase(GL_UNIFORM_BUFFER, i, 0);
        glBlendEquation(GL_FUNC_SUBTRACT); glColorMask(1, 0, 1, 0); glStencilMask(3); glDepthMask(0); glLineWidth(1);
        glUseProgram(0); glBindVertexArray(0); glEnable(GL_CULL_FACE); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glEnable(GL_DITHER);
        auto t0 = std::chrono::steady_clock::now();
        retro_run();
        if (FrameNo % 4 == 3) glFinish();
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (FrameNo >= timefrom && FrameNo > 10) { sum += ms; timed++; if (ms > worst) worst = ms; }
        if (!Frame) missing++;
        if (GLenum e = glGetError()) { if (Errors < 5) printf("frame %d: OpenGL error %04X\n", FrameNo, e); Errors++; }
        if (statetest && FrameNo == frames / 2)
        {
            // the same must happen after going back to a state
            size_t n = retro_serialize_size(); Bytes st(n), st2(n);
            bool ok = retro_serialize(st.data(), n);
            retro_run(); retro_run(); retro_run(); Bytes a = grab();
            ok = ok && retro_unserialize(st.data(), n);
            retro_run(); retro_run(); retro_run(); Bytes b = grab();
            size_t diff = 0; for (size_t i = 0; i < a.size(); i++) diff += abs(a[i] - b[i]) > 2;
            printf("state test: %s, %zu of %zu values differ\n", ok ? "saved and loaded" : "FAILED", diff, a.size());
            Errors += !ok;
        }
        bool shot = every && FrameNo % every == 0;
        for (int s : shots) shot |= s == FrameNo;
        if (shot) { Bytes px = grab(); char name[32]; snprintf(name, sizeof(name), "/%05d.png", FrameNo); WritePNG(OutDir + name, px.data(), Width, Height); }
    }
    printf("%d frames, %.2f ms each (%.0f fps), slowest %.1f ms, %d without a picture, sound: %.0f per frame, loudness %.4f, errors %d\n",
           frames + 1, sum / (timed ? timed : 1), 1000 * timed / (sum > 0 ? sum : 1), worst, missing, AudioFrames / (frames + 1), AudioPower / (AudioFrames * 2 + 1), Errors);
    if (!save.empty()) { Bytes st(retro_serialize_size()); bool ok = retro_serialize(st.data(), st.size()); if (ok) WriteFile(save, st.data(), st.size()); printf("state saved: %d\n", ok); }
    HW.context_destroy();
    if (size_t n = sram.empty() ? 0 : retro_get_memory_size(RETRO_MEMORY_SAVE_RAM)) WriteFile(sram, retro_get_memory_data(RETRO_MEMORY_SAVE_RAM), n);
    retro_unload_game(); retro_deinit();
    printf("closed\n");
    return Errors ? 1 : missing > 2 ? 1 : 0;
}
