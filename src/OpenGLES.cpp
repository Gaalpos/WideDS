/*
    WideDS: lets the OpenGL renderer run on OpenGL ES 3.x. See OpenGLES.h.
*/
#include <string.h>
#include <vector>
#include "types.h"
#include "PlatformOGL.h"
#include "OpenGLES.h"

namespace melonDS::OpenGL
{

bool IsES = false;

// ---- functions that OpenGL ES doesn't have

typedef void (APIENTRYP FloatFunc)(GLfloat);
typedef void (APIENTRYP Float2Func)(GLfloat, GLfloat);
static FloatFunc ClearDepthf;
static Float2Func DepthRangef;
static PFNGLTEXIMAGE2DPROC TexImage2D;
static PFNGLTEXIMAGE3DPROC TexImage3D;
static PFNGLTEXSUBIMAGE2DPROC TexSubImage2D;
static PFNGLTEXSUBIMAGE3DPROC TexSubImage3D;
static PFNGLREADPIXELSPROC ReadPixels;

static void APIENTRY ES_ClearDepth(GLdouble d) { ClearDepthf((GLfloat)d); }
static void APIENTRY ES_DepthRange(GLdouble n, GLdouble f) { DepthRangef((GLfloat)n, (GLfloat)f); }
static void APIENTRY ES_DrawBuffer(GLenum buf) { glDrawBuffers(1, &buf); }
static void APIENTRY ES_FramebufferTexture(GLenum target, GLenum attachment, GLuint tex, GLint level)
{
    // the renderer only uses this with plain 2D textures
    glFramebufferTexture2D(target, attachment, GL_TEXTURE_2D, tex, level);
}
static void* APIENTRY ES_MapBuffer(GLenum target, GLenum access)
{
    GLint size = 0;
    glGetBufferParameteriv(target, GL_BUFFER_SIZE, &size);
    return glMapBufferRange(target, 0, size, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
}
static void APIENTRY ES_BindFragDataLocation(GLuint, GLuint, const GLchar*) {} // part of the translated shader

// the DS's own color format (alpha in the top bit) has no OpenGL ES equivalent.
// the closest one has the alpha in the lowest bit and red at the top
static const void* Convert1555(const void* data, size_t count)
{
    static thread_local std::vector<u16> buf;
    if (!data) return nullptr;
    if (buf.size() < count) buf.resize(count);
    const u16* src = (const u16*)data;
    u16* dst = buf.data();
    for (size_t i = 0; i < count; i++)
    {
        u16 c = src[i];
        dst[i] = (u16)(((c & 0x1F) << 11) | ((c & 0x3E0) << 1) | ((c & 0x7C00) >> 9) | (c >> 15));
    }
    return dst;
}

// OpenGL ES wants sized formats in more cases
static GLint SizedFormat(GLint fmt)
{
    if (fmt == GL_RGBA) return GL_RGBA8;
    if (fmt == GL_RGB) return GL_RGB8;
    return fmt;
}

static void APIENTRY ES_TexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt, GLenum type, const void* data)
{
    if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) { data = Convert1555(data, (size_t)w * h); type = GL_UNSIGNED_SHORT_5_5_5_1; }
    TexImage2D(target, level, SizedFormat(ifmt), w, h, border, fmt, type, data);
}
static void APIENTRY ES_TexImage3D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLsizei d, GLint border, GLenum fmt, GLenum type, const void* data)
{
    if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) { data = Convert1555(data, (size_t)w * h * d); type = GL_UNSIGNED_SHORT_5_5_5_1; }
    TexImage3D(target, level, SizedFormat(ifmt), w, h, d, border, fmt, type, data);
}
static void APIENTRY ES_TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, const void* data)
{
    if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) { data = Convert1555(data, (size_t)w * h); type = GL_UNSIGNED_SHORT_5_5_5_1; }
    TexSubImage2D(target, level, x, y, w, h, fmt, type, data);
}
static void APIENTRY ES_TexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum fmt, GLenum type, const void* data)
{
    if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) { data = Convert1555(data, (size_t)w * h * d); type = GL_UNSIGNED_SHORT_5_5_5_1; }
    TexSubImage3D(target, level, x, y, z, w, h, d, fmt, type, data);
}
static void APIENTRY ES_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void* data)
{
    if (type != GL_UNSIGNED_SHORT_1_5_5_5_REV) { ReadPixels(x, y, w, h, fmt, type, data); return; }
    static thread_local std::vector<u8> buf;
    size_t count = (size_t)w * h;
    if (buf.size() < count * 4) buf.resize(count * 4);
    ReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
    const u8* src = buf.data();
    u16* dst = (u16*)data;
    for (size_t i = 0; i < count; i++, src += 4)
        dst[i] = (u16)((src[0] >> 3) | ((src[1] >> 3) << 5) | ((src[2] >> 3) << 10) | ((src[3] >> 7) << 15));
}

// ---- loading

static bool HasExtension(const char* name)
{
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++)
    {
        auto e = (const char*)glGetStringi(GL_EXTENSIONS, i);
        if (e && !strcmp(e, name)) return true;
    }
    return false;
}

std::string LoadFunctions(void* (*load)(const char*))
{
    if (!gladLoadGLLoader(load)) return "OpenGL couldn't be loaded";

    auto version = (const char*)glGetString(GL_VERSION);
    IsES = version && !strncmp(version, "OpenGL ES", 9);
    GLint maj = 0, min = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &maj); glGetIntegerv(GL_MINOR_VERSION, &min);
    if (!IsES)
        return (maj * 10 + min >= 32) ? "" : "OpenGL 3.2 or newer is needed";
    if (maj < 3) return "OpenGL ES 3.0 or newer is needed";

    // glad only knows desktop versions, and skips the functions of those that are newer than
    // the version number of this context. OpenGL ES has them anyway
    #define LOAD(name) if (!glad_##name) *(void**)&glad_##name = load(#name)
    LOAD(glGetUniformBlockIndex); LOAD(glUniformBlockBinding); LOAD(glBindSampler); LOAD(glTexStorage3D);
    LOAD(glProgramBinary); LOAD(glGetProgramBinary); LOAD(glFramebufferTextureLayer); LOAD(glMapBufferRange);
    #undef LOAD

    if (maj == 3 && min < 2)
    {
        // separate color masks per output, and texture borders: extensions before 3.2
        const char* suffix = HasExtension("GL_EXT_draw_buffers_indexed") ? "EXT" : HasExtension("GL_OES_draw_buffers_indexed") ? "OES" : nullptr;
        if (!suffix) return "OpenGL ES 3.2, or the draw_buffers_indexed extension, is needed";
        *(void**)&glad_glColorMaski = load((std::string("glColorMaski") + suffix).c_str());
        if (!HasExtension("GL_EXT_texture_border_clamp") && !HasExtension("GL_OES_texture_border_clamp") && !HasExtension("GL_NV_texture_border_clamp"))
            return "OpenGL ES 3.2, or the texture_border_clamp extension, is needed";
    }

    ClearDepthf = (FloatFunc)load("glClearDepthf");
    DepthRangef = (Float2Func)load("glDepthRangef");
    if (!ClearDepthf || !DepthRangef || !glad_glColorMaski || !glad_glMapBufferRange || !glad_glGetUniformBlockIndex)
        return "this OpenGL ES driver lacks functions that are needed";

    GLint ubo = 0;
    glGetIntegerv(GL_MAX_UNIFORM_BLOCK_SIZE, &ubo);
    if (ubo < 32768) return "this OpenGL ES driver's uniform blocks are too small";

    TexImage2D = glad_glTexImage2D; TexImage3D = glad_glTexImage3D;
    TexSubImage2D = glad_glTexSubImage2D; TexSubImage3D = glad_glTexSubImage3D;
    ReadPixels = glad_glReadPixels;
    glad_glTexImage2D = ES_TexImage2D; glad_glTexImage3D = ES_TexImage3D;
    glad_glTexSubImage2D = ES_TexSubImage2D; glad_glTexSubImage3D = ES_TexSubImage3D;
    glad_glReadPixels = ES_ReadPixels;
    glad_glClearDepth = ES_ClearDepth;
    glad_glDepthRange = ES_DepthRange;
    glad_glDrawBuffer = ES_DrawBuffer;
    glad_glFramebufferTexture = ES_FramebufferTexture;
    glad_glMapBuffer = ES_MapBuffer;
    glad_glBindFragDataLocation = ES_BindFragDataLocation;
    return "";
}

// ---- shaders

std::string TranslateShader(const std::string& source, const std::vector<std::pair<const char*, unsigned>>& outputs)
{
    std::string s = source;
    size_t pos = s.find("#version");
    size_t end = pos == std::string::npos ? 0 : s.find('\n', pos) + 1;
    s = "#version 300 es\n"
        "precision highp float;\nprecision highp int;\n"
        "precision highp sampler2D;\nprecision highp sampler2DArray;\n"
        "precision highp isampler2D;\nprecision highp usampler2D;\nprecision highp usampler2DArray;\n"
        + s.substr(end);
    for (auto& [name, loc] : outputs)
    {
        std::string decl = std::string("out vec4 ") + name + ";";
        size_t p = s.find(decl);
        if (p != std::string::npos) s.insert(p, "layout(location = " + std::to_string(loc) + ") ");
    }
    return s;
}

}
