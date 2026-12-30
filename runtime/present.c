// Finished picture and mouse pointer onto the window.
#include "runtime.h"
#include "gl.h"
#include "present.h"
#include "input.h"
#include <stdio.h>

static uint32_t shader(uint32_t kind, const char *text)
{
    uint32_t s = glCreateShader(kind);
    int ok = 0;
    glShaderSource(s, 1, &text, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char b[500] = ""; glGetShaderInfoLog(s, sizeof b, NULL, b); logf_("present: shader error: %s", b); }
    return s;
}
// One triangle that covers the window, because glBlitFramebuffer of this Mesa writes to the wrong place. The picture's rows
// are stored top first. d3d9.c sets everything else again before it draws, except the vertex array.
static uint32_t link(uint32_t v, const char *fragment)
{
    uint32_t f = shader(GL_FRAGMENT_SHADER, fragment), p = glCreateProgram();
    int ok = 0;
    glAttachShader(p, v); glAttachShader(p, f);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) host_log("present: program not linked");
    glDeleteShader(f);
    return p;
}
static void draw_image(int x, int y, int w, int h, int window_w, int window_h)       // the bound texture, in units of 1280x720
{
    x = x * window_w / 1280; y = y * window_h / 720;
    w = w * window_w / 1280; h = h * window_h / 720;
    glEnable(GL_SCISSOR_TEST);                      // the triangle is larger than the viewport
    glScissor(x, window_h - y - h, w, h);
    glViewport(x, window_h - y - h, w, h);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
}
static void draw_pointer(int window_w, int window_h)       // with the vertex array and sampler of draw_picture
{
    static uint32_t texture, id;
    Pointer p;
    int x, y;
    if (in_steering() || !in_pointer(&p, &x, &y)) return;
    if (!texture || id != p.id) {
        id = p.id;
        if (texture) glDeleteTextures(1, &texture);
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, p.w, p.h);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, p.w, p.h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, p.pixels);
    } else glBindTexture(GL_TEXTURE_2D, texture);
    draw_image(x - p.hot_x, y - p.hot_y, p.w, p.h, window_w, window_h);
}
// Small text over the picture: number of pictures per second, and what input.c wants to say.
static const uint8_t font[59][5] = {                // space to Z, a byte for each column, lowest bit on top
    {0,0,0,0,0},{0,0,0x5f,0,0},{0,7,0,7,0},{0x14,0x7f,0x14,0x7f,0x14},{0x24,0x2a,0x7f,0x2a,0x12},{0x23,0x13,8,0x64,0x62},{0x36,0x49,0x56,0x20,0x50},{0,8,7,3,0},
    {0,0x1c,0x22,0x41,0},{0,0x41,0x22,0x1c,0},{0x2a,0x1c,0x7f,0x1c,0x2a},{8,8,0x3e,8,8},{0,0x80,0x70,0x30,0},{8,8,8,8,8},{0,0,0x60,0x60,0},{0x20,0x10,8,4,2},
    {0x3e,0x51,0x49,0x45,0x3e},{0,0x42,0x7f,0x40,0},{0x72,0x49,0x49,0x49,0x46},{0x21,0x41,0x49,0x4d,0x33},{0x18,0x14,0x12,0x7f,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3c,0x4a,0x49,0x49,0x31},{0x41,0x21,0x11,9,7},
    {0x36,0x49,0x49,0x49,0x36},{0x46,0x49,0x49,0x29,0x1e},{0,0,0x14,0,0},{0,0x40,0x34,0,0},{0,8,0x14,0x22,0x41},{0x14,0x14,0x14,0x14,0x14},{0,0x41,0x22,0x14,8},{2,1,0x59,9,6},
    {0x3e,0x41,0x5d,0x59,0x4e},{0x7c,0x12,0x11,0x12,0x7c},{0x7f,0x49,0x49,0x49,0x36},{0x3e,0x41,0x41,0x41,0x22},{0x7f,0x41,0x41,0x41,0x3e},{0x7f,0x49,0x49,0x49,0x41},{0x7f,9,9,9,1},{0x3e,0x41,0x41,0x51,0x73},
    {0x7f,8,8,8,0x7f},{0,0x41,0x7f,0x41,0},{0x20,0x40,0x41,0x3f,1},{0x7f,8,0x14,0x22,0x41},{0x7f,0x40,0x40,0x40,0x40},{0x7f,2,0x1c,2,0x7f},{0x7f,4,8,0x10,0x7f},{0x3e,0x41,0x41,0x41,0x3e},
    {0x7f,9,9,9,6},{0x3e,0x41,0x51,0x21,0x5e},{0x7f,9,0x19,0x29,0x46},{0x26,0x49,0x49,0x49,0x32},{3,1,0x7f,1,3},{0x3f,0x40,0x40,0x40,0x3f},{0x1f,0x20,0x40,0x20,0x1f},{0x3f,0x40,0x38,0x40,0x3f},
    {0x63,0x14,8,0x14,0x63},{3,4,0x78,4,3},{0x61,0x59,0x49,0x4d,0x43},
};
typedef struct { uint32_t texture; char text[64]; int w, h; } Label;
static void draw_label(Label *l, const char *text, int x, int y, int window_w, int window_h)      // x < 0: centred
{
    enum { SCALE = 3, PAD = 6, MAX_W = 64 * 6 * SCALE + 2 * PAD, TALL = 7 * SCALE + 2 * PAD };
    static uint32_t pixels[MAX_W * TALL];
    if (!l->texture || strcmp(l->text, text)) {
        int n = strlen(text);
        snprintf(l->text, sizeof l->text, "%s", text);
        l->w = n * 6 * SCALE - SCALE + 2 * PAD; l->h = TALL;
        for (int i = 0; i < l->w * l->h; i++) pixels[i] = 0x90000000;
        for (int i = 0; i < n; i++) {
            int c = text[i] >= ' ' && text[i] <= 'Z' ? text[i] - ' ' : 0;
            for (int u = 0; u < 5 * SCALE; u++) for (int v = 0; v < 7 * SCALE; v++) if (font[c][u / SCALE] >> v / SCALE & 1) pixels[(v + PAD) * l->w + PAD + i * 6 * SCALE + u] = 0xffffffff;
        }
        if (l->texture) glDeleteTextures(1, &l->texture);
        glGenTextures(1, &l->texture);
        glBindTexture(GL_TEXTURE_2D, l->texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, l->w, l->h);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, l->w, l->h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pixels);
    } else glBindTexture(GL_TEXTURE_2D, l->texture);
    draw_image(x < 0 ? (1280 - l->w) / 2 : x, y, l->w, l->h, window_w, window_h);
}
static void draw_overlay(int window_w, int window_h)
{
    static Label rate, message;
    static char text[64];
    static uint64_t since, last, longest;
    static int count;
    uint64_t now = host_ticks_ns();
    char t[64];
    if (last && now - last > longest) longest = now - last;
    last = now;
    if (!since) since = now;
    else if (count++, now - since >= 500000000) {   // the longest wait shows the jerks an average hides
        snprintf(text, sizeof text, "%d FPS  MAX %d MS", (int)(count * 1e9 / (now - since) + 0.5), (int)(longest / 1000000));
        since = now; count = 0; longest = 0;
    }
    if (in_fps() && text[0]) draw_label(&rate, text, 1280 - 16 * 18 - 80, 8, window_w, window_h);
    if (in_note(t, now)) draw_label(&message, t, -1, 60, window_w, window_h);
}
void draw_picture(unsigned framebuffer, int w, int h, unsigned window_framebuffer, int window_w, int window_h, int pointer)
{
    enum { UNIT = 30 };                             // d3d9.c uses 0 to 19 and 31
    static uint32_t program, pointer_program, vao, sampler;
    static int filter;
    int texture = 0, old_vao = 0, want = w == window_w && h == window_h ? GL_NEAREST : GL_LINEAR;
    if (!program) {
        uint32_t v = shader(GL_VERTEX_SHADER, "#version 430 core\nout vec2 at;\n"
            "void main() { vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0; at = vec2(p.x, 1.0 - p.y); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n");
        program = link(v, "#version 430 core\nlayout(binding = 30) uniform sampler2D picture;\nin vec2 at;\nlayout(location = 0) out vec4 colour;\n"
            "void main() { colour = vec4(textureLod(picture, at, 0.0).rgb, 1.0); }\n");
        pointer_program = link(v, "#version 430 core\nlayout(binding = 30) uniform sampler2D picture;\nin vec2 at;\nlayout(location = 0) out vec4 colour;\n"
            "void main() { colour = textureLod(picture, at, 0.0); }\n");
        glDeleteShader(v);
        glGenVertexArrays(1, &vao);
        glGenSamplers(1, &sampler);
        glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(sampler, GL_TEXTURE_SRGB_DECODE_EXT, GL_SKIP_DECODE_EXT);       // the bytes go to the screen as they are
    }
    if (filter != want) {
        filter = want;
        glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, want);
        glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, want);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &texture);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &old_vao);
    glBindFramebuffer(GL_FRAMEBUFFER, window_framebuffer);
    glViewport(0, 0, window_w, window_h);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE); glDisable(GL_FRAMEBUFFER_SRGB);
    for (int i = 0; i < 6; i++) glDisable(GL_CLIP_DISTANCE0 + i);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glColorMaski(0, 1, 1, 1, 1);
    glActiveTexture(GL_TEXTURE0 + UNIT);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindSampler(UNIT, sampler);
    glUseProgram(program);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (pointer) { glUseProgram(pointer_program); draw_pointer(window_w, window_h); draw_overlay(window_w, window_h); }
    glBindVertexArray(old_vao);
    glBindSampler(UNIT, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
}
