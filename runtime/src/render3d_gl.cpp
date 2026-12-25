// The DS's rendering engine on the graphics card (render3d_gl.hpp). The processor's renderer
// (render3d.cpp) is the reference: the same vertex grid, the same attribute math per pixel (in the
// fragment shader, 32-bit floats instead of doubles) and the same texture decoding (render3d_tex.hpp,
// decoded on the processor into a texture atlas). Specs: GBATEK "DS 3D Rendering" and the pages
// named in render3d.cpp.
//
// The frame's buffers: color (RGBA8: 6-bit colors, alpha stored as (alpha + 1) / 32 so that the
// graphics card's blending is the hardware's (src * (a + 1) + dst * (31 - a)) / 32, and the maximum
// of both alphas), the opaque polygon ID (R8UI), the fog flag (R8UI), depth (32-bit float: depth / 2^24
// exactly) and stencil with 8 bits:
//   bits 0-5  ID of the translucent polygon on top, or a "none" ID that no translucent polygon of the
//             frame uses
//   bit 6     the pixel has alpha (it is not blended onto when it has none)
//   bit 7     the shadow mask
// A translucent polygon is drawn twice: first where the pixel has no alpha (not blended, which sets
// bit 6 and its ID), then where the ID on top is not its own (blended). Polygons the hardware treats as
// translucent but whose texture has opaque texels (A3I5, A5I3 at alpha 31) are drawn as opaque for
// those texels and as translucent for the others.

#include "render3d_gl.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "log.hpp"
#include "render3d_tex.hpp"

namespace ds {

namespace {

using namespace tex3d;

// OpenGL types, constants and functions (only those used here; core profile 3.3).
using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLfloat = float;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLchar = char;
using GLsizeiptr = std::ptrdiff_t;
using GLintptr = std::ptrdiff_t;
using GLubyte = unsigned char;
#if defined(_WIN32) && !defined(_WIN64)
#define GL3D_APIENTRY __stdcall
#else
#define GL3D_APIENTRY
#endif

constexpr GLenum kGL_NO_ERROR = 0, kGL_NONE = 0, kGL_ONE = 1;
constexpr GLenum kGL_LINES = 0x0001, kGL_TRIANGLES = 0x0004;
constexpr GLenum kGL_LESS = 0x0201, kGL_LEQUAL = 0x0203, kGL_NOTEQUAL = 0x0205, kGL_EQUAL = 0x0202, kGL_ALWAYS = 0x0207;
constexpr GLenum kGL_SRC_ALPHA = 0x0302, kGL_ONE_MINUS_SRC_ALPHA = 0x0303;
constexpr GLenum kGL_CULL_FACE = 0x0B44, kGL_DEPTH_TEST = 0x0B71, kGL_STENCIL_TEST = 0x0B90, kGL_BLEND = 0x0BE2,
                 kGL_DITHER = 0x0BD0, kGL_SCISSOR_TEST = 0x0C11;
constexpr GLenum kGL_KEEP = 0x1E00, kGL_REPLACE = 0x1E01, kGL_INVERT = 0x150A;
constexpr GLenum kGL_TEXTURE_2D = 0x0DE1, kGL_TEXTURE0 = 0x84C0;
constexpr GLenum kGL_UNSIGNED_BYTE = 0x1401, kGL_UNSIGNED_SHORT = 0x1403, kGL_UNSIGNED_INT = 0x1405, kGL_FLOAT = 0x1406;
constexpr GLenum kGL_RGBA = 0x1908;
constexpr GLenum kGL_RENDERER = 0x1F01, kGL_VERSION = 0x1F02;
constexpr GLenum kGL_NEAREST = 0x2600, kGL_TEXTURE_MAG_FILTER = 0x2800, kGL_TEXTURE_MIN_FILTER = 0x2801,
                 kGL_TEXTURE_WRAP_S = 0x2802, kGL_TEXTURE_WRAP_T = 0x2803, kGL_CLAMP_TO_EDGE = 0x812F;
constexpr GLenum kGL_MAX_TEXTURE_SIZE = 0x0D33, kGL_UNPACK_ALIGNMENT = 0x0CF5, kGL_PACK_ALIGNMENT = 0x0D05;
constexpr GLenum kGL_ARRAY_BUFFER = 0x8892, kGL_STREAM_DRAW = 0x88E0;
constexpr GLenum kGL_FRAGMENT_SHADER = 0x8B30, kGL_VERTEX_SHADER = 0x8B31, kGL_COMPILE_STATUS = 0x8B81,
                 kGL_LINK_STATUS = 0x8B82, kGL_INFO_LOG_LENGTH = 0x8B84;
constexpr GLenum kGL_FRAMEBUFFER = 0x8D40, kGL_READ_FRAMEBUFFER = 0x8CA8, kGL_DRAW_FRAMEBUFFER = 0x8CA9,
                 kGL_FRAMEBUFFER_COMPLETE = 0x8CD5;
constexpr GLbitfield kGL_DEPTH_BUFFER_BIT = 0x0100;
constexpr GLenum kGL_COLOR_ATTACHMENT0 = 0x8CE0, kGL_DEPTH_STENCIL_ATTACHMENT = 0x821A;
constexpr GLenum kGL_RGBA8 = 0x8058, kGL_R8UI = 0x8232, kGL_R16UI = 0x8234, kGL_RGBA8UI = 0x8D7C,
                 kGL_RED_INTEGER = 0x8D94, kGL_RGBA_INTEGER = 0x8D99;
constexpr GLenum kGL_DEPTH32F_STENCIL8 = 0x8CAD, kGL_DEPTH_STENCIL = 0x84F9, kGL_FLOAT_32_UNSIGNED_INT_24_8_REV = 0x8DAD;
constexpr GLenum kGL_COLOR = 0x1800, kGL_STENCIL = 0x1802;
constexpr GLenum kGL_FUNC_ADD = 0x8006, kGL_MAX = 0x8008;
constexpr GLenum kGL_MAJOR_VERSION = 0x821B, kGL_MINOR_VERSION = 0x821C;

#define GL3D_FUNCS(X)                                                                                         \
    X(GLenum, GetError, ())                                                                                   \
    X(const GLubyte*, GetString, (GLenum name))                                                               \
    X(void, GetIntegerv, (GLenum pname, GLint * data))                                                        \
    X(void, Enable, (GLenum cap))                                                                             \
    X(void, Disable, (GLenum cap))                                                                            \
    X(void, Enablei, (GLenum cap, GLuint index))                                                              \
    X(void, Disablei, (GLenum cap, GLuint index))                                                             \
    X(void, Viewport, (GLint x, GLint y, GLsizei w, GLsizei h))                                               \
    X(void, ClearBufferfv, (GLenum buffer, GLint drawbuffer, const GLfloat* value))                           \
    X(void, ClearBufferuiv, (GLenum buffer, GLint drawbuffer, const GLuint* value))                           \
    X(void, ClearBufferiv, (GLenum buffer, GLint drawbuffer, const GLint* value))                             \
    X(void, ClearBufferfi, (GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil))                   \
    X(void, GenTextures, (GLsizei n, GLuint * textures))                                                      \
    X(void, DeleteTextures, (GLsizei n, const GLuint* textures))                                              \
    X(void, DeleteFramebuffers, (GLsizei n, const GLuint* framebuffers))                                      \
    X(void, DeleteBuffers, (GLsizei n, const GLuint* buffers))                                                \
    X(void, DeleteVertexArrays, (GLsizei n, const GLuint* arrays))                                            \
    X(void, DeleteProgram, (GLuint program))                                                                  \
    X(void, BindTexture, (GLenum target, GLuint texture))                                                     \
    X(void, ActiveTexture, (GLenum texture))                                                                  \
    X(void, TexImage2D, (GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,    \
                         GLint border, GLenum format, GLenum type, const void* pixels))                       \
    X(void, TexSubImage2D, (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,         \
                            GLsizei height, GLenum format, GLenum type, const void* pixels))                  \
    X(void, TexParameteri, (GLenum target, GLenum pname, GLint param))                                        \
    X(void, PixelStorei, (GLenum pname, GLint param))                                                         \
    X(void, GenFramebuffers, (GLsizei n, GLuint * ids))                                                       \
    X(void, BindFramebuffer, (GLenum target, GLuint framebuffer))                                             \
    X(void, FramebufferTexture2D, (GLenum target, GLenum attachment, GLenum textarget, GLuint texture,       \
                                   GLint level))                                                              \
    X(GLenum, CheckFramebufferStatus, (GLenum target))                                                        \
    X(void, DrawBuffers, (GLsizei n, const GLenum* bufs))                                                     \
    X(void, ReadBuffer, (GLenum src))                                                                         \
    X(void, ReadPixels, (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type,        \
                         void* pixels))                                                                       \
    X(GLuint, CreateShader, (GLenum type))                                                                    \
    X(void, ShaderSource, (GLuint shader, GLsizei count, const GLchar* const* string, const GLint* length))  \
    X(void, CompileShader, (GLuint shader))                                                                   \
    X(void, GetShaderiv, (GLuint shader, GLenum pname, GLint * params))                                       \
    X(void, GetShaderInfoLog, (GLuint shader, GLsizei bufSize, GLsizei * length, GLchar * infoLog))           \
    X(void, DeleteShader, (GLuint shader))                                                                    \
    X(GLuint, CreateProgram, ())                                                                              \
    X(void, AttachShader, (GLuint program, GLuint shader))                                                    \
    X(void, LinkProgram, (GLuint program))                                                                    \
    X(void, GetProgramiv, (GLuint program, GLenum pname, GLint * params))                                     \
    X(void, GetProgramInfoLog, (GLuint program, GLsizei bufSize, GLsizei * length, GLchar * infoLog))         \
    X(void, UseProgram, (GLuint program))                                                                     \
    X(GLint, GetUniformLocation, (GLuint program, const GLchar* name))                                        \
    X(void, Uniform1i, (GLint location, GLint v0))                                                            \
    X(void, Uniform1ui, (GLint location, GLuint v0))                                                          \
    X(void, Uniform1uiv, (GLint location, GLsizei count, const GLuint* value))                                \
    X(void, Uniform2f, (GLint location, GLfloat v0, GLfloat v1))                                              \
    X(void, GenVertexArrays, (GLsizei n, GLuint * arrays))                                                    \
    X(void, BindVertexArray, (GLuint array))                                                                  \
    X(void, GenBuffers, (GLsizei n, GLuint * buffers))                                                        \
    X(void, BindBuffer, (GLenum target, GLuint buffer))                                                       \
    X(void, BufferData, (GLenum target, GLsizeiptr size, const void* data, GLenum usage))                     \
    X(void, VertexAttribPointer, (GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, \
                                  const void* pointer))                                                       \
    X(void, VertexAttribIPointer, (GLuint index, GLint size, GLenum type, GLsizei stride, const void* pointer)) \
    X(void, EnableVertexAttribArray, (GLuint index))                                                          \
    X(void, DrawArrays, (GLenum mode, GLint first, GLsizei count))                                            \
    X(void, ColorMaski, (GLuint buf, GLboolean r, GLboolean g, GLboolean b, GLboolean a))                     \
    X(void, DepthFunc, (GLenum func))                                                                         \
    X(void, DepthMask, (GLboolean flag))                                                                      \
    X(void, StencilFunc, (GLenum func, GLint ref, GLuint mask))                                               \
    X(void, StencilOp, (GLenum sfail, GLenum dpfail, GLenum dppass))                                          \
    X(void, StencilMask, (GLuint mask))                                                                       \
    X(void, BlendFuncSeparate, (GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha))              \
    X(void, BlendEquationSeparate, (GLenum modeRGB, GLenum modeAlpha))                                      \
    X(void, BlitFramebuffer, (GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0,  \
                              GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter))

struct Gl {
#define GL3D_DECLARE(ret, name, args) ret(GL3D_APIENTRY* name) args = nullptr;
    GL3D_FUNCS(GL3D_DECLARE)
#undef GL3D_DECLARE
};

// ---- Shaders ----

// Polygons. Attributes as the processor's renderer interpolates them: Z and 1/W linearly in screen
// space, the others divided by W (and divided back per pixel).
const char* const kPolyVS = R"(#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_ziw;
layout(location = 2) in vec3 a_col;
layout(location = 3) in vec2 a_st;
layout(location = 4) in uvec4 a_info;
uniform vec2 u_size;
noperspective out float v_z;
noperspective out float v_iw;
noperspective out vec3 v_col;
noperspective out vec2 v_st;
flat out uvec4 v_info;
void main() {
    v_z = a_ziw.x;
    v_iw = a_ziw.y;
    v_col = a_col;
    v_st = a_st;
    v_info = a_info;
    gl_Position = vec4(a_pos / u_size * 2.0 - 1.0, 0.0, 1.0);
}
)";

// v_info: x POLYGON_ATTR; y TEXIMAGE_PARAM's bits 16-25 (repeat, flip, size), bit 31 textured;
// z the texture's place in the atlas (x | y << 16).
const char* const kPolyFS = R"(#version 330 core
noperspective in float v_z;
noperspective in float v_iw;
noperspective in vec3 v_col;
noperspective in vec2 v_st;
flat in uvec4 v_info;
uniform usampler2D u_atlas;
uniform usampler2D u_ids;
uniform sampler2D u_depth_copy;  // the depth buffer before an "equal" batch
uniform uint u_toon[32];
uniform int u_wbuffer;
uniform int u_equal;
uniform int u_pass;       // 0 all texels, 1 only opaque ones, 2 only translucent ones, 3 shadow mask, 4 shadow
uniform int u_highlight;
uniform int u_alpha_test;
uniform uint u_alpha_ref;
layout(location = 0) out vec4 o_color;
layout(location = 1) out uint o_id;
layout(location = 2) out uint o_fog;

int wrap_coord(int c, int size, bool rep, bool flip) {
    if (!rep) return clamp(c, 0, size - 1);
    if (flip) {
        int m = c & (2 * size - 1);
        return m >= size ? 2 * size - 1 - m : m;
    }
    return c & (size - 1);
}

void main() {
    float w = 1.0 / v_iw;
    float zf = u_wbuffer != 0 ? clamp(w, 0.0, 16777215.0) : clamp(v_z, 0.0, 16777215.0);
    float z = floor(zf);
    gl_FragDepth = z / 16777216.0;
    if (u_equal != 0) {  // "equal": within the hardware's margin of what is there
        float old = floor(texelFetch(u_depth_copy, ivec2(gl_FragCoord.xy), 0).r * 16777216.0 + 0.5);
        if (abs(z - old) > (u_wbuffer != 0 ? 255.0 : 512.0)) discard;
    }
    o_id = 0u;
    o_fog = 0u;
    if (u_pass == 3) {  // shadow mask: only the stencil (where it is hidden)
        o_color = vec4(0.0);
        return;
    }
    uint attr = v_info.x;
    uint mode = (attr >> 4) & 3u;
    uint alpha = (attr >> 16) & 31u;
    uint id = (attr >> 24) & 63u;
    uint vr = uint(clamp(v_col.r * w, 0.0, 511.0)) >> 3;
    uint vg = uint(clamp(v_col.g * w, 0.0, 511.0)) >> 3;
    uint vb = uint(clamp(v_col.b * w, 0.0, 511.0)) >> 3;
    uint toon = u_toon[vr >> 1];
    if (mode == 2u) {
        if (u_highlight != 0) {
            vg = vr;
            vb = vr;
        } else {
            vr = toon & 63u;
            vg = (toon >> 8) & 63u;
            vb = (toon >> 16) & 63u;
        }
    }
    uint r = vr, g = vg, b = vb, a = alpha;
    if ((v_info.y & 0x80000000u) != 0u) {
        uint tp = v_info.y;
        int shift = int(tp & 7u);  // a replacement (w << shift) x (h << shift) large
        int s = int(floor(v_st.x * w)) >> (4 - shift);
        int t = int(floor(v_st.y * w)) >> (4 - shift);
        int tw = (8 << int((tp >> 20) & 7u)) << shift, th = (8 << int((tp >> 23) & 7u)) << shift;
        s = wrap_coord(s, tw, (tp & 0x10000u) != 0u, (tp & 0x40000u) != 0u);
        t = wrap_coord(t, th, (tp & 0x20000u) != 0u, (tp & 0x80000u) != 0u);
        uvec4 tc = texelFetch(u_atlas, ivec2(int(v_info.z & 0xFFFFu) + s, int(v_info.z >> 16) + t), 0);
        if ((mode & 1u) != 0u) {  // decal (also shadow polygons)
            if (tc.a == 31u) {
                r = tc.r;
                g = tc.g;
                b = tc.b;
            } else if (tc.a > 0u) {
                r = (tc.r * tc.a + vr * (31u - tc.a)) >> 5;
                g = (tc.g * tc.a + vg * (31u - tc.a)) >> 5;
                b = (tc.b * tc.a + vb * (31u - tc.a)) >> 5;
            }
        } else {  // modulation
            r = ((tc.r + 1u) * (vr + 1u) - 1u) >> 6;
            g = ((tc.g + 1u) * (vg + 1u) - 1u) >> 6;
            b = ((tc.b + 1u) * (vb + 1u) - 1u) >> 6;
            a = ((tc.a + 1u) * (a + 1u) - 1u) >> 5;
        }
    }
    if (mode == 2u && u_highlight != 0) {
        r = min(63u, r + (toon & 63u));
        g = min(63u, g + ((toon >> 8) & 63u));
        b = min(63u, b + ((toon >> 16) & 63u));
    }
    if (alpha == 0u) a = 31u;  // wireframe
    if (a == 0u) discard;
    if (u_alpha_test != 0 && a <= u_alpha_ref) discard;
    if (u_pass == 1 && a != 31u) discard;
    if (u_pass == 2 && a == 31u) discard;
    if (u_pass == 4 && texelFetch(u_ids, ivec2(gl_FragCoord.xy), 0).r == id) discard;  // not on its own object
    o_color = vec4(vec3(r, g, b) / 63.0, float(a + 1u) / 32.0);
    o_id = id;
    o_fog = (attr >> 15) & 1u;
}
)";

// A triangle over the whole frame.
const char* const kFullVS = R"(#version 330 core
void main() {
    vec2 p = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1));
    gl_Position = vec4(p, 0.0, 1.0);
}
)";

// The rear-plane bitmap (texture slots 2 and 3), as the processor's renderer reads it.
const char* const kRearFS = R"(#version 330 core
uniform usampler2D u_rear_color;
uniform usampler2D u_rear_depth;
uniform int u_scale;
uniform int u_offset;
uniform uint u_ofs;
uniform uint u_clear_id;
uniform int u_alpha_only;  // 1: only where the bitmap has alpha (for the stencil)
layout(location = 0) out vec4 o_color;
layout(location = 1) out uint o_id;
layout(location = 2) out uint o_fog;
uint expand6(uint c) { return c != 0u ? c * 2u + 1u : 0u; }
void main() {
    int x = int(gl_FragCoord.x), y = int(gl_FragCoord.y);
    uint ny = uint(y / u_scale);
    uint nx = uint((x - u_offset + 256 * u_scale) / u_scale);
    ivec2 i = ivec2(int((nx + u_ofs) & 255u), int((ny + (u_ofs >> 8)) & 255u));
    uint c = texelFetch(u_rear_color, i, 0).r, d = texelFetch(u_rear_depth, i, 0).r;
    bool has_alpha = (c & 0x8000u) != 0u;
    if (u_alpha_only != 0 && !has_alpha) discard;
    o_color = vec4(float(expand6(c & 31u)) / 63.0, float(expand6((c >> 5) & 31u)) / 63.0,
                   float(expand6((c >> 10) & 31u)) / 63.0, has_alpha ? 1.0 : 0.0);
    uint d15 = d & 0x7FFFu;
    gl_FragDepth = float(d15 * 512u + ((d15 + 1u) / 32768u) * 511u) / 16777216.0;
    o_id = u_clear_id;
    o_fog = d >> 15;
}
)";

// Edge marking and fog on the finished frame, into render3d's format (bytes: red, green, blue 0-63,
// alpha 0-31; all 0 where the alpha is 0).
const char* const kFinishFS = R"(#version 330 core
uniform sampler2D u_color;
uniform usampler2D u_ids;
uniform usampler2D u_fogs;
uniform sampler2D u_depth;
uniform int u_edges;
uniform int u_fog;
uniform int u_alpha_only;
uniform uint u_clear_id;
uniform uint u_clear_depth;
uniform uint u_edge_colors[8];
uniform uint u_fog_color;
uniform uint u_fog_alpha;
uniform uint u_fog_offset;
uniform int u_fog_shift;
uniform uint u_fog_table[34];
out vec4 o_out;
uint depth_at(ivec2 p) { return uint(texelFetch(u_depth, p, 0).r * 16777216.0 + 0.5); }
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(u_ids, 0);
    vec4 cv = texelFetch(u_color, p, 0);
    uvec3 c = uvec3(round(cv.rgb * 63.0));
    uint a = uint(max(round(cv.a * 32.0) - 1.0, 0.0));
    uint z = depth_at(p);
    if (u_edges != 0) {
        uint id = texelFetch(u_ids, p, 0).r;
        bool mark = false;
        ivec2 n[4] = ivec2[4](ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1));
        for (int k = 0; k < 4 && !mark; ++k) {
            ivec2 q = p + n[k];
            bool inside = q.x >= 0 && q.y >= 0 && q.x < size.x && q.y < size.y;
            uint nid = inside ? texelFetch(u_ids, q, 0).r : u_clear_id;
            uint nz = inside ? depth_at(q) : u_clear_depth;
            mark = nid != id && z < nz;
        }
        if (mark) {
            uint e = u_edge_colors[id >> 3];
            c = uvec3(e & 63u, (e >> 8) & 63u, (e >> 16) & 63u);
        }
    }
    if (u_fog != 0 && texelFetch(u_fogs, p, 0).r != 0u) {
        // The table's entry n is reached at offset + (n + 1) steps; linear in between (GBATEK "DS 3D Fog").
        uint density = u_fog_table[0];
        if (z >= u_fog_offset) {
            uint q = (z - u_fog_offset) >> 2;
            uint id = q >> uint(17 - u_fog_shift);
            uint frac = (q & ((1u << uint(17 - u_fog_shift)) - 1u)) << uint(u_fog_shift);
            if (id >= 32u) {
                id = 32u;
                frac = 0u;
            }
            density = (u_fog_table[id] * (0x20000u - frac) + u_fog_table[id + 1u] * frac) >> 17;
        }
        if (density >= 127u) density = 128u;
        if (u_alpha_only == 0) {
            uvec3 fc = uvec3(u_fog_color & 63u, (u_fog_color >> 8) & 63u, (u_fog_color >> 16) & 63u);
            c = (fc * density + c * (128u - density)) >> 7;
        }
        a = (u_fog_alpha * density + a * (128u - density)) >> 7;
    }
    o_out = a != 0u ? vec4(vec3(c), float(a)) / 255.0 : vec4(0.0);
}
)";

struct Vertex {
    float x, y;     // on the frame's grid, in pixels
    float z, iw;    // depth for the Z-buffer, 1/W
    float r, g, b;  // color / W
    float s, t;     // texture coordinates / W
    uint32_t attr, tex, atlas, unused;
};
static_assert(sizeof(Vertex) == 52);

enum class Kind : uint8_t { Opaque, Mixed, Translucent, Mask, Shadow };

// Consecutive polygons drawn with the same state.
struct Batch {
    Kind kind = Kind::Opaque;
    uint8_t id = 0;            // translucent ones: their polygon ID
    bool equal = false;        // depth test "equal"
    bool depth_write = true;   // translucent ones: attribute bit 11
    bool fog = true;           // translucent ones: attribute bit 15 (keeps the fog flag)
    bool clear_mask = false;   // shadow mask: a new volume, clear the mask first
    GLint tri_first = 0, tri_count = 0, line_first = 0, line_count = 0;
};

struct Program {
    GLuint id = 0;
    std::unordered_map<std::string, GLint> uniforms;
    GLint at(Gl& gl, const char* name) {
        auto it = uniforms.find(name);
        if (it != uniforms.end()) return it->second;
        const GLint loc = gl.GetUniformLocation(id, name);
        uniforms.emplace(name, loc);
        return loc;
    }
};

class Renderer {
public:
    bool init(GlLoader load, std::string& error);
    bool render(const RenderInput& in, int scale, uint32_t* out, bool wide);
    void release();  // deletes what it made on the graphics card (with its context current)
    std::string description;
    Gl3dStats stats;

private:
    bool compile(Program& p, const char* vs, const char* fs, std::string& error);
    bool targets(int w, int h);
    void build(const RenderInput& in, const std::vector<Polygon3D>& list, int scale);
    bool place_texture(const Texture& t, uint32_t& where, int& shift);
    void clear(const RenderInput& in, int scale, int offset, uint8_t none_id);
    void draw(const RenderInput& in);
    void finish(const RenderInput& in);
    void bind_texture(int unit, GLuint tex) {
        gl.ActiveTexture(kGL_TEXTURE0 + static_cast<GLenum>(unit));
        gl.BindTexture(kGL_TEXTURE_2D, tex);
    }
    GLuint make_texture(GLint internal, int w, int h, GLenum format, GLenum type);

    Gl gl;
    Program poly_, rear_, finish_;
    GLuint vao_ = 0, vbo_ = 0, empty_vao_ = 0;
    GLuint fbo_main_ = 0, fbo_shadow_ = 0, fbo_out_ = 0, fbo_copy_ = 0;
    GLuint color_ = 0, ids_ = 0, fogs_ = 0, depth_ = 0, out_ = 0, depth_copy_ = 0;
    GLuint atlas_ = 0, rear_color_ = 0, rear_depth_ = 0;
    int w_ = 0, h_ = 0;
    int atlas_size_ = 0;

    // The atlas: textures on shelves of their height.
    struct Placed {
        uint32_t where = 0;  // x | y << 16
        uint32_t version = 0;
        uint64_t used = 0;
        int shift = 0;  // its texels are a replacement's, (w << shift) x (h << shift)
    };
    struct Shelf {
        int y = 0, h = 0, x = 0;
    };
    std::unordered_map<uint64_t, Placed> placed_;
    std::vector<Shelf> shelves_;
    int next_y_ = 0;
    bool atlas_full_ = false;  // this frame's textures did not all fit
    TexCache cache_;
    uint64_t frame_ = 0;
    uint8_t stencil_none_ = 63;  // the frame's ID for "no translucent polygon on top"

    std::vector<Vertex> tris_, lines_;
    std::vector<Batch> batches_;
    std::vector<uint16_t> rear_pixels_;
};

GLuint Renderer::make_texture(GLint internal, int w, int h, GLenum format, GLenum type) {
    GLuint t = 0;
    gl.GenTextures(1, &t);
    gl.BindTexture(kGL_TEXTURE_2D, t);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MIN_FILTER, kGL_NEAREST);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_MAG_FILTER, kGL_NEAREST);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_S, kGL_CLAMP_TO_EDGE);
    gl.TexParameteri(kGL_TEXTURE_2D, kGL_TEXTURE_WRAP_T, kGL_CLAMP_TO_EDGE);
    gl.TexImage2D(kGL_TEXTURE_2D, 0, internal, w, h, 0, format, type, nullptr);
    return t;
}

bool Renderer::compile(Program& p, const char* vs, const char* fs, std::string& error) {
    auto shader = [&](GLenum type, const char* src) -> GLuint {
        const GLuint s = gl.CreateShader(type);
        gl.ShaderSource(s, 1, &src, nullptr);
        gl.CompileShader(s);
        GLint ok = 0;
        gl.GetShaderiv(s, kGL_COMPILE_STATUS, &ok);
        if (!ok) {
            GLint n = 0;
            gl.GetShaderiv(s, kGL_INFO_LOG_LENGTH, &n);
            std::string msg(static_cast<size_t>(std::max(n, 1)), '\0');
            gl.GetShaderInfoLog(s, n, nullptr, msg.data());
            error = "shader: " + std::string(msg.c_str());
            gl.DeleteShader(s);
            return 0;
        }
        return s;
    };
    const GLuint v = shader(kGL_VERTEX_SHADER, vs);
    if (!v) return false;
    const GLuint f = shader(kGL_FRAGMENT_SHADER, fs);
    if (!f) return false;
    p.id = gl.CreateProgram();
    gl.AttachShader(p.id, v);
    gl.AttachShader(p.id, f);
    gl.LinkProgram(p.id);
    gl.DeleteShader(v);
    gl.DeleteShader(f);
    GLint ok = 0;
    gl.GetProgramiv(p.id, kGL_LINK_STATUS, &ok);
    if (!ok) {
        GLint n = 0;
        gl.GetProgramiv(p.id, kGL_INFO_LOG_LENGTH, &n);
        std::string msg(static_cast<size_t>(std::max(n, 1)), '\0');
        gl.GetProgramInfoLog(p.id, n, nullptr, msg.data());
        error = "program: " + std::string(msg.c_str());
        return false;
    }
    return true;
}

bool Renderer::init(GlLoader load, std::string& error) {
    bool all = true;
    std::string missing;
#define GL3D_LOAD(ret, name, args)                                                     \
    gl.name = reinterpret_cast<ret(GL3D_APIENTRY*) args>(load("gl" #name));            \
    if (!gl.name) {                                                                    \
        all = false;                                                                   \
        missing += " gl" #name;                                                        \
    }
    GL3D_FUNCS(GL3D_LOAD)
#undef GL3D_LOAD
    if (!all) {
        error = "OpenGL functions missing:" + missing;
        return false;
    }
    while (gl.GetError() != kGL_NO_ERROR) {
    }
    GLint major = 0, minor = 0;
    gl.GetIntegerv(kGL_MAJOR_VERSION, &major);
    gl.GetIntegerv(kGL_MINOR_VERSION, &minor);
    const char* renderer = reinterpret_cast<const char*>(gl.GetString(kGL_RENDERER));
    const char* version = reinterpret_cast<const char*>(gl.GetString(kGL_VERSION));
    description = std::string(renderer ? renderer : "?") + ", OpenGL " + (version ? version : "?");
    if (major < 3 || (major == 3 && minor < 3)) {
        error = "OpenGL 3.3 needed, the graphics card has " + std::to_string(major) + "." + std::to_string(minor);
        return false;
    }
    if (!compile(poly_, kPolyVS, kPolyFS, error) || !compile(rear_, kFullVS, kRearFS, error) ||
        !compile(finish_, kFullVS, kFinishFS, error))
        return false;

    GLint max_size = 0;
    gl.GetIntegerv(kGL_MAX_TEXTURE_SIZE, &max_size);
    atlas_size_ = std::min(4096, static_cast<int>(max_size));
    if (atlas_size_ < 1024) {
        error = "textures of 1024 pixels needed, the graphics card allows " + std::to_string(max_size);
        return false;
    }
    atlas_ = make_texture(static_cast<GLint>(kGL_RGBA8UI), atlas_size_, atlas_size_, kGL_RGBA_INTEGER, kGL_UNSIGNED_BYTE);
    rear_color_ = make_texture(static_cast<GLint>(kGL_R16UI), 256, 256, kGL_RED_INTEGER, kGL_UNSIGNED_SHORT);
    rear_depth_ = make_texture(static_cast<GLint>(kGL_R16UI), 256, 256, kGL_RED_INTEGER, kGL_UNSIGNED_SHORT);

    gl.GenVertexArrays(1, &vao_);
    gl.GenVertexArrays(1, &empty_vao_);
    gl.GenBuffers(1, &vbo_);
    gl.BindVertexArray(vao_);
    gl.BindBuffer(kGL_ARRAY_BUFFER, vbo_);
    const GLsizei stride = sizeof(Vertex);
    gl.VertexAttribPointer(0, 2, kGL_FLOAT, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, x)));
    gl.VertexAttribPointer(1, 2, kGL_FLOAT, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, z)));
    gl.VertexAttribPointer(2, 3, kGL_FLOAT, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, r)));
    gl.VertexAttribPointer(3, 2, kGL_FLOAT, 0, stride, reinterpret_cast<const void*>(offsetof(Vertex, s)));
    gl.VertexAttribIPointer(4, 4, kGL_UNSIGNED_INT, stride, reinterpret_cast<const void*>(offsetof(Vertex, attr)));
    for (GLuint i = 0; i < 5; ++i) gl.EnableVertexAttribArray(i);
    gl.BindVertexArray(0);

    gl.GenFramebuffers(1, &fbo_main_);
    gl.GenFramebuffers(1, &fbo_shadow_);
    gl.GenFramebuffers(1, &fbo_out_);
    gl.GenFramebuffers(1, &fbo_copy_);
    gl.PixelStorei(kGL_UNPACK_ALIGNMENT, 4);
    gl.PixelStorei(kGL_PACK_ALIGNMENT, 4);
    const GLenum err = gl.GetError();
    if (err != kGL_NO_ERROR) {
        error = "OpenGL error " + std::to_string(err) + " while setting up";
        return false;
    }
    return true;
}

bool Renderer::targets(int w, int h) {
    if (w == w_ && h == h_) return true;
    const GLuint old[6] = {color_, ids_, fogs_, depth_, out_, depth_copy_};
    if (color_) gl.DeleteTextures(6, old);
    color_ = make_texture(static_cast<GLint>(kGL_RGBA8), w, h, kGL_RGBA, kGL_UNSIGNED_BYTE);
    ids_ = make_texture(static_cast<GLint>(kGL_R8UI), w, h, kGL_RED_INTEGER, kGL_UNSIGNED_BYTE);
    fogs_ = make_texture(static_cast<GLint>(kGL_R8UI), w, h, kGL_RED_INTEGER, kGL_UNSIGNED_BYTE);
    depth_ = make_texture(static_cast<GLint>(kGL_DEPTH32F_STENCIL8), w, h, kGL_DEPTH_STENCIL, kGL_FLOAT_32_UNSIGNED_INT_24_8_REV);
    out_ = make_texture(static_cast<GLint>(kGL_RGBA8), w, h, kGL_RGBA, kGL_UNSIGNED_BYTE);
    depth_copy_ = make_texture(static_cast<GLint>(kGL_DEPTH32F_STENCIL8), w, h, kGL_DEPTH_STENCIL, kGL_FLOAT_32_UNSIGNED_INT_24_8_REV);

    gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo_main_);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_COLOR_ATTACHMENT0, kGL_TEXTURE_2D, color_, 0);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_COLOR_ATTACHMENT0 + 1, kGL_TEXTURE_2D, ids_, 0);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_COLOR_ATTACHMENT0 + 2, kGL_TEXTURE_2D, fogs_, 0);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_DEPTH_STENCIL_ATTACHMENT, kGL_TEXTURE_2D, depth_, 0);
    const GLenum main_bufs[3] = {kGL_COLOR_ATTACHMENT0, kGL_COLOR_ATTACHMENT0 + 1, kGL_COLOR_ATTACHMENT0 + 2};
    gl.DrawBuffers(3, main_bufs);
    bool ok = gl.CheckFramebufferStatus(kGL_FRAMEBUFFER) == kGL_FRAMEBUFFER_COMPLETE;

    // Shadow polygons read the opaque IDs, so they draw without them.
    gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo_shadow_);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_COLOR_ATTACHMENT0, kGL_TEXTURE_2D, color_, 0);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_COLOR_ATTACHMENT0 + 2, kGL_TEXTURE_2D, fogs_, 0);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_DEPTH_STENCIL_ATTACHMENT, kGL_TEXTURE_2D, depth_, 0);
    const GLenum shadow_bufs[3] = {kGL_COLOR_ATTACHMENT0, kGL_NONE, kGL_COLOR_ATTACHMENT0 + 2};
    gl.DrawBuffers(3, shadow_bufs);
    ok = ok && gl.CheckFramebufferStatus(kGL_FRAMEBUFFER) == kGL_FRAMEBUFFER_COMPLETE;

    gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo_out_);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_COLOR_ATTACHMENT0, kGL_TEXTURE_2D, out_, 0);
    const GLenum out_bufs[1] = {kGL_COLOR_ATTACHMENT0};
    gl.DrawBuffers(1, out_bufs);
    ok = ok && gl.CheckFramebufferStatus(kGL_FRAMEBUFFER) == kGL_FRAMEBUFFER_COMPLETE;

    // The copy of the depth buffer that "equal" polygons compare with.
    gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo_copy_);
    gl.FramebufferTexture2D(kGL_FRAMEBUFFER, kGL_DEPTH_STENCIL_ATTACHMENT, kGL_TEXTURE_2D, depth_copy_, 0);
    const GLenum no_bufs[1] = {kGL_NONE};
    gl.DrawBuffers(1, no_bufs);
    ok = ok && gl.CheckFramebufferStatus(kGL_FRAMEBUFFER) == kGL_FRAMEBUFFER_COMPLETE;
    if (!ok) {
        log("3D on the graphics card: frame buffers of " + std::to_string(w) + "x" + std::to_string(h) + " are not complete");
        w_ = h_ = 0;
        return false;
    }
    w_ = w;
    h_ = h;
    return true;
}

// A texture's place in the atlas, its texels sent there if they are new or changed.
bool Renderer::place_texture(const Texture& t, uint32_t& where, int& shift) {
    uint64_t key = 0;
    uint32_t version = 0;
    const uint32_t* texels = cache_.get(t, key, version, shift);
    const int tw = t.w << shift, th = t.h << shift;
    auto it = placed_.find(key);
    if (it != placed_.end() && it->second.shift != shift) {  // a replacement came or went: another size
        placed_.erase(it);
        it = placed_.end();
    }
    if (it == placed_.end()) {
        int x = -1, y = -1;
        for (Shelf& s : shelves_)
            if (s.h == th && s.x + tw <= atlas_size_) {
                x = s.x;
                y = s.y;
                s.x += tw;
                break;
            }
        if (x < 0) {
            if (next_y_ + th > atlas_size_ || tw > atlas_size_) {
                atlas_full_ = true;
                return false;
            }
            shelves_.push_back({next_y_, th, tw});
            x = 0;
            y = next_y_;
            next_y_ += th;
        }
        it = placed_.emplace(key, Placed{static_cast<uint32_t>(x) | (static_cast<uint32_t>(y) << 16), 0, 0, shift}).first;
    }
    Placed& p = it->second;
    p.used = frame_;
    if (p.version != version) {
        gl.TexSubImage2D(kGL_TEXTURE_2D, 0, static_cast<GLint>(p.where & 0xFFFF), static_cast<GLint>(p.where >> 16), tw, th,
                         kGL_RGBA_INTEGER, kGL_UNSIGNED_BYTE, texels);
        p.version = version;
        ++stats.texture_uploads;
    }
    where = p.where;
    return true;
}

void Renderer::build(const RenderInput& in, const std::vector<Polygon3D>& list, int scale) {
    tris_.clear();
    lines_.clear();
    batches_.clear();
    bool mask_dirty = false;  // a shadow polygon was drawn since the last mask: the next mask starts a volume
    gl.ActiveTexture(kGL_TEXTURE0);
    gl.BindTexture(kGL_TEXTURE_2D, atlas_);
    for (const Polygon3D& poly : list) {
        const int n = poly.count;
        if (n < 2) continue;
        const uint32_t attr = poly.attr;
        const uint32_t mode = (attr >> 4) & 3, alpha = (attr >> 16) & 31;
        const uint8_t id = static_cast<uint8_t>((attr >> 24) & 63);
        Texture tex = Texture::of(in.texture, in.palette, poly.texparam, poly.pltt);
        bool textured = (in.disp3dcnt & 1) && tex.format != 0;
        uint32_t where = 0;
        int shift = 0;
        if (textured && !place_texture(tex, where, shift)) textured = false;  // the atlas is full: drawn without

        Batch b;
        if (mode == 3) {
            b.kind = id == 0 ? Kind::Mask : Kind::Shadow;
        } else if (alpha == 0) {
            b.kind = Kind::Opaque;  // wireframe
        } else if (alpha == 31) {
            b.kind = textured && (tex.format == 1 || tex.format == 6) ? Kind::Mixed : Kind::Opaque;
        } else {
            b.kind = Kind::Translucent;
        }
        const bool trans = b.kind != Kind::Opaque && b.kind != Kind::Mask;
        b.id = trans ? id : 0;
        b.equal = attr & 0x4000;
        b.depth_write = !trans || (attr & 0x800);
        b.fog = !trans || (attr & 0x8000);
        if (b.kind == Kind::Mask) {
            b.clear_mask = mask_dirty;
            mask_dirty = false;
        } else if (b.kind == Kind::Shadow) {
            mask_dirty = true;
        }

        // Vertices on this scale's grid, as the processor's renderer has them.
        std::array<Vertex, 10> v{};
        int64_t area2 = 0;
        for (int i = 0; i < n; ++i) {
            const Vertex3D& s = poly.v[static_cast<size_t>(i)];
            const int32_t x = scale == 1 ? s.x : static_cast<int32_t>((int64_t{s.xf} * scale) >> 8);
            const int32_t y = scale == 1 ? s.y : static_cast<int32_t>((int64_t{s.yf} * scale) >> 8);
            const double iw = 1.0 / s.w;
            Vertex& o = v[static_cast<size_t>(i)];
            o.x = static_cast<float>(x);
            o.y = static_cast<float>(y);
            o.z = static_cast<float>(s.z);
            o.iw = static_cast<float>(iw);
            o.r = static_cast<float>(s.r * iw);
            o.g = static_cast<float>(s.g * iw);
            o.b = static_cast<float>(s.b * iw);
            o.s = static_cast<float>(s.s * iw);
            o.t = static_cast<float>(s.t * iw);
            o.attr = attr;
            o.tex = (poly.texparam & 0x03FF0000u) | (textured ? 0x80000000u | static_cast<uint32_t>(shift) : 0u);
            o.atlas = where;
        }
        for (int i = 0; i < n; ++i) {
            const Vertex& a = v[static_cast<size_t>(i)];
            const Vertex& c = v[static_cast<size_t>((i + 1) % n)];
            area2 += static_cast<int64_t>(a.x) * static_cast<int64_t>(c.y) - static_cast<int64_t>(c.x) * static_cast<int64_t>(a.y);
        }

        // A new batch unless it draws as the last one does.
        Batch* last = batches_.empty() ? nullptr : &batches_.back();
        const bool same = last && !b.clear_mask && last->kind == b.kind && last->id == b.id && last->equal == b.equal &&
                          last->depth_write == b.depth_write && last->fog == b.fog;
        if (!same) {
            b.tri_first = static_cast<GLint>(tris_.size());
            b.line_first = static_cast<GLint>(lines_.size());
            batches_.push_back(b);
            last = &batches_.back();
        }
        if (alpha == 0 || area2 == 0 || n == 2) {  // wireframe, or a line: its edges
            // A wireframe polygon's edges are its outermost pixels: half a pixel inside its outline.
            float cx = 0, cy = 0;
            for (int i = 0; i < n; ++i) {
                cx += v[static_cast<size_t>(i)].x / static_cast<float>(n);
                cy += v[static_cast<size_t>(i)].y / static_cast<float>(n);
            }
            for (int i = 0; i < (n == 2 ? 1 : n); ++i) {
                Vertex a = v[static_cast<size_t>(i)], c = v[static_cast<size_t>((i + 1) % n)];
                const float dx = c.x - a.x, dy = c.y - a.y, len = std::sqrt(dx * dx + dy * dy);
                if (area2 != 0 && len > 0) {
                    float nx = dy / len, ny = -dx / len;
                    if (nx * (cx - a.x) + ny * (cy - a.y) < 0) nx = -nx, ny = -ny;
                    a.x += 0.5f * nx, a.y += 0.5f * ny, c.x += 0.5f * nx, c.y += 0.5f * ny;
                }
                lines_.push_back(a);
                lines_.push_back(c);
            }
        } else {
            for (int i = 1; i + 1 < n; ++i) {
                tris_.push_back(v[0]);
                tris_.push_back(v[static_cast<size_t>(i)]);
                tris_.push_back(v[static_cast<size_t>(i + 1)]);
            }
        }
        last->tri_count = static_cast<GLint>(tris_.size()) - last->tri_first;
        last->line_count = static_cast<GLint>(lines_.size()) - last->line_first;
    }
}

void Renderer::clear(const RenderInput& in, int scale, int offset, uint8_t none_id) {
    gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo_main_);
    gl.Viewport(0, 0, w_, h_);
    gl.Disable(kGL_BLEND);
    gl.Disable(kGL_SCISSOR_TEST);
    for (GLuint i = 0; i < 3; ++i) gl.ColorMaski(i, 1, 1, 1, 1);
    gl.DepthMask(1);
    gl.StencilMask(0xFF);
    const uint32_t cc = in.clear_color;
    const uint32_t alpha = (cc >> 16) & 31;
    const GLuint clear_id = (cc >> 24) & 63;
    const GLuint clear_fog = (cc & 0x8000) ? 1 : 0;
    const GLint stencil = none_id | (alpha ? 0x40 : 0);
    if (in.disp3dcnt & 0x4000) {  // rear-plane bitmap: color in texture slot 2, depth in slot 3
        rear_pixels_.resize(256 * 256 * 2);
        const Flat tex(in.texture);
        for (uint32_t i = 0; i < 256 * 256; ++i) {
            rear_pixels_[i] = tex.read16(0x40000 + i * 2);
            rear_pixels_[256 * 256 + i] = tex.read16(0x60000 + i * 2);
        }
        bind_texture(1, rear_color_);
        gl.TexSubImage2D(kGL_TEXTURE_2D, 0, 0, 0, 256, 256, kGL_RED_INTEGER, kGL_UNSIGNED_SHORT, rear_pixels_.data());
        bind_texture(2, rear_depth_);
        gl.TexSubImage2D(kGL_TEXTURE_2D, 0, 0, 0, 256, 256, kGL_RED_INTEGER, kGL_UNSIGNED_SHORT, rear_pixels_.data() + 256 * 256);
        gl.ClearBufferfi(kGL_DEPTH_STENCIL, 0, 1.0f, none_id);
        gl.UseProgram(rear_.id);
        gl.Uniform1i(rear_.at(gl, "u_rear_color"), 1);
        gl.Uniform1i(rear_.at(gl, "u_rear_depth"), 2);
        gl.Uniform1i(rear_.at(gl, "u_scale"), scale);
        gl.Uniform1i(rear_.at(gl, "u_offset"), offset);
        gl.Uniform1ui(rear_.at(gl, "u_ofs"), in.clear_offset);
        gl.Uniform1ui(rear_.at(gl, "u_clear_id"), clear_id);
        gl.BindVertexArray(empty_vao_);
        gl.Enable(kGL_DEPTH_TEST);
        gl.DepthFunc(kGL_ALWAYS);
        gl.Disable(kGL_STENCIL_TEST);
        gl.Uniform1i(rear_.at(gl, "u_alpha_only"), 0);
        gl.DrawArrays(kGL_TRIANGLES, 0, 3);
        // Where the bitmap has alpha: the stencil's bit for it.
        gl.Enable(kGL_STENCIL_TEST);
        gl.StencilFunc(kGL_ALWAYS, none_id | 0x40, 0xFF);
        gl.StencilOp(kGL_KEEP, kGL_KEEP, kGL_REPLACE);
        for (GLuint i = 0; i < 3; ++i) gl.ColorMaski(i, 0, 0, 0, 0);
        gl.DepthMask(0);
        gl.Uniform1i(rear_.at(gl, "u_alpha_only"), 1);
        gl.DrawArrays(kGL_TRIANGLES, 0, 3);
        stats.draws += 2;
        for (GLuint i = 0; i < 3; ++i) gl.ColorMaski(i, 1, 1, 1, 1);
        gl.DepthMask(1);
    } else {
        const uint32_t c = rgb6(static_cast<uint16_t>(cc));
        const GLfloat color[4] = {static_cast<float>(c & 63) / 63.0f, static_cast<float>((c >> 8) & 63) / 63.0f,
                                  static_cast<float>((c >> 16) & 63) / 63.0f, alpha ? static_cast<float>(alpha + 1) / 32.0f : 0.0f};
        gl.ClearBufferfv(kGL_COLOR, 0, color);
        const GLuint id[4] = {clear_id, 0, 0, 0}, fog[4] = {clear_fog, 0, 0, 0};
        gl.ClearBufferuiv(kGL_COLOR, 1, id);
        gl.ClearBufferuiv(kGL_COLOR, 2, fog);
        const float depth = static_cast<float>(expand_depth(in.clear_depth & 0x7FFF)) / 16777216.0f;
        gl.ClearBufferfi(kGL_DEPTH_STENCIL, 0, depth, stencil);
    }
}

void Renderer::draw(const RenderInput& in) {
    gl.BindVertexArray(vao_);
    gl.BindBuffer(kGL_ARRAY_BUFFER, vbo_);
    const GLint line_base = static_cast<GLint>(tris_.size());
    tris_.insert(tris_.end(), lines_.begin(), lines_.end());  // one buffer: the triangles, then the lines
    gl.BufferData(kGL_ARRAY_BUFFER, static_cast<GLsizeiptr>(tris_.size() * sizeof(Vertex)), tris_.data(), kGL_STREAM_DRAW);

    gl.UseProgram(poly_.id);
    gl.Uniform2f(poly_.at(gl, "u_size"), static_cast<float>(w_), static_cast<float>(h_));
    gl.Uniform1i(poly_.at(gl, "u_atlas"), 0);
    gl.Uniform1i(poly_.at(gl, "u_ids"), 3);
    gl.Uniform1i(poly_.at(gl, "u_depth_copy"), 4);
    std::array<GLuint, 32> toon{};
    for (size_t i = 0; i < 32; ++i) toon[i] = rgb6(in.toon[i]);
    gl.Uniform1uiv(poly_.at(gl, "u_toon"), 32, toon.data());
    gl.Uniform1i(poly_.at(gl, "u_wbuffer"), in.wbuffer ? 1 : 0);
    gl.Uniform1i(poly_.at(gl, "u_highlight"), (in.disp3dcnt & 2) ? 1 : 0);
    gl.Uniform1i(poly_.at(gl, "u_alpha_test"), (in.disp3dcnt & 4) ? 1 : 0);
    gl.Uniform1ui(poly_.at(gl, "u_alpha_ref"), in.alpha_ref & 31);
    const GLint u_pass = poly_.at(gl, "u_pass"), u_equal = poly_.at(gl, "u_equal");
    bind_texture(0, atlas_);
    bind_texture(3, 0);  // the opaque IDs, only while shadow polygons draw (they are not attached then)
    gl.Enable(kGL_DEPTH_TEST);
    gl.Enable(kGL_STENCIL_TEST);
    gl.Disable(kGL_CULL_FACE);
    gl.Disable(kGL_DITHER);
    gl.BlendFuncSeparate(kGL_SRC_ALPHA, kGL_ONE_MINUS_SRC_ALPHA, kGL_ONE, kGL_ONE);
    gl.BlendEquationSeparate(kGL_FUNC_ADD, kGL_MAX);
    const bool blending = in.disp3dcnt & 8;

    auto draws = [&](const Batch& b, int pass) {
        gl.Uniform1i(u_pass, pass);
        if (b.tri_count) gl.DrawArrays(kGL_TRIANGLES, b.tri_first, b.tri_count);
        if (b.line_count) gl.DrawArrays(kGL_LINES, line_base + b.line_first, b.line_count);
        stats.draws += (b.tri_count ? 1 : 0) + (b.line_count ? 1 : 0);
    };
    auto opaque_state = [&] {
        gl.Disablei(kGL_BLEND, 0);
        gl.ColorMaski(0, 1, 1, 1, 1);
        gl.ColorMaski(1, 1, 1, 1, 1);
        gl.ColorMaski(2, 1, 1, 1, 1);
        gl.DepthMask(1);
    };
    GLuint fbo = fbo_main_;
    gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo);
    bool depth_changed = true;  // since the last copy for "equal" polygons
    for (const Batch& b : batches_) {
        const GLuint want = b.kind == Kind::Shadow ? fbo_shadow_ : fbo_main_;
        if (want != fbo) {
            fbo = want;
            gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo);
            bind_texture(3, fbo == fbo_shadow_ ? ids_ : 0);
            gl.ActiveTexture(kGL_TEXTURE0);
        }
        // "Equal" compares in the shader with a copy of the depth buffer (masks: on the depth buffer itself,
        // at most the margin behind what is there).
        const bool equal_copy = b.equal && b.kind != Kind::Mask;
        if (equal_copy && depth_changed) {
            depth_changed = false;
            gl.BindFramebuffer(kGL_READ_FRAMEBUFFER, fbo);
            gl.BindFramebuffer(kGL_DRAW_FRAMEBUFFER, fbo_copy_);
            gl.BlitFramebuffer(0, 0, w_, h_, 0, 0, w_, h_, kGL_DEPTH_BUFFER_BIT, kGL_NEAREST);
            gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo);
            bind_texture(4, depth_copy_);
            gl.ActiveTexture(kGL_TEXTURE0);
        }
        // (What "equal" polygons write is within the margin of what was there: no new copy for them.)
        if (!b.equal && b.kind != Kind::Mask && (b.depth_write || b.kind == Kind::Mixed)) depth_changed = true;
        gl.Uniform1i(u_equal, equal_copy ? 1 : 0);
        gl.DepthFunc(equal_copy ? kGL_ALWAYS : b.equal ? kGL_LEQUAL : kGL_LESS);
        const GLint none = static_cast<GLint>(stencil_none_);
        auto translucent = [&](int pass) {
            // Masks: color, not the opaque ID, the fog flag only to clear it.
            gl.ColorMaski(0, 1, 1, 1, 1);
            gl.ColorMaski(1, 0, 0, 0, 0);
            const GLboolean f = b.fog ? 0 : 1;
            gl.ColorMaski(2, f, f, f, f);
            gl.DepthMask(b.depth_write ? 1 : 0);
            if (blending) {
                // Where the pixel has no alpha: not blended; it gets alpha and this ID.
                gl.Disablei(kGL_BLEND, 0);
                gl.StencilFunc(kGL_NOTEQUAL, 0x40 | b.id, 0x40);
                gl.StencilOp(kGL_KEEP, kGL_KEEP, kGL_REPLACE);
                gl.StencilMask(0x7F);
                draws(b, pass);
                // Elsewhere, where the translucent polygon on top is not one with this ID: blended.
                gl.Enablei(kGL_BLEND, 0);
                gl.StencilFunc(kGL_NOTEQUAL, b.id, 0x3F);
                gl.StencilMask(0x3F);
                draws(b, pass);
                gl.Disablei(kGL_BLEND, 0);
            } else {
                gl.Disablei(kGL_BLEND, 0);
                gl.StencilFunc(kGL_NOTEQUAL, 0x40 | b.id, 0x3F);
                gl.StencilOp(kGL_KEEP, kGL_KEEP, kGL_REPLACE);
                gl.StencilMask(0x7F);
                draws(b, pass);
            }
        };
        switch (b.kind) {
            case Kind::Opaque:
            case Kind::Mixed:
                opaque_state();
                gl.StencilFunc(kGL_ALWAYS, 0x40 | none, 0xFF);
                gl.StencilOp(kGL_KEEP, kGL_KEEP, kGL_REPLACE);
                gl.StencilMask(0x7F);
                draws(b, b.kind == Kind::Mixed ? 1 : 0);
                if (b.kind == Kind::Mixed) translucent(2);
                break;
            case Kind::Translucent:
                translucent(0);
                break;
            case Kind::Mask:
                if (b.clear_mask) {
                    const GLint zero = 0;
                    gl.StencilMask(0x80);
                    gl.ClearBufferiv(kGL_STENCIL, 0, &zero);
                }
                for (GLuint i = 0; i < 3; ++i) gl.ColorMaski(i, 0, 0, 0, 0);
                gl.DepthMask(0);
                gl.Disablei(kGL_BLEND, 0);
                gl.StencilFunc(kGL_ALWAYS, 0x80, 0xFF);
                gl.StencilOp(kGL_KEEP, kGL_REPLACE, kGL_KEEP);
                gl.StencilMask(0x80);
                draws(b, 3);
                break;
            case Kind::Shadow: {
                // Where the mask is set (cleared as it is drawn: once per volume), not on its own object.
                gl.ColorMaski(0, 1, 1, 1, 1);
                const GLboolean f = b.fog ? 0 : 1;
                gl.ColorMaski(2, f, f, f, f);
                gl.DepthMask(b.depth_write ? 1 : 0);
                if (blending) gl.Enablei(kGL_BLEND, 0);
                else gl.Disablei(kGL_BLEND, 0);
                gl.StencilFunc(kGL_EQUAL, 0x80, 0x80);
                gl.StencilOp(kGL_KEEP, kGL_KEEP, kGL_INVERT);
                gl.StencilMask(0x80);
                draws(b, 4);
                gl.Disablei(kGL_BLEND, 0);
                break;
            }
        }
    }
    gl.BindVertexArray(0);
}

void Renderer::finish(const RenderInput& in) {
    gl.BindFramebuffer(kGL_FRAMEBUFFER, fbo_out_);
    gl.Viewport(0, 0, w_, h_);
    gl.Disable(kGL_DEPTH_TEST);
    gl.Disable(kGL_STENCIL_TEST);
    gl.Disablei(kGL_BLEND, 0);
    gl.ColorMaski(0, 1, 1, 1, 1);
    gl.UseProgram(finish_.id);
    bind_texture(0, color_);
    bind_texture(1, ids_);
    bind_texture(2, fogs_);
    bind_texture(3, depth_);
    gl.Uniform1i(finish_.at(gl, "u_color"), 0);
    gl.Uniform1i(finish_.at(gl, "u_ids"), 1);
    gl.Uniform1i(finish_.at(gl, "u_fogs"), 2);
    gl.Uniform1i(finish_.at(gl, "u_depth"), 3);
    gl.Uniform1i(finish_.at(gl, "u_edges"), (in.disp3dcnt & 0x20) ? 1 : 0);
    gl.Uniform1i(finish_.at(gl, "u_fog"), (in.disp3dcnt & 0x80) ? 1 : 0);
    gl.Uniform1i(finish_.at(gl, "u_alpha_only"), (in.disp3dcnt & 0x40) ? 1 : 0);
    gl.Uniform1ui(finish_.at(gl, "u_clear_id"), (in.clear_color >> 24) & 63);
    gl.Uniform1ui(finish_.at(gl, "u_clear_depth"), expand_depth(in.clear_depth & 0x7FFF));
    std::array<GLuint, 8> edges{};
    for (size_t i = 0; i < 8; ++i) edges[i] = rgb6(in.edge_colors[i]);
    gl.Uniform1uiv(finish_.at(gl, "u_edge_colors"), 8, edges.data());
    gl.Uniform1ui(finish_.at(gl, "u_fog_color"), rgb6(static_cast<uint16_t>(in.fog_color)));
    gl.Uniform1ui(finish_.at(gl, "u_fog_alpha"), (in.fog_color >> 16) & 31);
    gl.Uniform1ui(finish_.at(gl, "u_fog_offset"), (in.fog_offset & 0x7FFFu) * 0x200u);
    gl.Uniform1i(finish_.at(gl, "u_fog_shift"), static_cast<GLint>((in.disp3dcnt >> 8) & 15));
    std::array<GLuint, 34> table{};
    for (size_t i = 0; i < 32; ++i) table[i + 1] = in.fog_table[i] & 0x7F;
    table[0] = table[1];
    table[33] = table[32];
    gl.Uniform1uiv(finish_.at(gl, "u_fog_table"), 34, table.data());
    gl.BindVertexArray(empty_vao_);
    gl.DrawArrays(kGL_TRIANGLES, 0, 3);
    ++stats.draws;
    gl.BindVertexArray(0);
}

bool Renderer::render(const RenderInput& in, int scale, uint32_t* out, bool wide) {
    scale = std::clamp(scale, 1, kMaxRenderScale);
    wide = wide && in.has_wide;
    const int w = (wide ? kWideWidth : 256) * scale, h = 192 * scale;
    if (!targets(w, h)) return false;
    ++frame_;
    cache_.next_frame();
    const std::vector<Polygon3D>& list = wide ? in.wide : in.polygons;

    // An ID no translucent polygon of the frame has, for "no translucent polygon on top".
    std::array<bool, 64> used{};
    for (const Polygon3D& p : list) {
        const uint32_t a = (p.attr >> 16) & 31, m = (p.attr >> 4) & 3, f = (p.texparam >> 26) & 7;
        if (m == 3 || (a != 0 && a != 31) || (a == 31 && (f == 1 || f == 6))) used[(p.attr >> 24) & 63] = true;
    }
    stencil_none_ = 63;
    for (int i = 63; i >= 0; --i)
        if (!used[static_cast<size_t>(i)]) {
            stencil_none_ = static_cast<uint8_t>(i);
            break;
        }

    atlas_full_ = false;
    build(in, list, scale);
    if (atlas_full_) {  // start the atlas anew with only this frame's textures
        placed_.clear();
        shelves_.clear();
        next_y_ = 0;
        ++stats.atlas_resets;
        atlas_full_ = false;
        build(in, list, scale);
        if (atlas_full_) log_once("3D on the graphics card: the textures of a frame do not fit, some are drawn without", 0);
    } else if (frame_ % 600 == 0) {  // forget textures not used for a while (their space stays until a reset)
        for (auto it = placed_.begin(); it != placed_.end();) it = it->second.used + 600 < frame_ ? placed_.erase(it) : std::next(it);
    }

    clear(in, scale, (wide ? kWideMargin : 0) * scale, stencil_none_);
    draw(in);
    finish(in);
    gl.BindFramebuffer(kGL_READ_FRAMEBUFFER, fbo_out_);
    gl.ReadBuffer(kGL_COLOR_ATTACHMENT0);
    gl.ReadPixels(0, 0, w, h, kGL_RGBA, kGL_UNSIGNED_BYTE, out);
    ++stats.frames;
    const GLenum err = gl.GetError();
    if (err != kGL_NO_ERROR) {
        log("3D on the graphics card: OpenGL error " + std::to_string(err) + "; the processor draws from now on");
        return false;
    }
    return true;
}

void Renderer::release() {
    if (!gl.GetError) return;  // init found no OpenGL functions: nothing was made
    const GLuint textures[9] = {color_, ids_, fogs_, depth_, out_, depth_copy_, atlas_, rear_color_, rear_depth_};
    const GLuint fbos[4] = {fbo_main_, fbo_shadow_, fbo_out_, fbo_copy_};
    const GLuint arrays[2] = {vao_, empty_vao_};
    if (gl.DeleteTextures) gl.DeleteTextures(9, textures);
    if (gl.DeleteFramebuffers) gl.DeleteFramebuffers(4, fbos);
    if (gl.DeleteBuffers) gl.DeleteBuffers(1, &vbo_);
    if (gl.DeleteVertexArrays) gl.DeleteVertexArrays(2, arrays);
    if (gl.DeleteProgram)
        for (const Program* p : {&poly_, &rear_, &finish_})
            if (p->id) gl.DeleteProgram(p->id);
    while (gl.GetError() != kGL_NO_ERROR) {
    }
}

Renderer* renderer = nullptr;

}  // namespace

bool gl3d_init(GlLoader load, std::string& error) {
    if (renderer) return true;
    auto* r = new Renderer;
    if (!r->init(load, error)) {
        r->release();
        delete r;
        return false;
    }
    renderer = r;
    return true;
}

bool gl3d_render(const RenderInput& in, int scale, uint32_t* out, bool wide) {
    return renderer && renderer->render(in, scale, out, wide);
}

void gl3d_shutdown() {
    if (!renderer) return;
    renderer->release();
    delete renderer;
    renderer = nullptr;
}

std::string gl3d_description() { return renderer ? renderer->description : std::string(); }

Gl3dStats gl3d_stats() { return renderer ? renderer->stats : Gl3dStats{}; }

}  // namespace ds
