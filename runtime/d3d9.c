// Direct3D 9 on OpenGL 4.3.
// Guest objects are two words {method table, index}; everything else lives in native structures. Locks work on copies in guest
// memory and OpenGL is only called from drawing, clearing, copying and presenting, so resources can be filled from any thread.
#include "runtime.h"
#include "input.h"
#include "gl.h"
#include "shader.h"
#include "progcache.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

enum { OK = 0, INVALIDCALL = 0x8876086c, NOTAVAILABLE = 0x8876086a, NOINTERFACE = 0x80004002 };
enum { T_D3D = 1, T_DEVICE, T_TEXTURE, T_SURFACE, T_VOLUME, T_VB, T_IB, T_DECL, T_VS, T_PS, T_STATE, T_QUERY, T_CHAIN };
enum { USAGE_RT = 1, USAGE_DEPTH = 2, USAGE_AUTOGEN = 0x400, USAGE_DYNAMIC = 0x200 };
enum { MAX_LEVELS = 14, MAX_OBJECTS = 65536, SCREEN_W = 1280, SCREEN_H = 720 };

typedef struct Obj Obj;
typedef struct { uint32_t offset, pitch, slice, size; int w, h, d; } Level;
struct Obj {
    uint8_t type, pool, kind;       // kind: 2 = 2D, 3 = cube, 4 = volume
    int refs, bound;                // references held by the game, and by the device or other objects
    uint32_t addr, index;
    // textures and stand-alone surfaces
    int w, h, d, levels, fmt, usage, layer_size, samples;
    Level level[MAX_LEVELS];
    uint32_t sys, sys_size;         // guest copy of all levels and faces
    uint16_t dirty[6];              // levels to upload, for each face
    struct Rows { uint16_t lo, hi, held_lo, held_hi; } *rows;   // for [face * levels + level]: rows to upload, rows locked for writing
    uint32_t gl, lod, gl_lod;       // OpenGL name; largest level to use (SetLOD)
    int drawn, stale;               // OpenGL has written to it: its levels may need generating; its guest copy is old
    int as_srgb;                    // stored as SRGB8_ALPHA8 because OpenGL has no sRGB version of the format
    Obj **subs;                     // surfaces handed out: [face * levels + level]
    // surfaces and volumes of a texture
    Obj *tex; int face, lv;
    // buffers
    uint32_t size, dirty_lo, dirty_hi; int discard;
    // declarations: elements {stream, offset, type, method, usage, index}
    struct { uint16_t stream, offset; uint8_t type, method, usage, index; } el[65]; int n_el; uint32_t fvf;
    // shaders
    struct Code *code;
    struct State *state; uint8_t *mask;             // state block: for each word whether it belongs to the block
    // queries: the pieces of the count between the two calls of Issue
    uint32_t query_type; int running; uint32_t result, first, last;
};

// everything a state block saves
typedef struct State {
    Obj *tex[20], *vs, *ps, *decl, *ib, *vb[16];    // first, so that they can be handled as one array
    uint32_t rs[256], ss[20][14], ts[8][33];
    uint32_t vb_offset[16], vb_stride[16], vb_freq[16];
    float vc[256][4], pc[224][4];
    int32_t vi[16][4], pi[16][4], vbool[16], pbool[16];
    uint32_t viewport[6], scissor[4];
    float transform[12][16], material[17], clip[6][4];
    uint32_t light[8][26], light_on[8];
} State;
enum { OBJECTS = 40, WORDS = sizeof(State) / 4 };

static struct {
    Obj *d3d, *self, *rt[4], *depth, *back, *auto_depth, *chain;
    State s, *saved;                // saved: the real state while a state block is recorded
    uint8_t recorded[WORDS];
    int vc_dirty, pc_dirty, w, h, shown, started, scene;
    uint32_t vao, ubo[3], stream_vb, stream_ib, stream_at, stream_ib_at, enabled;
    uint32_t present[14], frame, draws, thread;
    uint32_t cursor_x, cursor_y;
} D;
static Obj *objects[MAX_OBJECTS];
static uint32_t object_hint = 1;
extern const Native vt_d3d[], vt_device[], vt_texture[], vt_cube[], vt_volumetex[], vt_surface[], vt_volume[], vt_buffer[], vt_decl[], vt_shader[], vt_state[], vt_query[], vt_chain[];
uint32_t rt_native_at(const Native *n);

#define THIS obj(c, ARG(0))
#define FARG(n) as_float(ARG(n))
static float as_float(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static void touched(const void *p, uint32_t bytes) { memset(D.recorded + ((const uint32_t *)p - (const uint32_t *)&D.s), 1, (bytes + 3) / 4); }
#define TOUCH(p, n) do { if (D.saved) touched(p, n); } while (0)

// ---------------------------------------------------------------- objects
static uint32_t vtable(const Native *t)
{
    static struct { const Native *t; uint32_t a; } made[16];
    int i = 0, n = 0;
    while (made[i].t && made[i].t != t) i++;
    if (made[i].t) return made[i].a;
    while (t[n].name) n++;
    uint32_t v[128];
    for (int k = 0; k < n; k++) v[k] = rt_native_at(&t[k]);
    made[i].a = rt_static(v, 4 * n);
    made[i].t = t;
    return made[i].a;
}
static Obj *obj(Cpu *c, uint32_t a) { return a ? objects[rd32(c->mem, a + 4)] : NULL; }
static Obj *new_obj(int type, const Native *t)
{
    Obj *o = calloc(1, sizeof *o);
    host_lock();
    uint32_t k = object_hint;
    while (objects[k]) k = k + 1 < MAX_OBJECTS ? k + 1 : 1;
    object_hint = k + 1 < MAX_OBJECTS ? k + 1 : 1;
    objects[k] = o;
    host_unlock();
    *o = (Obj){.type = type, .refs = 1, .index = k};
    o->addr = gm_alloc(16);
    wr32(g_mem, o->addr, vtable(t));
    wr32(g_mem, o->addr + 4, k);
    return o;
}
static Obj *grave[4096];                            // objects whose OpenGL parts the drawing thread still has to free
static int graves;
static int counting;                                // occlusion queries between begin and end
static void forget_framebuffers(uint32_t gl);

// What OpenGL is set to, so that only changes are sent. All ones means unknown; nothing real looks like that.
// Presenting changes anything but the vertex array, so everything is unknown afterwards.
static struct {
    uint32_t view[7], scissor[5], depth[3], cull, fill, bias[4], blend[9], mask[4], stencil[13], srgb, clip, program;      // raster part
    uint64_t targets[5];
    struct { uint32_t name, sampler, key[16]; } unit[32];       // the raster part ends here
    struct { uint32_t buffer, type, stride, divisor; uint64_t at; } attr[16];
    uint32_t indices;
} G;
static void forget_raster(void) { memset(&G, 0xff, offsetof(__typeof__(G), unit)); }        // after clearing and copying
static void forget_all(void) { memset(&G, 0xff, sizeof G); }
static int same(void *old, const void *now, int bytes) { if (!memcmp(old, now, bytes)) return 1; memcpy(old, now, bytes); return 0; }
#define SAME(field, ...) same(&G.field, (uint32_t[]){__VA_ARGS__}, sizeof G.field)
static void unuse(Obj *o);
static void free_obj(Obj *o)
{
    host_lock();
    objects[o->index] = NULL;
    host_unlock();
    if (o->subs) {
        int n = o->levels * (o->kind == 3 ? 6 : 1);
        for (int i = 0; i < n; i++) if (o->subs[i]) {
            host_lock(); objects[o->subs[i]->index] = NULL; host_unlock();
            gm_free(o->subs[i]->addr);
            free(o->subs[i]);
        }
        free(o->subs);
        o->subs = NULL;
    }
    gm_free(o->addr);
    if (o->sys) gm_free(o->sys);
    o->sys = 0;
    free(o->rows);
    free(o->mask);
    if (o->state) { for (int i = 0; i < OBJECTS; i++) unuse(((Obj **)o->state)[i]); free(o->state); }
    o->rows = NULL; o->mask = NULL; o->state = NULL;
    if (o->type == T_QUERY && o->running == 1) __atomic_fetch_sub(&counting, 1, __ATOMIC_RELAXED);
    host_lock();
    int wait = o->gl && graves < 4096;
    if (wait) grave[graves++] = o;
    host_unlock();
    if (!wait) free(o);
}
// The game may release objects on any thread. This lock is only held for a moment; host_lock may be taken inside it.
static char ref_lock;
static void refs_lock(void) { while (__atomic_test_and_set(&ref_lock, __ATOMIC_ACQUIRE)) host_yield(); }
static void refs_unlock(void) { __atomic_clear(&ref_lock, __ATOMIC_RELEASE); }
// An object lives while the game (refs) or something native (bound) holds it; a living surface holds its texture.
static void gone(Obj *o) { if (o->refs || o->bound) return; if (o->tex) unuse(o->tex); else free_obj(o); }
static void use(Obj *o) { if (!o->refs && !o->bound && o->tex) use(o->tex); o->bound++; }
static void unuse(Obj *o) { if (o) { o->bound--; gone(o); } }
static void set_ref(Obj **slot, Obj *o)
{
    if (*slot == o) return;
    refs_lock();
    if (o) use(o);
    Obj *old = *slot;
    *slot = o;
    unuse(old);
    refs_unlock();
}
#define SET_OBJECT(slot, o) do { Obj **s_ = (slot); set_ref(s_, o); TOUCH(s_, sizeof *s_); } while (0)
static uint32_t add_ref(Obj *o) { refs_lock(); if (!o->refs && !o->bound && o->tex) use(o->tex); o->refs++; refs_unlock(); return o->addr; }
static int release(Obj *o)
{
    refs_lock();
    int r = o->refs ? --o->refs : -1;
    if (!r) gone(o);
    refs_unlock();
    return r < 0 ? 0 : r;
}
N(AddRef) { Obj *o = THIS; add_ref(o); STD_RET(1, o->refs); }
N(Release) { Obj *o = THIS; if (!o) rt_stop(c, "Release of a dead Direct3D object %x", ARG(0)); STD_RET(1, release(o)); }
N(QueryInterface) { if (ARG(2)) wr32(c->mem, ARG(2), 0); STD_RET(3, NOINTERFACE); }
N(GetDevice) { wr32(c->mem, ARG(1), add_ref(D.self)); STD_RET(2, OK); }

// ---------------------------------------------------------------- formats
typedef struct { int fmt, bytes, block; uint32_t internal, srgb, format, type; int swizzle; } Format;
enum { SW_NONE, SW_RGB1, SW_L, SW_LA, SW_A, SW_R111, SW_RG11 };
#define CC(a, b, d, e) ((a) | (b) << 8 | (d) << 16 | (e) << 24)
static const Format formats[] = {
    {21, 4, 1, GL_RGBA8, GL_SRGB8_ALPHA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, SW_NONE}, {22, 4, 1, GL_RGBA8, GL_SRGB8_ALPHA8, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, SW_RGB1},
    {32, 4, 1, GL_RGBA8, GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV, SW_NONE}, {33, 4, 1, GL_RGBA8, GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV, SW_RGB1},
    {23, 2, 1, GL_RGB565, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, SW_NONE}, {24, 2, 1, GL_RGB5_A1, 0, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, SW_RGB1},
    {25, 2, 1, GL_RGB5_A1, 0, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, SW_NONE}, {26, 2, 1, GL_RGBA4, 0, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, SW_NONE},
    {28, 1, 1, GL_R8, 0, GL_RED, GL_UNSIGNED_BYTE, SW_A}, {50, 1, 1, GL_R8, 0, GL_RED, GL_UNSIGNED_BYTE, SW_L}, {51, 2, 1, GL_RG8, 0, GL_RG, GL_UNSIGNED_BYTE, SW_LA},
    {81, 2, 1, GL_R16, 0, GL_RED, GL_UNSIGNED_SHORT, SW_L},
    {31, 4, 1, GL_RGB10_A2, 0, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, SW_NONE}, {35, 4, 1, GL_RGB10_A2, 0, GL_BGRA, GL_UNSIGNED_INT_2_10_10_10_REV, SW_NONE},
    {34, 4, 1, GL_RG16, 0, GL_RG, GL_UNSIGNED_SHORT, SW_RG11}, {36, 8, 1, GL_RGBA16, 0, GL_RGBA, GL_UNSIGNED_SHORT, SW_NONE},
    {60, 2, 1, GL_RG8_SNORM, 0, GL_RG, GL_BYTE, SW_RG11}, {63, 4, 1, GL_RGBA8_SNORM, 0, GL_RGBA, GL_BYTE, SW_NONE},
    {111, 2, 1, GL_R16F, 0, GL_RED, GL_HALF_FLOAT, SW_R111}, {112, 4, 1, GL_RG16F, 0, GL_RG, GL_HALF_FLOAT, SW_RG11}, {113, 8, 1, GL_RGBA16F, 0, GL_RGBA, GL_HALF_FLOAT, SW_NONE},
    {114, 4, 1, GL_R32F, 0, GL_RED, GL_FLOAT, SW_R111}, {115, 8, 1, GL_RG32F, 0, GL_RG, GL_FLOAT, SW_RG11}, {116, 16, 1, GL_RGBA32F, 0, GL_RGBA, GL_FLOAT, SW_NONE},
    {CC('D', 'X', 'T', '1'), 8, 4, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT, 0, 0, SW_NONE},
    {CC('D', 'X', 'T', '3'), 16, 4, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT, 0, 0, SW_NONE},
    {CC('D', 'X', 'T', '5'), 16, 4, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT, 0, 0, SW_NONE},
    {CC('D', 'X', 'T', '2'), 16, 4, GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT, 0, 0, SW_NONE},
    {CC('D', 'X', 'T', '4'), 16, 4, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT, 0, 0, SW_NONE},
    {80, 2, 1, GL_DEPTH_COMPONENT16, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, SW_NONE}, {75, 4, 1, GL_DEPTH24_STENCIL8, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, SW_NONE},
    {77, 4, 1, GL_DEPTH24_STENCIL8, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, SW_NONE}, {0, 0, 0, 0, 0, 0, 0, 0}};
static const Format *format(int f) { const Format *p = formats; while (p->fmt && p->fmt != f) p++; return p->fmt ? p : NULL; }
static int is_depth(int f) { return f == 80 || f == 75 || f == 77; }
static int can_render(int f) { return f == 21 || f == 22 || f == 23 || f == 31 || f == 34 || f == 36 || (f >= 111 && f <= 116); }
static int has_srgb(int f) { return format(f) && !is_depth(f) && (format(f)->srgb || (f >= 23 && f <= 26) || f == 50 || f == 51); }

// ---------------------------------------------------------------- caps
static uint32_t caps(Cpu *c, uint32_t p)
{
    uint32_t v[76] = {1, 0, 0x20000, 0x60020000, 0x320, 0x8000000f, 1, 0x1bbef0, 0x2fcef2, 0x7732191, 0xff, 0x3fff, 0x3fff, 0xff, 0x84208, 0x1ec05,
        0x7030700, 0x7030700, 0x3030300, 0x3f, 0x3f, 0x1f, 8192, 8192, 2048, 8192, 8192, 16, 0x501502f9, 0xccbebc20, 0xccbebc20, 0x4cbebc20, 0x4cbebc20, 0,
        0x1ff, 0x100008, 0x3feffff, 8, 8, 0x13b, 8, 6, 4, 0, 0x46000000, 0xffffff, 0xffffff, 16, 255, 0xfffe0300, 256, 0xffff0300, 0x477fe000,
        0x51, 0, 0, 0, 0, 1, 0x30f, 4, 0x3000300, 1, 24, 32, 4, 0x1f, 24, 32, 4, 512, 0x1000100, 65535, 65535, 4096, 4096};
    memcpy(PTR(p), v, sizeof v);
    return OK;
}
static void mode(Cpu *c, uint32_t p) { uint32_t v[4] = {SCREEN_W, SCREEN_H, 60, 22}; memcpy(PTR(p), v, 16); }

N(GetAdapterCount) { STD_RET(1, 1); }
N(GetAdapterIdentifier)
{
    uint32_t p = ARG(3);
    memset(PTR(p), 0, 1100);
    strcpy(PTR(p), "nv4_disp.dll");
    strcpy(PTR(p + 512), "NVIDIA GeForce 8800 GT");
    strcpy(PTR(p + 1024), "\\\\.\\DISPLAY1");
    uint32_t v[11] = {0x000e2b33, 0x0008000f, 0x10de, 0x0611, 0x24011458, 0xa2, 0xd7b71e3e, 0x11cf4551, 0x79d1a4a5, 0x3524c1c2, 1};
    memcpy(PTR(p + 1056), v, 44);
    STD_RET(4, OK);
}
N(GetAdapterModeCount) { STD_RET(3, ARG(2) == 22 || ARG(2) == 21 ? 1 : 0); }
N(EnumAdapterModes) { if (ARG(3)) STD_RET(5, INVALIDCALL); mode(c, ARG(4)); wr32(c->mem, ARG(4) + 12, ARG(2)); STD_RET(5, OK); }
N(GetAdapterDisplayMode) { mode(c, ARG(2)); STD_RET(3, OK); }
N(CheckDeviceType) { int b = ARG(4); STD_RET(6, ARG(3) == 22 && (b == 21 || b == 22 || b == 0) ? OK : NOTAVAILABLE); }
N(CheckDeviceFormat)
{   // adapter, type, adapter format, usage, resource type, format
    uint32_t usage = ARG(4), kind = ARG(5), f = ARG(6);     // kind: 1 surface, 2 volume, 3 texture, 4 volume texture, 5 cube texture, 6 and 7 buffers
    int packed = format(f) && format(f)->block > 1, ok = format(f) && f != 32 && f != 33;
    if (f == 101 || f == 102) ok = kind == 7;
    else if (is_depth(f)) ok = kind == 1 && usage & USAGE_DEPTH;   // depth textures are not offered
    else if (usage & USAGE_DEPTH) ok = 0;
    if (kind == 1 && !(usage & ~0xffu) && (packed || f == 28 || f == 50 || f == 51 || f == 81 || f == 60 || f == 63)) ok = 0;
    if (kind == 4 && (f == 60 || f == 63 || usage & USAGE_RT)) ok = 0;
    if (kind == 5 && f == 60) ok = 0;
    if (usage & USAGE_RT && !can_render(f)) ok = 0;
    if (usage & 0x4000) ok = 0;                     // displacement maps
    if (usage & 0x8000 && f != 60) ok = 0;          // bump maps
    if (usage & 0x10000 && !has_srgb(f)) ok = 0;
    if (usage & 0x20000 && (f == 60 || f == 63)) ok = 0;
    if (usage & 0x40000 && f != 21 && f != 22) ok = 0;             // write sRGB
    if (usage & 0x100000 && f != 21 && !(f >= 111 && f <= 116)) ok = 0;       // vertex textures
    STD_RET(7, ok ? OK : NOTAVAILABLE);
}
N(CheckDeviceMultiSampleType) { if (ARG(6)) wr32(c->mem, ARG(6), 1); STD_RET(7, ARG(5) <= 1 ? OK : NOTAVAILABLE); }
N(CheckDepthStencilMatch) { STD_RET(6, is_depth(ARG(5)) ? OK : NOTAVAILABLE); }
N(CheckDeviceFormatConversion) { STD_RET(5, OK); }
N(GetDeviceCaps) { STD_RET(4, caps(c, ARG(3))); }
N(GetAdapterMonitor) { STD_RET(2, 0x40010); }

// ---------------------------------------------------------------- textures and surfaces
#undef max
#undef min
static int max(int a, int b) { return a > b ? a : b; }
static int min(int a, int b) { return a < b ? a : b; }
static Obj *new_texture(int kind, int w, int h, int d, int levels, int usage, int f, int pool)
{
    const Format *fm = format(f);
    if (!fm || w < 1 || h < 1 || d < 1 || w > 8192 || h > 8192) { logf_("d3d9: cannot create %dx%dx%d format %x", w, h, d, f); return NULL; }
    int full = 1;
    while (max(max(w, h), kind == 4 ? d : 1) >> full) full++;
    if (levels < 1 || levels > full) levels = full;
    if (usage & USAGE_AUTOGEN) levels = full;
    Obj *o = new_obj(T_TEXTURE, kind == 2 ? vt_texture : kind == 3 ? vt_cube : vt_volumetex);
    o->kind = kind; o->w = w; o->h = h; o->d = d; o->levels = levels; o->usage = usage; o->fmt = f; o->pool = pool;
    uint32_t at = 0;
    for (int i = 0; i < levels; i++) {
        Level *l = &o->level[i];
        l->w = max(1, w >> i); l->h = max(1, h >> i); l->d = kind == 4 ? max(1, d >> i) : 1;
        l->pitch = (l->w + fm->block - 1) / fm->block * fm->bytes;
        if (fm->block == 1) l->pitch = (l->pitch + 3) & ~3;
        l->slice = l->pitch * ((l->h + fm->block - 1) / fm->block);
        l->size = l->slice * l->d;
        l->offset = at;
        at += (l->size + 15) & ~15;
    }
    o->layer_size = at;
    o->sys_size = at * (kind == 3 ? 6 : 1);
    o->subs = calloc(levels * (kind == 3 ? 6 : 1), sizeof *o->subs);
    o->rows = calloc(levels * (kind == 3 ? 6 : 1), sizeof *o->rows);
    return o;
}
static void changed(Obj *t, int face, int lv, int lo, int hi)      // rows lo to hi of the guest copy have to be uploaded
{
    struct Rows *r = &t->rows[face * t->levels + lv];
    host_lock();
    if (!(t->dirty[face] >> lv & 1)) { r->lo = lo; r->hi = hi; }
    else { r->lo = r->lo < lo ? r->lo : lo; r->hi = r->hi > hi ? r->hi : hi; }
    t->dirty[face] |= 1u << lv;
    host_unlock();
}
static int need_sys(Obj *t) { if (!t->sys) { t->sys = gm_alloc_aligned(t->sys_size, 16); if (t->sys) memset(g_mem + t->sys, 0, t->sys_size); } return t->sys != 0; }
static Obj *surface_of(Obj *t, int face, int lv)
{
    Obj **p = &t->subs[face * t->levels + lv];
    refs_lock();
    if (!*p) {
        Obj *s = new_obj(t->kind == 4 ? T_VOLUME : T_SURFACE, t->kind == 4 ? vt_volume : vt_surface);
        s->refs = 0;
        s->tex = t; s->face = face; s->lv = lv; s->fmt = t->fmt; s->usage = t->usage; s->pool = t->pool;
        s->w = t->level[lv].w; s->h = t->level[lv].h; s->d = t->level[lv].d;
        *p = s;
    }
    refs_unlock();
    return *p;
}
// a surface created on its own is level 0 of a hidden texture that lives as long as the surface
static Obj *new_surface(int w, int h, int f, int usage, int pool)
{
    Obj *t = new_texture(2, w, h, 1, 1, usage, f, pool);
    if (!t) return NULL;
    Obj *s = surface_of(t, 0, 0);
    add_ref(s);
    t->refs = 0;
    return s;
}
static void read_back(Obj *t, int face, int lv);
static int lock_level(Obj *t, int face, int lv, const int32_t *box, int flags, uint32_t *bits, uint32_t *pitch, uint32_t *slice)
{   // box: left, top, right, bottom, front, back or NULL. The rows are uploaded after the unlock.
    if (lv < 0 || lv >= t->levels || !need_sys(t)) return 0;
    if (t->stale && !(flags & 0x2000)) read_back(t, face, lv);
    const Format *f = format(t->fmt);
    Level *l = &t->level[lv];
    uint32_t at = t->sys + face * t->layer_size + l->offset;
    if (box) at += box[4] * l->slice + box[1] / f->block * l->pitch + box[0] / f->block * f->bytes;
    *bits = at; *pitch = l->pitch; *slice = l->slice;
    struct Rows *r = &t->rows[face * t->levels + lv];
    r->held_lo = r->held_hi = 0;
    if (!(flags & 0x10)) { r->held_lo = box ? box[1] : 0; r->held_hi = box ? min(max(box[3], 0), l->h) : l->h; }
    return 1;
}
static void unlocked(Obj *t, int face, int lv)
{
    if (lv < 0 || lv >= t->levels) return;
    struct Rows *r = &t->rows[face * t->levels + lv];
    if (r->held_hi > r->held_lo) changed(t, face, lv, r->held_lo, r->held_hi);
    r->held_lo = r->held_hi = 0;
}
static uint32_t lock2(Cpu *c, Obj *t, int face, int lv, uint32_t out, uint32_t rect, uint32_t flags)
{
    int32_t box[6] = {0};
    uint32_t bits, pitch, slice;
    if (rect) memcpy(box, PTR(rect), 16);
    if (!lock_level(t, face, lv, rect ? box : NULL, flags, &bits, &pitch, &slice)) return INVALIDCALL;
    wr32(c->mem, out, pitch); wr32(c->mem, out + 4, bits);
    return OK;
}
static uint32_t lock3(Cpu *c, Obj *t, int lv, uint32_t out, uint32_t boxp, uint32_t flags)
{
    int32_t box[6];
    uint32_t bits, pitch, slice;
    if (boxp) memcpy(box, PTR(boxp), 24);
    if (!lock_level(t, 0, lv, boxp ? box : NULL, flags, &bits, &pitch, &slice)) return INVALIDCALL;
    wr32(c->mem, out, pitch); wr32(c->mem, out + 4, slice); wr32(c->mem, out + 8, bits);
    return OK;
}

#define OUT(slot, o) do { Obj *o_ = (o); wr32(c->mem, slot, o_ ? o_->addr : 0); r = o_ ? OK : INVALIDCALL; } while (0)
N(CreateTexture) { uint32_t r; OUT(ARG(7), new_texture(2, ARG(1), ARG(2), 1, ARG(3), ARG(4), ARG(5), ARG(6))); STD_RET(9, r); }
N(CreateVolumeTexture) { uint32_t r; OUT(ARG(8), new_texture(4, ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), ARG(6), ARG(7))); STD_RET(10, r); }
N(CreateCubeTexture) { uint32_t r; OUT(ARG(6), new_texture(3, ARG(1), ARG(1), 1, ARG(2), ARG(3), ARG(4), ARG(5))); STD_RET(8, r); }
N(CreateRenderTarget) { uint32_t r; OUT(ARG(7), new_surface(ARG(1), ARG(2), ARG(3), USAGE_RT, 0)); STD_RET(9, r); }
N(CreateDepthStencilSurface) { uint32_t r; OUT(ARG(7), new_surface(ARG(1), ARG(2), ARG(3), USAGE_DEPTH, 0)); STD_RET(9, r); }
N(CreateOffscreenPlainSurface) { uint32_t r; OUT(ARG(5), new_surface(ARG(1), ARG(2), ARG(3), 0, ARG(4))); STD_RET(7, r); }

N(ret_ok1) { STD_RET(1, OK); }
N(ret_ok2) { STD_RET(2, OK); }
N(ret_ok3) { STD_RET(3, OK); }
N(ret_float0) { FPUSH(0.0); c->esp += 8; }
N(ret_ok5) { STD_RET(5, OK); }
N(ret_zero1) { STD_RET(1, 0); }
N(res_type) { Obj *o = THIS; STD_RET(1, o->type == T_VB ? 6 : o->type == T_IB ? 7 : o->type == T_SURFACE ? 1 : o->type == T_VOLUME ? 2 : o->kind == 2 ? 3 : o->kind == 4 ? 4 : 5); }
N(tex_levels) { STD_RET(1, THIS->usage & USAGE_AUTOGEN ? 1 : THIS->levels); }
N(tex_genmips) { THIS->drawn = 1; STD_RET(1, 0); }
N(tex_set_lod) { Obj *t = THIS; uint32_t old = t->lod; if (t->pool == 1) t->lod = min(ARG(1), t->levels - 1); else old = 0; STD_RET(2, old); }
N(tex_get_lod) { STD_RET(1, THIS->lod); }
static void put_desc(Cpu *c, uint32_t p, Obj *t, int lv, int volume)
{
    uint32_t v[8] = {t->fmt, volume ? 2 : 1, t->usage, t->pool, 0, 0, t->level[lv].w, t->level[lv].h};
    if (volume) { v[4] = v[6]; v[5] = v[7]; v[6] = t->level[lv].d; }
    memcpy(PTR(p), v, volume ? 28 : 32);
}
N(tex_desc) { Obj *t = THIS; if ((int)ARG(1) >= t->levels) STD_RET(3, INVALIDCALL); put_desc(c, ARG(2), t, ARG(1), t->kind == 4); STD_RET(3, OK); }
N(tex_surface) { Obj *t = THIS; if ((int)ARG(1) >= t->levels) STD_RET(3, INVALIDCALL); wr32(c->mem, ARG(2), add_ref(surface_of(t, 0, ARG(1)))); STD_RET(3, OK); }
N(tex_lock) { STD_RET(5, lock2(c, THIS, 0, ARG(1), ARG(2), ARG(3), ARG(4))); }
N(tex_unlock) { unlocked(THIS, 0, ARG(1)); STD_RET(2, OK); }
N(cube_surface) { Obj *t = THIS; if ((int)ARG(2) >= t->levels) STD_RET(4, INVALIDCALL); wr32(c->mem, ARG(3), add_ref(surface_of(t, ARG(1), ARG(2)))); STD_RET(4, OK); }
N(cube_lock) { STD_RET(6, lock2(c, THIS, ARG(1), ARG(2), ARG(3), ARG(4), ARG(5))); }
N(cube_unlock) { unlocked(THIS, ARG(1), ARG(2)); STD_RET(3, OK); }
N(voltex_lock) { STD_RET(5, lock3(c, THIS, ARG(1), ARG(2), ARG(3), ARG(4))); }
N(surf_container) { Obj *s = THIS; if (!s->tex->refs) { wr32(c->mem, ARG(2), 0); STD_RET(3, NOINTERFACE); } wr32(c->mem, ARG(2), add_ref(s->tex)); STD_RET(3, OK); }
N(surf_desc) { Obj *s = THIS; put_desc(c, ARG(1), s->tex, s->lv, s->type == T_VOLUME); STD_RET(2, OK); }
N(surf_lock) { Obj *s = THIS; STD_RET(4, lock2(c, s->tex, s->face, s->lv, ARG(1), ARG(2), ARG(3))); }
N(surf_unlock) { Obj *s = THIS; unlocked(s->tex, s->face, s->lv); STD_RET(1, OK); }
N(vol_lock) { Obj *s = THIS; STD_RET(4, lock3(c, s->tex, s->lv, ARG(1), ARG(2), ARG(3))); }

// ---------------------------------------------------------------- buffers
static Obj *new_buffer(int type, uint32_t size, int usage, int f, int pool)
{
    Obj *o = new_obj(type, vt_buffer);
    o->size = size; o->usage = usage; o->fmt = f; o->pool = pool;
    o->sys = gm_alloc_aligned(size + 64, 64);
    if (!o->sys) return NULL;
    memset(g_mem + o->sys, 0, size);
    o->dirty_hi = size;
    return o;
}
N(CreateVertexBuffer) { uint32_t r; Obj *o = new_buffer(T_VB, ARG(1), ARG(2), 100, ARG(4)); if (o) o->fvf = ARG(3); OUT(ARG(5), o); STD_RET(7, r); }
N(CreateIndexBuffer) { uint32_t r; OUT(ARG(5), new_buffer(T_IB, ARG(1), ARG(2), ARG(3), ARG(4))); STD_RET(7, r); }
N(buf_lock)
{
    Obj *o = THIS;
    uint32_t at = ARG(1), n = ARG(2), flags = ARG(4);
    if (at > o->size) STD_RET(5, INVALIDCALL);
    if (!n || n > o->size - at) n = o->size - at;
    // f66fda passes the number of 16-bit indices as the size in bytes and then writes all of them. Drivers of the time
    // hand out the buffer itself, so the game never noticed; here everything written has to be uploaded.
    if (o->type == T_IB) n = min(2 * n, o->size - at);
    host_lock();
    if (!(flags & 0x10)) {
        if (flags & 0x2000) o->discard = 1;
        if (o->dirty_lo >= o->dirty_hi) { o->dirty_lo = at; o->dirty_hi = at + n; }
        else { if (at < o->dirty_lo) o->dirty_lo = at; if (at + n > o->dirty_hi) o->dirty_hi = at + n; }
    }
    o->running++;
    host_unlock();
    wr32(c->mem, ARG(3), o->sys + at);
    STD_RET(5, OK);
}
N(buf_unlock) { Obj *o = THIS; host_lock(); if (o->running) o->running--; host_unlock(); STD_RET(1, OK); }
N(buf_desc)
{
    Obj *o = THIS;
    uint32_t v[6] = {o->fmt, o->type == T_VB ? 6 : 7, o->usage, o->pool, o->size, o->fvf};
    memcpy(PTR(ARG(1)), v, o->type == T_VB ? 24 : 20);
    STD_RET(2, OK);
}
static void bind_indices(uint32_t name) { if (G.indices != name) { G.indices = name; glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, name); } }
static void sync_buffer(uint32_t target, Obj *o)
{
    if (!o->gl) { glGenBuffers(1, &o->gl); glBindBuffer(target, o->gl); glBufferData(target, o->size, NULL, o->usage & USAGE_DYNAMIC ? GL_STREAM_DRAW : GL_STATIC_DRAW); o->discard = 0; }
    else glBindBuffer(target, o->gl);
    if (o->dirty_lo >= o->dirty_hi) return;
    host_lock();
    uint32_t lo = o->dirty_lo, hi = o->dirty_hi, fresh = o->discard;
    if (!o->running) o->dirty_lo = o->dirty_hi = 0;
    o->discard = 0;
    host_unlock();
    if (fresh) glBufferData(target, o->size, NULL, GL_STREAM_DRAW);
    glBufferSubData(target, lo, hi - lo, g_mem + o->sys + lo);
}

// ---------------------------------------------------------------- declarations and shaders
static const uint8_t type_size[17] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};
N(CreateVertexDeclaration)
{
    Obj *o = new_obj(T_DECL, vt_decl);
    uint32_t p = ARG(1);
    for (; o->n_el < 64 && rd16(c->mem, p) != 0xff; p += 8) memcpy(&o->el[o->n_el++], PTR(p), 8);
    wr32(c->mem, ARG(2), o->addr);
    STD_RET(3, OK);
}
N(decl_get)
{
    Obj *o = THIS;
    if (ARG(1)) { memcpy(PTR(ARG(1)), o->el, 8 * o->n_el); uint32_t e[2] = {0xff, 17}; memcpy(PTR(ARG(1) + 8 * o->n_el), e, 8); }
    wr32(c->mem, ARG(2), o->n_el + 1);
    STD_RET(3, OK);
}
static Obj *fvf_decl(uint32_t fvf)
{
    static Obj *cache[64];
    int k = 0;
    for (; k < 64 && cache[k]; k++) if (cache[k]->fvf == fvf) return cache[k];
    Obj *o = new_obj(T_DECL, vt_decl);
    int at = 0, n = 0, pos = fvf & 0x400e, blend = pos >= 6 && pos <= 14 && !(fvf & 0x4000) ? (pos - 4) / 2 : 0;
#define ADD_EL(t, u, i) do { o->el[n].offset = at; o->el[n].type = t; o->el[n].usage = u; o->el[n++].index = i; at += type_size[t]; } while (0)
    if (pos == 4) ADD_EL(3, 9, 0); else if (pos == 0x4002) ADD_EL(3, 0, 0); else ADD_EL(2, 0, 0);
    if (blend) { int last = fvf & 0x1000; int w = blend - (last ? 1 : 0); if (w) ADD_EL(w - 1, 1, 0); if (last) ADD_EL(5, 2, 0); }
    if (fvf & 0x10) ADD_EL(2, 3, 0);
    if (fvf & 0x20) ADD_EL(0, 4, 0);
    if (fvf & 0x40) ADD_EL(4, 10, 0);
    if (fvf & 0x80) ADD_EL(4, 10, 1);
    for (uint32_t i = 0; i < (fvf >> 8 & 15); i++) { int s = fvf >> (16 + 2 * i) & 3; ADD_EL(s == 0 ? 1 : s == 1 ? 2 : s == 2 ? 3 : 0, 5, i); }
    o->n_el = n;
    o->fvf = fvf;
    if (k < 64) cache[k] = o;
    return o;
}
// Shaders with the same bytecode share one translation, so programs survive shaders being released and created again.
typedef struct Code { struct Code *next; uint32_t hash, *tokens; uint8_t types[16]; Shader sh; } Code;
static uint32_t shader_ids;
static uint32_t hash_of(const void *p, uint32_t words) { const uint32_t *w = p; uint32_t h = 2166136261u; while (words--) h = (h ^ *w++) * 16777619u; return h ^ h >> 15; }
static Code *shader_of(const uint32_t *tokens, const uint8_t *types)      // types: textures bound, for shader model 1
{
    static Code *table[4096];
    static const uint8_t none[16];
    Code *n = calloc(1, sizeof *n);
    sh_translate(tokens, 65536, types, &n->sh);
    n->hash = hash_of(tokens, n->sh.tokens);
    if (types) memcpy(n->types, types, 16);
    host_lock();
    Code **p = &table[n->hash % 4096];
    while (*p && ((*p)->hash != n->hash || (*p)->sh.tokens != n->sh.tokens || memcmp((*p)->types, types ? types : none, 16) || memcmp((*p)->tokens, tokens, 4 * n->sh.tokens))) p = &(*p)->next;
    if (*p) { free(n->sh.body); free(n); n = *p; }
    else {
        n->tokens = malloc(4 * n->sh.tokens);
        memcpy(n->tokens, tokens, 4 * n->sh.tokens);
        n->sh.id = ++shader_ids;
        *p = n;
    }
    host_unlock();
    return n;
}
static uint32_t new_shader(Cpu *c, int pixel)
{
    Obj *o = new_obj(pixel ? T_PS : T_VS, vt_shader);
    o->code = shader_of(PTR(ARG(1)), NULL);
    if (!o->code->sh.ok || o->code->sh.pixel != pixel) rt_stop(c, "shader not translated: %s", o->code->sh.error);
#ifdef D3D_DUMP                                    // keeps the game's shaders for tools/d3dtest.py
    char path[64];
    snprintf(path, sizeof path, "user/d3d_shaders/%08x.bin", o->code->hash);
    host_mkdir("user/d3d_shaders");
    int f = host_open(path, HF_WRITE | HF_CREATE | HF_TRUNC);
    if (f >= 0) { host_pwrite(f, o->code->tokens, 4 * o->code->sh.tokens, 0); host_close(f); }
#endif
    wr32(c->mem, ARG(2), o->addr);
    return OK;
}
N(CreateVertexShader) { STD_RET(3, new_shader(c, 0)); }
N(CreatePixelShader) { STD_RET(3, new_shader(c, 1)); }
N(shader_code)
{
    Obj *o = THIS;
    uint32_t n = 4 * o->code->sh.tokens;
    if (ARG(1)) memcpy(PTR(ARG(1)), o->code->tokens, n);
    wr32(c->mem, ARG(2), n);
    STD_RET(3, OK);
}

// ---------------------------------------------------------------- uploading
static void swizzle(uint32_t target, int k)
{
    static const int s[7][4] = {{GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA}, {GL_RED, GL_GREEN, GL_BLUE, GL_ONE}, {GL_RED, GL_RED, GL_RED, GL_ONE}, {GL_RED, GL_RED, GL_RED, GL_GREEN},
        {GL_ZERO, GL_ZERO, GL_ZERO, GL_RED}, {GL_RED, GL_ONE, GL_ONE, GL_ONE}, {GL_RED, GL_GREEN, GL_ONE, GL_ONE}};
    if (k) glTexParameteriv(target, GL_TEXTURE_SWIZZLE_RGBA, s[k]);
}
static uint32_t target_of(Obj *t) { return t->kind == 2 ? GL_TEXTURE_2D : t->kind == 3 ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_3D; }
static void forget_storage(Obj *t) { forget_framebuffers(t->gl); for (int i = 0; i < 32; i++) if (G.unit[i].name == t->gl) G.unit[i].name = ~0u; glDeleteTextures(1, &t->gl); t->gl = 0; }
static void widen(int f, const uint8_t *p, uint32_t *o, int n)      // a row of a small format as A8R8G8B8
{
    for (int i = 0; i < n; i++) {
        uint32_t v = f == 50 ? p[i] : p[2 * i] | p[2 * i + 1] << 8;
#define W(shift, bits) (((v >> (shift) & ((1u << (bits)) - 1)) * 255 + ((1u << (bits)) - 1) / 2) / ((1u << (bits)) - 1))
        o[i] = f == 23 ? 0xff000000 | W(11, 5) << 16 | W(5, 6) << 8 | W(0, 5) : f == 26 ? W(12, 4) << 24 | W(8, 4) << 16 | W(4, 4) << 8 | W(0, 4)
            : f == 50 ? 0xff000000 | v * 0x10101 : f == 51 ? v >> 8 << 24 | (v & 255) * 0x10101 : (f == 24 ? 0xffu : W(15, 1)) << 24 | W(10, 5) << 16 | W(5, 5) << 8 | W(0, 5);
    }
}
static int big_upload;                              // a screen-sized texture changed since the last picture
static void sync_texture(Obj *t)                    // creates and fills the OpenGL texture; leaves it bound to the active unit
{
    const Format *f = format(t->fmt);
    uint32_t target = target_of(t);
    if (!t->gl) {
        glGenTextures(1, &t->gl);
        glBindTexture(target, t->gl);
        uint32_t in = t->as_srgb ? GL_SRGB8_ALPHA8 : f->srgb ? f->srgb : f->internal;
        if (t->kind == 4) glTexStorage3D(target, t->levels, in, t->w, t->h, t->d);
        else glTexStorage2D(target, t->levels, in, t->w, t->h);
        if (!t->as_srgb) swizzle(target, f->swizzle);
    } else glBindTexture(target, t->gl);
    uint32_t any = 0;
    for (int face = 0; face < (t->kind == 3 ? 6 : 1); face++) {
        if (!__atomic_load_n(&t->dirty[face], __ATOMIC_ACQUIRE)) continue;
        struct Rows rows[MAX_LEVELS];
        host_lock();
        uint32_t m = t->dirty[face];
        t->dirty[face] = 0;
        memcpy(rows, t->rows + face * t->levels, t->levels * sizeof *rows);
        host_unlock();
        any |= m;
        for (int lv = 0; m >> lv; lv++) {
            if (!(m >> lv & 1) || !t->sys) continue;
            Level *l = &t->level[lv];
            int lo = rows[lv].lo / f->block, hi = (rows[lv].hi + f->block - 1) / f->block, y = lo * f->block, h = min(hi * f->block, l->h) - y;
            const uint8_t *p = g_mem + t->sys + face * t->layer_size + l->offset + (t->kind == 4 ? 0 : lo * l->pitch);
            uint32_t tt = t->kind == 3 ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : target;
            if (h <= 0) continue;
            if (t->kind != 3 && t->kind != 4 && f->block == 1 && l->w * h >= 640 * 360) big_upload = 1;
            if (t->as_srgb) {
                uint32_t *wide = malloc(4 * l->w * l->h);
                for (int z = 0; z < l->d; z++) {
                    for (int i = 0; i < l->h; i++) widen(t->fmt, g_mem + t->sys + face * t->layer_size + l->offset + z * l->slice + i * l->pitch, wide + i * l->w, l->w);
                    if (t->kind == 4) glTexSubImage3D(tt, lv, 0, 0, z, l->w, l->h, 1, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, wide);
                    else glTexSubImage2D(tt, lv, 0, 0, l->w, l->h, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, wide);
                }
                free(wide);
            } else if (f->block > 1) {
                if (t->kind == 4) glCompressedTexSubImage3D(tt, lv, 0, 0, 0, l->w, l->h, l->d, f->srgb, l->size, p);
                else glCompressedTexSubImage2D(tt, lv, 0, y, l->w, h, f->srgb, (hi - lo) * l->pitch, p);
            } else if (t->kind == 4) glTexSubImage3D(tt, lv, 0, 0, 0, l->w, l->h, l->d, f->format, f->type, p);
            else glTexSubImage2D(tt, lv, 0, y, l->w, h, f->format, f->type, p);
        }
    }
    if (t->usage & USAGE_AUTOGEN && (any || t->drawn)) glGenerateMipmap(target);
    t->drawn = 0;
}
static void sync_sampled(Obj *t, int srgb)          // the same for drawing with it
{
    static const uint8_t faces[5] = {0, 0, 1, 6, 1};
    if (srgb && !t->as_srgb && !format(t->fmt)->srgb && has_srgb(t->fmt)) {
        t->as_srgb = 1;
        if (t->gl) { forget_storage(t); for (int k = 0; k < faces[t->kind]; k++) for (int i = 0; i < t->levels; i++) changed(t, k, i, 0, t->level[i].h); }
    }
    sync_texture(t);
    if (t->lod != t->gl_lod) { t->gl_lod = t->lod; glTexParameteri(target_of(t), GL_TEXTURE_BASE_LEVEL, t->lod); }
}

// ---------------------------------------------------------------- framebuffers
static struct { uint32_t gl; uint64_t key[5]; uint32_t tex[5]; } fbs[256];
static int fb_next;
static uint64_t fb_key(Obj *s) { return s ? (uint64_t)s->tex->gl << 16 | s->face << 8 | s->lv | 1ull << 63 : 0; }
static void attach(uint32_t point, Obj *s)
{
    if (!s) glFramebufferTexture2D(GL_FRAMEBUFFER, point, GL_TEXTURE_2D, 0, 0);
    else if (s->tex->kind == 4) glFramebufferTextureLayer(GL_FRAMEBUFFER, point, s->tex->gl, s->lv, s->face);
    else glFramebufferTexture2D(GL_FRAMEBUFFER, point, s->tex->kind == 3 ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + s->face : GL_TEXTURE_2D, s->tex->gl, s->lv);
}
static uint32_t framebuffer(Obj *rt[4], Obj *depth)  // bound to GL_FRAMEBUFFER on return; the result is 0 when it was already
{
    uint64_t key[5];
    for (int i = 0; i < 5; i++) {
        Obj *s = i < 4 ? rt[i] : depth;
        if (s && (!s->tex->gl || s->tex->dirty[s->face])) { glActiveTexture(GL_TEXTURE0 + 31); sync_texture(s->tex); }
        key[i] = fb_key(s);
    }
    if (same(G.targets, key, sizeof key)) return 0;
    for (int i = 0; i < 256 && fbs[i].gl; i++) if (!memcmp(fbs[i].key, key, sizeof key)) { glBindFramebuffer(GL_FRAMEBUFFER, fbs[i].gl); return fbs[i].gl; }
    int k = fb_next++ % 256;
    if (fbs[k].gl) glDeleteFramebuffers(1, &fbs[k].gl);
    memcpy(fbs[k].key, key, sizeof key);
    glGenFramebuffers(1, &fbs[k].gl);
    glBindFramebuffer(GL_FRAMEBUFFER, fbs[k].gl);
    uint32_t bufs[4];
    for (int i = 0; i < 4; i++) { if (rt[i]) attach(GL_COLOR_ATTACHMENT0 + i, rt[i]); bufs[i] = rt[i] ? GL_COLOR_ATTACHMENT0 + i : GL_NONE; fbs[k].tex[i] = rt[i] ? rt[i]->tex->gl : 0; }
    if (depth) attach(depth->fmt == 80 ? GL_DEPTH_ATTACHMENT : GL_DEPTH_STENCIL_ATTACHMENT, depth);
    fbs[k].tex[4] = depth ? depth->tex->gl : 0;
    glDrawBuffers(4, bufs);
    glReadBuffer(rt[0] ? GL_COLOR_ATTACHMENT0 : GL_NONE);
    uint32_t st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) logf_("d3d9: framebuffer incomplete %x (colour %dx%d format %x, depth %dx%d)", st, rt[0] ? rt[0]->w : 0, rt[0] ? rt[0]->h : 0, rt[0] ? rt[0]->fmt : 0, depth ? depth->w : 0, depth ? depth->h : 0);
    return fbs[k].gl;
}
static void forget_framebuffers(uint32_t gl)
{
    memset(G.targets, 0xff, sizeof G.targets);
    for (int i = 0; i < 256; i++) for (int k = 0; k < 5; k++)
        if (fbs[i].gl && fbs[i].tex[k] == gl) memset(fbs[i].key, 0xff, sizeof fbs[i].key);      // never matches again; reused later
}
static uint32_t single(Obj *s) { forget_raster(); Obj *rt[4] = {is_depth(s->fmt) ? NULL : s}; return framebuffer(rt, is_depth(s->fmt) ? s : NULL); }
static void read_back(Obj *t, int face, int lv)      // OpenGL texture to its guest copy
{
    const Format *f = format(t->fmt);
    if (!t->gl || !need_sys(t) || f->block > 1) return;
    if (t->levels == 1 && t->kind == 2) t->stale = 0;
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    single(surface_of(t, face, lv));
    glReadPixels(0, 0, t->level[lv].w, t->level[lv].h, f->format, f->type, g_mem + t->sys + face * t->layer_size + t->level[lv].offset);
}
static void bury(void)
{
    if (!graves) return;
    host_lock();
    int n = graves;
    Obj *list[256];
    if (n > 256) n = 256;
    memcpy(list, grave + graves - n, n * sizeof *list);
    graves -= n;
    host_unlock();
    for (int i = 0; i < n; i++) {
        Obj *o = list[i];
        if (o->type == T_TEXTURE) forget_storage(o);
        else {
            for (int k = 0; k < 16; k++) if (G.attr[k].buffer == o->gl) G.attr[k].buffer = ~0u;
            if (G.indices == o->gl) G.indices = ~0u;
            glDeleteBuffers(1, &o->gl);
        }
        free(o);
    }
}

// ---------------------------------------------------------------- programs
typedef struct { uint32_t vs, ps; uint32_t variant; uint32_t gl; } Program;
static Program programs[32768];
static uint32_t compile(uint32_t kind, char *text)
{
    uint32_t s = glCreateShader(kind);
    int ok = 0;
    const char *p = text;
    glShaderSource(s, 1, &p, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[900];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        logf_("d3d9: GLSL error: %s", log);
        for (char *l = text; l && *l;) { char *e = strchr(l, '\n'); if (e) *e = 0; logf_("  | %s", l); l = e ? e + 1 : NULL; }
        host_exit(10);
    }
    free(text);
    return s;
}
static uint32_t program(const Shader *vs, const Shader *ps, uint32_t variant)
{
    enum { N = sizeof programs / sizeof *programs };
    static uint32_t used;
    uint32_t h = (vs->id * 2654435761u ^ ps->id * 40503u ^ variant * 97) % N;
    for (; programs[h].gl; h = (h + 1) % N) if (programs[h].vs == vs->id && programs[h].ps == ps->id && programs[h].variant == variant) return programs[h].gl;
    if (++used > N - 100) { host_log("STOP: too many shader programs"); host_exit(10); }
    uint32_t link = ps->inputs;
    if (variant & V_SPRITE) link &= ~0xffu;
    if (variant & V_FOG_MASK) link |= 1u << SEM_FOG;
    char *vt = sh_source(vs, link, variant), *pt = sh_source(ps, 0, variant);
    uint64_t key = pc_hash(pc_hash(1, vt, strlen(vt)), pt, strlen(pt));      // the text covers bytecode, variant, texture types and any change to shader.c
    uint32_t p = pc_load(key);
    if (p) { free(vt); free(pt); }
    else {
        int ok = 0;
        uint32_t a = compile(GL_VERTEX_SHADER, vt), b = compile(GL_FRAGMENT_SHADER, pt);
        p = glCreateProgram();
        glProgramParameteri(p, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, 1);
        glAttachShader(p, a); glAttachShader(p, b);
        glLinkProgram(p);
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { char log[900]; glGetProgramInfoLog(p, sizeof log, NULL, log); logf_("d3d9: link error: %s", log); host_exit(10); }
        glDeleteShader(a); glDeleteShader(b);
        pc_save(key, p);
    }
    programs[h] = (Program){vs->id, ps->id, variant, p};
    return p;
}

// ---------------------------------------------------------------- state to OpenGL
#define RS(n) D.s.rs[n]
static void on(uint32_t cap, int v) { if (v) glEnable(cap); else glDisable(cap); }
static uint32_t cmp_func(uint32_t v) { return GL_NEVER + ((v - 1) & 7); }
static uint32_t blend(uint32_t v)
{
    static const uint16_t t[16] = {GL_ONE, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA,
        GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR};
    return t[v & 15];
}
static uint32_t blend_op(uint32_t v) { static const uint16_t t[6] = {GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX}; return t[v < 6 ? v : 1]; }
static uint32_t stencil_op(uint32_t v) { static const uint16_t t[9] = {GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP}; return t[v < 9 ? v : 1]; }
static void color4(uint32_t v, float *o) { o[0] = (v >> 16 & 255) / 255.f; o[1] = (v >> 8 & 255) / 255.f; o[2] = (v & 255) / 255.f; o[3] = (v >> 24) / 255.f; }

static uint32_t sampler(const uint32_t *ss, int mips, int swz)
{
    static struct { uint32_t key[9], gl; } cache[512];
    static int n;
    uint32_t key[9] = {ss[1], ss[2], ss[3], ss[4], ss[5] | ss[6] << 4 | (mips ? ss[7] : 0) << 8 | ss[10] << 12 | (ss[11] & 1) << 20 | swz << 21, ss[8], ss[9], 0, 0};
    for (int i = 0; i < n; i++) if (!memcmp(cache[i].key, key, sizeof key)) return cache[i].gl;
    static const uint16_t wrap[6] = {GL_REPEAT, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_BORDER, GL_MIRROR_CLAMP_TO_EDGE};
    uint32_t s;
    glGenSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, wrap[ss[1] < 6 ? ss[1] : 1]);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, wrap[ss[2] < 6 ? ss[2] : 1]);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_R, wrap[ss[3] < 6 ? ss[3] : 1]);
    int mip = mips ? ss[7] : 0, lin = ss[6] >= 2;
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, ss[5] >= 2 ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, mip == 0 ? (lin ? GL_LINEAR : GL_NEAREST) : mip == 1 ? (lin ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST) : lin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR);
    if (ss[6] == 3 && ss[10] > 1) glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY_EXT, ss[10] > 16 ? 16 : ss[10]);
    glSamplerParameterf(s, GL_TEXTURE_LOD_BIAS, as_float(ss[8]));
    glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, ss[9]);
    float border[4];
    color4(ss[4], border);
    if (swz == SW_A) border[0] = border[3];
    if (swz == SW_LA) border[1] = border[3];
    glSamplerParameterfv(s, GL_TEXTURE_BORDER_COLOR, border);
    glSamplerParameteri(s, GL_TEXTURE_SRGB_DECODE_EXT, ss[11] & 1 ? GL_DECODE_EXT : GL_SKIP_DECODE_EXT);
    if (n < 512) { memcpy(cache[n].key, key, sizeof key); cache[n++].gl = s; }
    return s;
}

// ---- fixed-function processing: a shader for each combination of states, with its own constants
static const float *mat(int i) { return D.s.transform[i]; }
static void times(const float *a, const float *b, float *o)        // row vectors, like Direct3D
{
    float r[16];
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) r[4 * i + k] = a[4 * i] * b[k] + a[4 * i + 1] * b[4 + k] + a[4 * i + 2] * b[8 + k] + a[4 * i + 3] * b[12 + k];
    memcpy(o, r, 64);
}
static void columns(const float *m, float (*o)[4], int n) { for (int k = 0; k < n; k++) for (int i = 0; i < 4; i++) o[k][i] = m[4 * i + k]; }
static void unit3(float *v) { float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); if (l > 0) for (int i = 0; i < 3; i++) v[i] /= l; }
typedef struct Fixed { struct Fixed *next; Shader sh; union { FixedVertex v; FixedPixel p; } key; } Fixed;
static const Shader *fixed_shader(Fixed **list, const void *key, int size)
{
    Fixed *f = *list;
    while (f && memcmp(&f->key, key, size)) f = f->next;
    if (!f) {
        f = calloc(1, sizeof *f);
        memcpy(&f->key, key, size);
        if (size == sizeof(FixedVertex)) sh_fixed_vertex(key, &f->sh); else sh_fixed_pixel(key, &f->sh);
        host_lock();
        f->sh.id = ++shader_ids;
        host_unlock();
        f->next = *list;
        *list = f;
    }
    return &f->sh;
}
static const Shader *fixed_vertex(const Obj *decl, float (*c)[4])
{
    static Fixed *list;
    static const uint8_t size[17] = {1, 2, 3, 4, 4, 4, 2, 4, 4, 2, 4, 2, 4, 3, 3, 2, 4};
    FixedVertex k;
    memset(&k, 0, sizeof k);
    for (int i = 0; i < decl->n_el; i++) {
        int u = decl->el[i].usage, n = decl->el[i].index;
        if (u == 9) k.transformed = 1;
        if (u == 3 && !n) k.normal = 1;
        if (u == 4 && !n) k.size = 1;
        if (u == 10 && n < 2) k.color[n] = 1;
        if (u == 5 && n < 8) k.tex_size[n] = size[decl->el[i].type % 17];
    }
    float view[16];
    times(mat(10), mat(0), view);
    float all[16];
    times(view, mat(1), all);
    columns(all, c + FV_WORLD_VIEW_PROJ, 4);
    columns(view, c + FV_WORLD_VIEW, 4);
    for (int i = 0; i < 8; i++) {
        const uint32_t *t = D.s.ts[i];
        k.coord[i] = t[11] & 7;
        k.gen[i] = t[11] >> 16 & 7;
        k.matrix[i] = t[24] & 7;
        if (t[1] == 1) { k.coord[i] = k.gen[i] = k.matrix[i] = 0; if (D.s.ps) k.coord[i] = i; }
        if (k.matrix[i]) columns(mat(2 + i), c + FV_TEX + 4 * i, 4);
    }
    k.fog = !RS(28) || RS(35) ? 0 : RS(140) && !k.transformed ? RS(140) + 1 : 1;
    k.range_fog = RS(48) != 0;
    k.scale_points = RS(157) && !k.transformed;
    c[FV_FOG][0] = as_float(RS(36)); c[FV_FOG][1] = as_float(RS(37)); c[FV_FOG][2] = as_float(RS(38));
    const uint32_t *v = D.s.viewport;
    if (k.transformed) {
        float w = v[2], h = v[3];
        float s[4] = {2 / w, -2 / h, -2.f * v[0] / w - 1, 2.f * v[1] / h + 1};
        memcpy(c[FV_SCREEN], s, 16);
    } else {
        for (int i = 0; i < 3; i++) c[FV_POINT][i] = as_float(RS(158 + i));
        c[FV_POINT][3] = v[3];
        // normals: inverse transpose of the upper 3x3
        const float *m = view;
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) {
            int a = (i + 1) % 3, b = (i + 2) % 3, p = (j + 1) % 3, q = (j + 2) % 3;
            c[FV_NORMAL + j][i] = m[4 * a + p] * m[4 * b + q] - m[4 * a + q] * m[4 * b + p];
        }
        float det = m[0] * c[FV_NORMAL][0] + m[1] * c[FV_NORMAL + 1][0] + m[2] * c[FV_NORMAL + 2][0];
        for (int i = 0; i < 9; i++) c[FV_NORMAL + i / 3][i % 3] /= det ? det : 1;
        k.lighting = RS(137) != 0;
        k.normalize = RS(143) != 0;
    }
    if (k.lighting) {
        k.specular = RS(29) != 0;
        k.local_viewer = RS(142) != 0;
        static const uint8_t from[4] = {145, 147, 146, 148};
        for (int i = 0; i < 4; i++) k.source[i] = RS(141) ? RS(from[i]) & 3 : 0;
        memcpy(c[FV_MATERIAL], D.s.material, 68);
        color4(RS(139), c[FV_AMBIENT]);
        for (int i = 0; i < 8; i++) {
            float l[26], (*o)[4] = c + FV_LIGHT + 7 * i;
            memcpy(l, D.s.light[i], sizeof l);
            if (!D.s.light_on[i]) continue;
            k.light[i] = D.s.light[i][0];
            memcpy(o, l + 1, 48);
            for (int n = 0; n < 3; n++) {
                // lights are given in world space
                o[4][n] = l[16] * mat(0)[n] + l[17] * mat(0)[4 + n] + l[18] * mat(0)[8 + n];
                o[3][n] = l[13] * mat(0)[n] + l[14] * mat(0)[4 + n] + l[15] * mat(0)[8 + n] + mat(0)[12 + n];
            }
            unit3(o[4]);
            o[5][0] = l[19]; o[5][1] = l[20]; o[5][2] = l[21]; o[5][3] = l[22];
            o[6][0] = l[23]; o[6][1] = cosf(l[24] / 2); o[6][2] = cosf(l[25] / 2);
        }
    }
    return fixed_shader(&list, &k, sizeof k);
}
static const Shader *fixed_pixel(float (*c)[4])
{
    static Fixed *list;
    static const uint8_t args[2][3] = {{2, 3, 26}, {5, 6, 27}};
    FixedPixel k;
    memset(&k, 0, sizeof k);
    color4(RS(60), c[FP_FACTOR]);
    for (int i = 0; i < 8 && D.s.ts[i][1] > 1; i++) {
        const uint32_t *t = D.s.ts[i];
        // a colour operation that reads a texture that is not there ends the row of stages
        if (!D.s.tex[i] && ((t[1] != 3 && (t[2] & 7) == 2) || (t[1] != 2 && (t[3] & 7) == 2) || ((t[1] == 25 || t[1] == 26) && (t[26] & 7) == 2))) break;
        k.stage[i].op[0] = t[1]; k.stage[i].op[1] = t[4];
        for (int p = 0; p < 2; p++) for (int n = 0; n < 3; n++) k.stage[i].arg[p][n] = t[args[p][n]] & 0x37;
        k.stage[i].temp = t[28] == 5;
        k.stage[i].tex = D.s.tex[i] ? D.s.tex[i]->kind : 0;
        k.stage[i].project = t[24] & 256 ? (t[24] & 7) == 3 ? 3 : 4 : 0;
        color4(t[32], c[FP_CONSTANT + i]);
    }
    k.specular = RS(29) != 0;
    return fixed_shader(&list, &k, sizeof k);
}

static void set_block(int k, const Shader *sh, const float (*fixed)[4])
{
    static struct { int32_t i[16][4], b[16]; float c[256][4]; } block[2];
    static uint32_t last[2];
    int *dirty = k ? &D.pc_dirty : &D.vc_dirty, n = sh->consts;
    if (fixed) {                                    // these differ in few draws, so compare
        if (last[k] == sh->id && !memcmp(block[k].c, fixed, n * 16)) return;
        memcpy(block[k].c, fixed, n * 16);
        *dirty = 1;                                 // the next real shader needs its own again
    } else {
        if (!*dirty && last[k] == sh->id) return;
        if (k && n > 224) n = 224;
        memcpy(block[k].i, k ? D.s.pi : D.s.vi, sizeof block->i);
        memcpy(block[k].b, k ? D.s.pbool : D.s.vbool, sizeof block->b);
        memcpy(block[k].c, k ? D.s.pc : D.s.vc, n * 16);
        *dirty = 0;
    }
    last[k] = sh->id;
    glBindBuffer(GL_UNIFORM_BUFFER, D.ubo[k]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof *block, NULL, GL_STREAM_DRAW);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof block->i + sizeof block->b + n * 16, &block[k]);
}
static void set_common(const Shader *ps, int points)
{
    static float old[104];
    float f[104] = {1.0f / D.s.viewport[2], -1.0f / D.s.viewport[3], D.s.viewport[0], D.s.viewport[1]};
    color4(RS(34), f + 4);
    f[8] = as_float(RS(36)); f[9] = as_float(RS(37)); f[10] = as_float(RS(38));
    f[12] = (RS(24) & 255) / 255.f;
    if (points) { f[13] = as_float(RS(154)); f[14] = as_float(RS(155)); f[15] = as_float(RS(166)); }
    for (int i = 0; i < 6; i++) if (RS(152) >> i & 1) memcpy(f + 16 + 4 * i, D.s.clip[i], 16);
    if (ps->major < 2 || !D.s.ps) for (int i = 0; i < 8; i++) {
        const uint32_t *t = D.s.ts[i];
        for (int n = 0; n < 4; n++) f[40 + 4 * i + n] = as_float(t[7 + n]);
        f[72 + 4 * i] = as_float(t[22]); f[73 + 4 * i] = as_float(t[23]);
    }
    if (!memcmp(f, old, sizeof f)) return;
    memcpy(old, f, sizeof f);
    glBindBuffer(GL_UNIFORM_BUFFER, D.ubo[2]);
    glBufferData(GL_UNIFORM_BUFFER, sizeof f, f, GL_STREAM_DRAW);
}

static void set_raster(int transformed)
{
    framebuffer(D.rt, D.depth);
    const uint32_t *v = D.s.viewport, *q = D.s.scissor;
    if (!SAME(view, v[0], v[1], v[2], v[3], v[4], v[5], transformed)) {
        glViewport(v[0], v[1], v[2], v[3]);
        // the depth of transformed vertices is final
        if (transformed) glDepthRangef(0, 1); else glDepthRangef(as_float(v[4]), as_float(v[5]));
    }
    uint32_t cut = RS(174) != 0;
    if (!SAME(scissor, cut, cut ? q[0] : 0, cut ? q[1] : 0, cut ? q[2] : 0, cut ? q[3] : 0)) {
        on(GL_SCISSOR_TEST, cut);
        if (cut) glScissor(q[0], q[1], max(0, q[2] - q[0]), max(0, q[3] - q[1]));
    }
    if (!SAME(depth, RS(7) && D.depth, RS(14) != 0, RS(23))) { on(GL_DEPTH_TEST, RS(7) && D.depth); glDepthMask(RS(14) != 0); glDepthFunc(cmp_func(RS(23))); }
    // rows are stored top first, so what Direct3D calls clockwise is counter-clockwise for OpenGL
    if (!SAME(cull, RS(22))) { on(GL_CULL_FACE, RS(22) != 1); if (RS(22) != 1) glCullFace(RS(22) == 3 ? GL_BACK : GL_FRONT); }
    if (!SAME(fill, RS(8))) glPolygonMode(GL_FRONT_AND_BACK, RS(8) == 1 ? GL_POINT : RS(8) == 2 ? GL_LINE : GL_FILL);
    float bias = as_float(RS(195)), slope = as_float(RS(175));
    uint32_t biased = bias != 0 || slope != 0;
    if (!SAME(bias, biased, RS(195), RS(175), D.depth ? D.depth->fmt : 0)) {
        on(GL_POLYGON_OFFSET_FILL, biased);
        if (biased) glPolygonOffset(slope, bias * (D.depth && D.depth->fmt == 80 ? 32768.f : 8388608.f));    // the unit is twice the smallest step
    }
    uint32_t s = RS(19), d = RS(20), sa = s, da = d, op = RS(171), oa = op;
    if (s == 12) { d = da = 6; } else if (s == 13) { d = da = 5; }
    if (RS(206)) { sa = RS(207); da = RS(208); oa = RS(209); }
    if (!RS(27)) s = d = sa = da = op = oa = 0;
    if (!SAME(blend, RS(27) != 0, s, d, sa, da, op, oa, RS(27) ? RS(193) : 0, 0)) {
        on(GL_BLEND, RS(27));
        if (RS(27)) {
            glBlendFuncSeparate(blend(s), blend(d), blend(sa), blend(da));
            glBlendEquationSeparate(blend_op(op), blend_op(oa));
            float k[4];
            color4(RS(193), k);
            glBlendColor(k[0], k[1], k[2], k[3]);
        }
    }
    if (!SAME(mask, RS(168), RS(190), RS(191), RS(192))) for (int i = 0; i < 4; i++) { uint32_t m = G.mask[i]; glColorMaski(i, m & 1, m >> 1 & 1, m >> 2 & 1, m >> 3 & 1); }
    int st = RS(52) != 0, two = st && RS(185);
#define S(n) (st ? RS(n) : 0)
#define B(n) (two ? RS(n) : 0)
    if (!SAME(stencil, st, S(56), S(57), S(58), S(53), S(54), S(55), S(59), two, B(189), B(186), B(187), B(188))) {
        on(GL_STENCIL_TEST, st);
        if (st) {
            glStencilFuncSeparate(GL_FRONT_AND_BACK, cmp_func(RS(56)), RS(57) & 255, RS(58));
            glStencilOpSeparate(GL_FRONT_AND_BACK, stencil_op(RS(53)), stencil_op(RS(54)), stencil_op(RS(55)));
            if (two) {
                glStencilFuncSeparate(GL_BACK, cmp_func(RS(189)), RS(57) & 255, RS(58));
                glStencilOpSeparate(GL_BACK, stencil_op(RS(186)), stencil_op(RS(187)), stencil_op(RS(188)));
            }
            glStencilMask(RS(59));
        }
    }
#undef S
#undef B
    if (!SAME(srgb, RS(194) != 0)) on(GL_FRAMEBUFFER_SRGB, RS(194));
    if (!SAME(clip, RS(152) & 63)) for (int i = 0; i < 6; i++) on(GL_CLIP_DISTANCE0 + i, RS(152) >> i & 1);
}

// attributes from the declaration; `base` is added to the offset of stream 0 (for the Draw...UP calls)
static void set_attributes(const Shader *vs, uint32_t up_stride, uint32_t up_base, int *instances)
{
    static const struct { uint8_t n, norm; uint16_t type; } t[17] = {{1, 0, GL_FLOAT}, {2, 0, GL_FLOAT}, {3, 0, GL_FLOAT}, {4, 0, GL_FLOAT}, {4, 1, GL_UNSIGNED_BYTE}, {4, 0, GL_UNSIGNED_BYTE},
        {2, 0, GL_SHORT}, {4, 0, GL_SHORT}, {4, 1, GL_UNSIGNED_BYTE}, {2, 1, GL_SHORT}, {4, 1, GL_SHORT}, {2, 1, GL_UNSIGNED_SHORT}, {4, 1, GL_UNSIGNED_SHORT},
        {4, 0, GL_UNSIGNED_INT_2_10_10_10_REV}, {4, 1, GL_INT_2_10_10_10_REV}, {2, 0, GL_HALF_FLOAT}, {4, 0, GL_HALF_FLOAT}};
    uint32_t want = 0, synced = 0;
    Obj *d = D.s.decl;
    *instances = D.s.vb_freq[0] >> 30 & 1 ? D.s.vb_freq[0] & 0x3fffffff : 0;
    for (int r = 0; r < 16; r++) {
        if (!(vs->inputs >> r & 1)) continue;
        int k = 0;
        while (k < d->n_el && (d->el[k].usage != vs->in_usage[r] || d->el[k].index != vs->in_index[r])) k++;
        if (k == d->n_el || d->el[k].type > 16) continue;      // reads zeros, set in start_gl
        int st = d->el[k].stream, ty = d->el[k].type;
        uint64_t at = d->el[k].offset;
        uint32_t stride = D.s.vb_stride[st];
        uint32_t from;
        if (up_stride) { if (st) continue; from = D.stream_vb; at += up_base; stride = up_stride; }
        else {
            Obj *b = D.s.vb[st];
            if (!b) continue;
            if (!(synced >> st & 1) && (!b->gl || b->dirty_lo < b->dirty_hi)) sync_buffer(GL_ARRAY_BUFFER, b);
            synced |= 1u << st;
            from = b->gl;
            at += D.s.vb_offset[st];
        }
        want |= 1u << r;
        uint32_t divisor = !stride ? 0x7fffffff : !up_stride && D.s.vb_freq[st] >> 31 ? D.s.vb_freq[st] & 0x3fffffff : 0;
        if (G.attr[r].buffer == from && G.attr[r].type == (uint32_t)ty && G.attr[r].stride == stride && G.attr[r].divisor == divisor && G.attr[r].at == at) continue;
        G.attr[r].buffer = from; G.attr[r].type = ty; G.attr[r].stride = stride; G.attr[r].divisor = divisor; G.attr[r].at = at;
        glBindBuffer(GL_ARRAY_BUFFER, from);
        glVertexAttribPointer(r, ty == 4 ? GL_BGRA : t[ty].n, t[ty].type, t[ty].norm, stride, (const void *)at);
        // stride 0 means the same data for every vertex; OpenGL takes it as tightly packed, so make it data of one endless instance
        glVertexAttribDivisor(r, divisor);
    }
    for (int r = 0; r < 16; r++) if ((want ^ D.enabled) >> r & 1) { if (want >> r & 1) glEnableVertexAttribArray(r); else glDisableVertexAttribArray(r); }
    D.enabled = want;
}

static void start_gl(void)
{
    if (D.started) return;
    if (!host_gl_start()) { host_log("STOP: no OpenGL"); host_exit(10); }
    D.started = 1;
    glGenVertexArrays(1, &D.vao);
    glBindVertexArray(D.vao);
    glGenBuffers(3, D.ubo);
    for (int i = 0; i < 3; i++) glBindBufferBase(GL_UNIFORM_BUFFER, i, D.ubo[i]);
    glGenBuffers(1, &D.stream_vb);
    glGenBuffers(1, &D.stream_ib);
    glEnable(GL_PROGRAM_POINT_SIZE);
    for (int i = 0; i < 16; i++) glVertexAttrib4f(i, 0, 0, 0, 0);
    forget_all();
    glProvokingVertex(GL_FIRST_VERTEX_CONVENTION);  // flat colours come from the first corner
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    D.vc_dirty = D.pc_dirty = 1;
}

static void wrote(Obj *s) { if (s) s->tex->drawn = s->tex->stale = 1; }
#ifdef DRAW_TRACE                                   // logs every draw of a few menu frames, to compare two builds; Escape skips the films
static int tracing;
static uint32_t hash_guest(uint32_t a, uint32_t n) { uint32_t h = 2166136261u; if (!a) return 0; for (uint32_t i = 0; i < n; i++) h = (h ^ g_mem[a + i]) * 16777619u; return h; }
static void trace_draw(uint32_t prim, const Shader *vs, const Shader *ps)
{
    char s[900]; int n = 0;
    const Obj *v = D.s.vb[0];
    n += sprintf(s + n, "T prim %u vs %u/%u ps %u/%u rt %dx%d z %u%u blend %u %u %u test %u %u %u mask %x stride %u vb %x", prim, vs->id, vs->tokens, ps->id, ps->tokens, D.rt[0]->w, D.rt[0]->h, RS(7), RS(14),
        RS(27), RS(19), RS(20), RS(15), RS(24), RS(25), RS(168), D.s.vb_stride[0], v && v->sys ? hash_guest(v->sys + D.s.vb_offset[0], 64) : 0);
    for (int i = 0; i < 8; i++) { const Obj *t = D.s.tex[i]; if (t && ps->samplers >> i & 1) n += sprintf(s + n, " | %d: %dx%d*%d f%x u%x %08x d%x", i, t->w, t->h, t->levels, t->fmt, t->usage, t->sys ? hash_guest(t->sys, t->sys_size) : 0, t->drawn); }
    logf_("%s", s);
    n = sprintf(s, "T    ps");
    for (int i = 0; i < 6; i++) n += sprintf(s + n, " (%.3g %.3g %.3g %.3g)", D.s.pc[i][0], D.s.pc[i][1], D.s.pc[i][2], D.s.pc[i][3]);
    logf_("%s", s);
    n = sprintf(s, "T    vs");
    for (int i = 0; i < 12; i++) n += sprintf(s + n, " (%.3g %.3g %.3g %.3g)", D.s.vc[i][0], D.s.vc[i][1], D.s.vc[i][2], D.s.vc[i][3]);
    logf_("%s", s);
}
static void trace_frame(void)
{
    static int menu;
    if (D.frame < 170 && D.frame % 12 == 10) in_key(27, 1);
    if (D.frame < 170 && D.frame % 12 == 11) in_key(27, 0);
    if (D.draws > 30 || menu) menu++;
    tracing = menu == 5 || menu == 15 || menu == 30 || (menu && menu % 150 == 0);
    if (menu && menu < 40) logf_("T ---- frame %u, number %d in the menu, %u draws", D.frame, menu, D.draws);
}
#endif
static int prepare(uint32_t prim, uint32_t up_stride, uint32_t up_base, int *instances)
{
    static float fv[FV_COUNT][4], fp[FP_COUNT][4];
    start_gl();
    if (graves) bury();
    Obj *decl = D.s.decl;
    if (!decl || !D.rt[0]) return 0;
    int transformed = 0;                            // such vertices skip the vertex shader
    for (int i = 0; i < decl->n_el; i++) if (decl->el[i].usage == 9) transformed = 1;
    const Shader *vs = D.s.vs && !transformed ? &D.s.vs->code->sh : fixed_vertex(decl, fv), *ps = D.s.ps ? &D.s.ps->code->sh : fixed_pixel(fp);
    if (ps->major < 2) for (int i = 0; i < 8; i++) if (D.s.tex[i] && ps->samplers >> i & 1 && D.s.tex[i]->kind != ps->sampler_type[i]) {
        uint8_t types[16];                          // model 1 takes the texture type from what is bound
        for (int k = 0; k < 16; k++) types[k] = D.s.tex[k] ? D.s.tex[k]->kind : 2;
        D.s.ps->code = shader_of(D.s.ps->code->tokens, types);
        ps = &D.s.ps->code->sh;
        break;
    }
    set_raster(transformed);
    for (int i = 0; i < 4; i++) wrote(D.rt[i]);
    for (int k = 0; k < 2; k++) {
        const Shader *sh = k ? vs : ps;
        for (int i = 0; sh->samplers >> i && i < (k ? 4 : 16); i++) {
            if (!(sh->samplers >> i & 1)) continue;
            Obj *t = D.s.tex[k ? 16 + i : i];
            const uint32_t *ss = D.s.ss[k ? 16 + i : i];
            const int u = (k ? 16 : 0) + i;
            static const uint32_t target[5] = {GL_TEXTURE_2D, GL_TEXTURE_2D, GL_TEXTURE_2D, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_3D};
            if (!t || t->kind != sh->sampler_type[i]) {
                uint32_t none = target[sh->sampler_type[i] % 5];
                if (G.unit[u].name != (none | 1u << 31)) { glActiveTexture(GL_TEXTURE0 + u); glBindTexture(none, 0); G.unit[u].name = none | 1u << 31; }
                continue;
            }
            int faces = t->kind == 3 ? 6 : 1, changes = !t->gl || t->lod != t->gl_lod || (t->usage & USAGE_AUTOGEN && t->drawn) || (ss[11] & 1 && !t->as_srgb && !format(t->fmt)->srgb);
            for (int f = 0; f < faces; f++) changes |= t->dirty[f];
            if (changes || G.unit[u].name != t->gl) { glActiveTexture(GL_TEXTURE0 + u); sync_sampled(t, ss[11] & 1); G.unit[u].name = t->gl; }
            uint32_t cube[14];
            if (t->kind == 3) { memcpy(cube, ss, sizeof cube); cube[1] = cube[2] = cube[3] = 3; ss = cube; }   // Direct3D always clamps to the face
            uint32_t key[16];
            memcpy(key, ss, 56);
            key[14] = t->levels > 1; key[15] = format(t->fmt)->swizzle;
            if (same(G.unit[u].key, key, sizeof key)) continue;
            uint32_t name = sampler(ss, t->levels > 1, format(t->fmt)->swizzle);
            if (G.unit[u].sampler != name) { G.unit[u].sampler = name; glBindSampler(u, name); }
        }
    }
    set_attributes(vs, up_stride, up_base, instances);
    set_block(0, vs, D.s.vs && !transformed ? NULL : (const float (*)[4])fv);
    set_block(1, ps, D.s.ps ? NULL : (const float (*)[4])fp);
    set_common(ps, prim == 1);
    uint32_t variant = RS(15) && RS(25) ? RS(25) & 15 : 8;
    if (RS(28) && ps->major < 3) {
        const float *p = mat(1);
        variant |= RS(35) ? (RS(35) + 1) * V_FOG : V_FOG;
        if (RS(35) && !transformed && (p[3] != 0 || p[7] != 0 || p[11] != 0 || p[15] != 1)) variant |= V_FOG_W;
    }
    if (RS(9) == 1) variant |= V_FLAT;
    if (prim == 1 && RS(156)) variant |= V_SPRITE;
    if (RS(152) & 63) variant |= V_CLIP;
    uint32_t p = program(vs, ps, variant);
    if (G.program != p) { G.program = p; glUseProgram(p); }
#ifdef DRAW_TRACE
    if (tracing) trace_draw(prim, vs, ps);
#endif
    D.draws++;
    return 1;
}

static uint32_t topology(uint32_t prim, uint32_t n, uint32_t *count)
{
    switch (prim) {
    case 1: *count = n; return GL_POINTS;
    case 2: *count = 2 * n; return GL_LINES;
    case 3: *count = n + 1; return GL_LINE_STRIP;
    case 4: *count = 3 * n; return GL_TRIANGLES;
    case 5: *count = n + 2; return GL_TRIANGLE_STRIP;
    default: *count = n + 2; return GL_TRIANGLE_FAN;
    }
}
static uint32_t stream(uint32_t target, uint32_t buffer, uint32_t *at, const void *p, uint32_t n)      // copies data for one draw, returns its offset
{
    enum { SIZE = 4 << 20 };
    glBindBuffer(target, buffer);
    if (*at + n > SIZE || !*at) { glBufferData(target, n > SIZE ? n : SIZE, NULL, GL_STREAM_DRAW); *at = 0; }
    uint32_t r = *at;
    glBufferSubData(target, r, n, p);
    *at = (r + n + 255) & ~255u;
    return r;
}
static void check_gl(const char *what) { static int told; uint32_t e = D.frame < 200 || D.draws % 256 == 0 ? glGetError() : 0; if (e && told++ < 30) logf_("d3d9: OpenGL error %x in %s, draw %u", e, what, D.draws); }

N(DrawPrimitive)
{
    int inst;
    uint32_t count, prim = topology(ARG(1), ARG(3), &count);
    if (ARG(3) && prepare(ARG(1), 0, 0, &inst)) { if (inst) glDrawArraysInstanced(prim, ARG(2), count, inst); else glDrawArrays(prim, ARG(2), count); check_gl("DrawPrimitive"); }
    STD_RET(4, OK);
}
N(DrawIndexedPrimitive)
{   // type, base vertex, min index, vertices, start index, count
    int inst;
    uint32_t count, prim = topology(ARG(1), ARG(6), &count);
    Obj *ib = D.s.ib;
    if (ib && ARG(6) && prepare(ARG(1), 0, 0, &inst)) {
        if (!ib->gl || ib->dirty_lo < ib->dirty_hi) { sync_buffer(GL_ELEMENT_ARRAY_BUFFER, ib); G.indices = ib->gl; }
        bind_indices(ib->gl);
        int wide = ib->fmt == 102;
        const void *at = (const void *)((uint64_t)ARG(5) << (wide ? 2 : 1));
        if (inst) glDrawElementsInstancedBaseVertex(prim, count, wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, at, inst, ARG(2));
        else glDrawElementsBaseVertex(prim, count, wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, at, ARG(2));
        check_gl("DrawIndexedPrimitive");
    }
    STD_RET(7, OK);
}
N(DrawPrimitiveUP)
{   // type, count, data, stride
    int inst;
    uint32_t count, prim = topology(ARG(1), ARG(2), &count), stride = ARG(4);
    start_gl();
    if (ARG(2) && stride) {
        uint32_t base = stream(GL_ARRAY_BUFFER, D.stream_vb, &D.stream_at, PTR(ARG(3)), count * stride);
        if (prepare(ARG(1), stride, base, &inst)) { glDrawArrays(prim, 0, count); check_gl("DrawPrimitiveUP"); }
    }
    set_ref(&D.s.vb[0], NULL);
    STD_RET(5, OK);
}
N(DrawIndexedPrimitiveUP)
{   // type, min index, vertices, count, indices, index format, data, stride
    int inst;
    uint32_t count, prim = topology(ARG(1), ARG(4), &count), stride = ARG(8), wide = ARG(6) == 102, first = ARG(2);
    start_gl();
    if (ARG(4) && stride) {
        uint32_t base = stream(GL_ARRAY_BUFFER, D.stream_vb, &D.stream_at, PTR(ARG(7) + first * stride), ARG(3) * stride);
        if (prepare(ARG(1), stride, base, &inst)) {
            uint32_t at = stream(GL_ELEMENT_ARRAY_BUFFER, D.stream_ib, &D.stream_ib_at, PTR(ARG(5)), count << (wide ? 2 : 1));
            G.indices = D.stream_ib;
            glDrawElementsBaseVertex(prim, count, wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, (const void *)(uint64_t)at, -(int)first);
            check_gl("DrawIndexedPrimitiveUP");
        }
    }
    set_ref(&D.s.vb[0], NULL);
    set_ref(&D.s.ib, NULL);
    STD_RET(9, OK);
}

// ---------------------------------------------------------------- clearing and copying
N(Clear)
{   // count, rects, flags, colour, z, stencil
    uint32_t n = ARG(1), rects = ARG(2), flags = ARG(3), bits = 0;
    float k[4];
    start_gl();
    framebuffer(D.rt, D.depth);
    uint64_t targets[5];
    memcpy(targets, G.targets, sizeof targets);
    forget_raster();
    memcpy(G.targets, targets, sizeof targets);
    color4(ARG(4), k);
    if (flags & 1) for (int i = 0; i < 4; i++) wrote(D.rt[i]);
    if (flags & 1) { bits |= GL_COLOR_BUFFER_BIT; glClearColor(k[0], k[1], k[2], k[3]); for (int i = 0; i < 4; i++) glColorMaski(i, 1, 1, 1, 1); }
    if (flags & 2) { bits |= GL_DEPTH_BUFFER_BIT; glClearDepthf(FARG(5)); glDepthMask(1); }
    if (flags & 4) { bits |= GL_STENCIL_BUFFER_BIT; glClearStencil(ARG(6)); glStencilMask(0xff); }
    on(GL_FRAMEBUFFER_SRGB, RS(194));
    int vx = D.s.viewport[0], vy = D.s.viewport[1], vr = vx + D.s.viewport[2], vb = vy + D.s.viewport[3];
    if (RS(174)) { vx = max(vx, D.s.scissor[0]); vy = max(vy, D.s.scissor[1]); vr = min(vr, D.s.scissor[2]); vb = min(vb, D.s.scissor[3]); }
    glEnable(GL_SCISSOR_TEST);
    for (uint32_t i = 0; i < (n && rects ? n : 1); i++) {
        int l = vx, t = vy, r = vr, b = vb;
        if (n && rects) { int32_t q[4]; memcpy(q, PTR(rects + 16 * i), 16); l = max(l, q[0]); t = max(t, q[1]); r = min(r, q[2]); b = min(b, q[3]); }
        if (r > l && b > t) { glScissor(l, t, r - l, b - t); glClear(bits); }
    }
    check_gl("Clear");
    STD_RET(7, OK);
}
static void blit(Obj *from, const int32_t *a, Obj *to, const int32_t *b, int linear)
{
    if (is_depth(from->fmt)) { glDepthMask(1); glStencilMask(0xff); }
    uint32_t mask = from->fmt == 80 ? GL_DEPTH_BUFFER_BIT : is_depth(from->fmt) ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : GL_COLOR_BUFFER_BIT, x = single(from), y = single(to);
    forget_raster();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, x);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, y);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMaski(0, 1, 1, 1, 1);
    glEnable(GL_SCISSOR_TEST);                      // Mesa on the Switch is known to write outside the target rectangle
    glScissor(b[0], b[1], b[2] - b[0], b[3] - b[1]);
    glBlitFramebuffer(a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], mask, linear && mask == GL_COLOR_BUFFER_BIT ? GL_LINEAR : GL_NEAREST);
    wrote(to);
}
static void rect_arg(Cpu *c, uint32_t p, Obj *s, int32_t *r) { if (p) memcpy(r, PTR(p), 16); else { r[0] = r[1] = 0; r[2] = s->w; r[3] = s->h; } }
N(StretchRect)
{
    Obj *a = obj(c, ARG(1)), *b = obj(c, ARG(3));
    int32_t ra[4], rb[4];
    if (!a || !b) STD_RET(6, INVALIDCALL);
    start_gl();
    rect_arg(c, ARG(2), a, ra);
    rect_arg(c, ARG(4), b, rb);
    blit(a, ra, b, rb, ARG(5) == 2);
    check_gl("StretchRect");
    STD_RET(6, OK);
}
N(ColorFill)
{
    Obj *s = obj(c, ARG(1));
    int32_t r[4];
    float k[4];
    start_gl();
    rect_arg(c, ARG(2), s, r);
    color4(ARG(3), k);
    single(s);
    wrote(s);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMaski(0, 1, 1, 1, 1);
    glEnable(GL_SCISSOR_TEST);
    glScissor(r[0], r[1], r[2] - r[0], r[3] - r[1]);
    glClearColor(k[0], k[1], k[2], k[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    STD_RET(4, OK);
}
N(GetRenderTargetData)
{
    Obj *a = obj(c, ARG(1)), *b = obj(c, ARG(2));
    const Format *f = format(b->fmt);
    start_gl();
    if (!need_sys(b->tex)) STD_RET(3, INVALIDCALL);
    single(a);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, min(a->w, b->w), min(a->h, b->h), f->format, f->type, g_mem + b->tex->sys + b->face * b->tex->layer_size + b->tex->level[b->lv].offset);
    check_gl("GetRenderTargetData");
    STD_RET(3, OK);
}
static void copy_level(Obj *a, int fa, int la, const int32_t *r, Obj *b, int fb, int lb, int x, int y)       // system memory to a texture
{
    const Format *f = format(a->fmt);
    Level *p = &a->level[la], *q = &b->level[lb];
    if (!need_sys(a) || !need_sys(b)) return;
    int w = r ? r[2] - r[0] : p->w, h = r ? r[3] - r[1] : p->h, x0 = r ? r[0] : 0, y0 = r ? r[1] : 0;
    int rows = (h + f->block - 1) / f->block, n = (w + f->block - 1) / f->block * f->bytes;
    for (int z = 0; z < p->d; z++) for (int i = 0; i < rows; i++)
        memcpy(g_mem + b->sys + fb * b->layer_size + q->offset + z * q->slice + (y / f->block + i) * q->pitch + x / f->block * f->bytes,
               g_mem + a->sys + fa * a->layer_size + p->offset + z * p->slice + (y0 / f->block + i) * p->pitch + x0 / f->block * f->bytes, n);
    changed(b, fb, lb, y, y + h);
}
N(UpdateSurface)
{
    Obj *a = obj(c, ARG(1)), *b = obj(c, ARG(3));
    int32_t r[4], at[2] = {0, 0};
    rect_arg(c, ARG(2), a, r);
    if (ARG(4)) memcpy(at, PTR(ARG(4)), 8);
    if (b->tex->stale && (at[0] || at[1] || r[2] - r[0] < b->w || r[3] - r[1] < b->h)) read_back(b->tex, b->face, b->lv);
    copy_level(a->tex, a->face, a->lv, r, b->tex, b->face, b->lv, at[0], at[1]);
    STD_RET(5, OK);
}
N(UpdateTexture)
{
    Obj *a = obj(c, ARG(1)), *b = obj(c, ARG(2));
    int skip = 0;
    while (skip < a->levels - 1 && a->level[skip].w > b->w) skip++;
    for (int face = 0; face < (a->kind == 3 ? 6 : 1); face++)
        for (int i = 0; i < b->levels && i + skip < a->levels; i++) copy_level(a, face, i + skip, NULL, b, face, i, 0, 0);
    STD_RET(3, OK);
}

// ---------------------------------------------------------------- device state
N(SetRenderTarget)
{
    uint32_t i = ARG(1);
    Obj *s = obj(c, ARG(2));
    if (i > 3 || (!i && !s)) STD_RET(3, INVALIDCALL);
    set_ref(&D.rt[i], s);
    if (!i) { uint32_t v[6] = {0, 0, s->w, s->h, 0, 0x3f800000}, r[4] = {0, 0, s->w, s->h}; memcpy(D.s.viewport, v, 24); memcpy(D.s.scissor, r, 16); }
    STD_RET(3, OK);
}
N(GetRenderTarget) { Obj *s = ARG(1) < 4 ? D.rt[ARG(1)] : NULL; wr32(c->mem, ARG(2), s ? add_ref(s) : 0); STD_RET(3, s ? OK : 0x88760866); }
N(SetDepthStencilSurface) { set_ref(&D.depth, obj(c, ARG(1))); STD_RET(2, OK); }
N(GetDepthStencilSurface) { wr32(c->mem, ARG(1), D.depth ? add_ref(D.depth) : 0); STD_RET(2, D.depth ? OK : 0x88760866); }
#define SET(field, size, from) do { memcpy(field, PTR(from), size); TOUCH(field, size); } while (0)
#define SET1(field, v) do { (field) = (v); TOUCH(&(field), 4); } while (0)
N(SetViewport) { SET(D.s.viewport, 24, ARG(1)); STD_RET(2, OK); }
N(GetViewport) { memcpy(PTR(ARG(1)), D.s.viewport, 24); STD_RET(2, OK); }
N(SetScissorRect) { SET(D.s.scissor, 16, ARG(1)); STD_RET(2, OK); }
N(GetScissorRect) { memcpy(PTR(ARG(1)), D.s.scissor, 16); STD_RET(2, OK); }
N(SetRenderState) { if (ARG(1) < 256) SET1(RS(ARG(1)), ARG(2)); STD_RET(3, OK); }
N(GetRenderState) { wr32(c->mem, ARG(2), ARG(1) < 256 ? RS(ARG(1)) : 0); STD_RET(3, OK); }
static int unit(uint32_t i) { return i < 16 ? (int)i : i >= 257 && i <= 260 ? (int)i - 257 + 16 : -1; }
static Obj *texture_or_none(Cpu *c, uint32_t a)       // the game has been seen to pass the remains of a texture it had freed
{
    if (!a) return NULL;
    uint32_t k = a <= g_mem_size - 8 && !(a & 3) ? rd32(c->mem, a + 4) : 0;
    Obj *o = k && k < MAX_OBJECTS ? objects[k] : NULL;
    if (o && o->addr == a && o->type == T_TEXTURE) return o;
    static int told;
    if (told++ < 20) logf_("d3d9: SetTexture(%u, %x), called from %x: not a texture", ARG(1), a, rd32(c->mem, c->esp));
    return NULL;
}
N(SetTexture) { int i = unit(ARG(1)); if (i >= 0) SET_OBJECT(&D.s.tex[i], texture_or_none(c, ARG(2))); STD_RET(3, OK); }
N(GetTexture) { int i = unit(ARG(1)); Obj *t = i >= 0 ? D.s.tex[i] : NULL; wr32(c->mem, ARG(2), t ? add_ref(t) : 0); STD_RET(3, OK); }
N(SetSamplerState) { int i = unit(ARG(1)); if (i >= 0 && ARG(2) < 14) SET1(D.s.ss[i][ARG(2)], ARG(3)); STD_RET(4, OK); }
N(GetSamplerState) { int i = unit(ARG(1)); wr32(c->mem, ARG(3), i >= 0 && ARG(2) < 14 ? D.s.ss[i][ARG(2)] : 0); STD_RET(4, OK); }
N(SetTextureStageState) { if (ARG(1) < 8 && ARG(2) < 33) SET1(D.s.ts[ARG(1)][ARG(2)], ARG(3)); STD_RET(4, OK); }
N(GetTextureStageState) { wr32(c->mem, ARG(3), ARG(1) < 8 && ARG(2) < 33 ? D.s.ts[ARG(1)][ARG(2)] : 0); STD_RET(4, OK); }
static int matrix(uint32_t i) { return i == 2 ? 0 : i == 3 ? 1 : i >= 16 && i < 24 ? (int)i - 14 : i == 256 ? 10 : 11; }
N(SetTransform) { SET(D.s.transform[matrix(ARG(1))], 64, ARG(2)); STD_RET(3, OK); }
N(GetTransform) { memcpy(PTR(ARG(2)), D.s.transform[matrix(ARG(1))], 64); STD_RET(3, OK); }
N(MultiplyTransform)
{   // the new matrix comes first
    float a[16], b[16], o[16], *t = D.s.transform[matrix(ARG(1))];
    memcpy(a, PTR(ARG(2)), 64); memcpy(b, t, 64);
    for (int i = 0; i < 16; i++) { const float *r = a + (i & 12); int k = i & 3; o[i] = r[0] * b[k] + r[1] * b[4 + k] + r[2] * b[8 + k] + r[3] * b[12 + k]; }
    memcpy(t, o, 64);
    TOUCH(t, 64);
    STD_RET(3, OK);
}
N(SetMaterial) { SET(D.s.material, 68, ARG(1)); STD_RET(2, OK); }
N(GetMaterial) { memcpy(PTR(ARG(1)), D.s.material, 68); STD_RET(2, OK); }
N(SetLight) { if (ARG(1) < 8) SET(D.s.light[ARG(1)], 104, ARG(2)); STD_RET(3, OK); }
N(GetLight) { if (ARG(1) > 7) STD_RET(3, INVALIDCALL); memcpy(PTR(ARG(2)), D.s.light[ARG(1)], 104); STD_RET(3, OK); }
N(GetLightEnable) { if (ARG(1) > 7) STD_RET(3, INVALIDCALL); wr32(c->mem, ARG(2), D.s.light_on[ARG(1)] ? 128 : 0); STD_RET(3, OK); }
N(LightEnable)
{
    uint32_t i = ARG(1);
    if (i < 8) {
        if (ARG(2) && !D.s.light[i][0]) {           // never set: white light along z
            float l[26] = {0, 1, 1, 1, [18] = 1};
            memcpy(D.s.light[i], l, sizeof l);
            D.s.light[i][0] = 3;
        }
        SET1(D.s.light_on[i], ARG(2) != 0);
    }
    STD_RET(3, OK);
}
N(SetClipPlane) { if (ARG(1) < 6) SET(D.s.clip[ARG(1)], 16, ARG(2)); STD_RET(3, OK); }
N(GetClipPlane) { if (ARG(1) < 6) memcpy(PTR(ARG(2)), D.s.clip[ARG(1)], 16); STD_RET(3, OK); }
N(SetVertexDeclaration) { SET_OBJECT(&D.s.decl, obj(c, ARG(1))); STD_RET(2, OK); }
N(GetVertexDeclaration) { wr32(c->mem, ARG(1), D.s.decl ? add_ref(D.s.decl) : 0); STD_RET(2, OK); }
N(SetFVF) { if (ARG(1)) SET_OBJECT(&D.s.decl, fvf_decl(ARG(1))); STD_RET(2, OK); }
N(GetFVF) { wr32(c->mem, ARG(1), D.s.decl ? D.s.decl->fvf : 0); STD_RET(2, OK); }
N(SetVertexShader) { SET_OBJECT(&D.s.vs, obj(c, ARG(1))); STD_RET(2, OK); }
N(GetVertexShader) { wr32(c->mem, ARG(1), D.s.vs ? add_ref(D.s.vs) : 0); STD_RET(2, OK); }
N(SetPixelShader) { SET_OBJECT(&D.s.ps, obj(c, ARG(1))); STD_RET(2, OK); }
N(GetPixelShader) { wr32(c->mem, ARG(1), D.s.ps ? add_ref(D.s.ps) : 0); STD_RET(2, OK); }
static uint32_t constants(Cpu *c, void *base, uint32_t limit, uint32_t size, int get, int *dirty)
{
    uint32_t first = ARG(1), n = ARG(3);
    if (first >= limit) return INVALIDCALL;
    if (n > limit - first) n = limit - first;
    uint8_t *p = (uint8_t *)base + first * size;
    if (get) memcpy(PTR(ARG(2)), p, n * size);
    else { memcpy(p, PTR(ARG(2)), n * size); TOUCH(p, n * size); *dirty = 1; }
    return OK;
}
N(SetVertexShaderConstantF) { STD_RET(4, constants(c, D.s.vc, 256, 16, 0, &D.vc_dirty)); }
N(GetVertexShaderConstantF) { STD_RET(4, constants(c, D.s.vc, 256, 16, 1, 0)); }
N(SetVertexShaderConstantI) { STD_RET(4, constants(c, D.s.vi, 16, 16, 0, &D.vc_dirty)); }
N(GetVertexShaderConstantI) { STD_RET(4, constants(c, D.s.vi, 16, 16, 1, 0)); }
N(GetVertexShaderConstantB) { STD_RET(4, constants(c, D.s.vbool, 16, 4, 1, 0)); }
N(GetPixelShaderConstantI) { STD_RET(4, constants(c, D.s.pi, 16, 16, 1, 0)); }
N(GetPixelShaderConstantB) { STD_RET(4, constants(c, D.s.pbool, 16, 4, 1, 0)); }
N(SetVertexShaderConstantB) { STD_RET(4, constants(c, D.s.vbool, 16, 4, 0, &D.vc_dirty)); }
N(SetPixelShaderConstantF) { STD_RET(4, constants(c, D.s.pc, 224, 16, 0, &D.pc_dirty)); }
N(GetPixelShaderConstantF) { STD_RET(4, constants(c, D.s.pc, 224, 16, 1, 0)); }
N(SetPixelShaderConstantI) { STD_RET(4, constants(c, D.s.pi, 16, 16, 0, &D.pc_dirty)); }
N(SetPixelShaderConstantB) { STD_RET(4, constants(c, D.s.pbool, 16, 4, 0, &D.pc_dirty)); }
N(SetStreamSource)
{
    uint32_t i = ARG(1);
    if (i > 15) STD_RET(5, INVALIDCALL);
    SET_OBJECT(&D.s.vb[i], obj(c, ARG(2)));
    if (ARG(2)) { SET1(D.s.vb_offset[i], ARG(3)); SET1(D.s.vb_stride[i], ARG(4)); }
    STD_RET(5, OK);
}
N(GetStreamSource)
{
    uint32_t i = ARG(1) & 15;
    wr32(c->mem, ARG(2), D.s.vb[i] ? add_ref(D.s.vb[i]) : 0); wr32(c->mem, ARG(3), D.s.vb_offset[i]); wr32(c->mem, ARG(4), D.s.vb_stride[i]);
    STD_RET(5, OK);
}
N(SetStreamSourceFreq) { if (ARG(1) < 16) SET1(D.s.vb_freq[ARG(1)], ARG(2)); STD_RET(3, OK); }
N(GetStreamSourceFreq) { wr32(c->mem, ARG(2), D.s.vb_freq[ARG(1) & 15]); STD_RET(3, OK); }
N(SetIndices) { SET_OBJECT(&D.s.ib, obj(c, ARG(1))); STD_RET(2, OK); }
N(GetIndices) { wr32(c->mem, ARG(1), D.s.ib ? add_ref(D.s.ib) : 0); STD_RET(2, OK); }

// A state block is a complete copy with a mark for each word that belongs to it; it holds its objects.
static void copy_state(State *to, const State *from, const uint8_t *mask)      // `to` holds its objects already
{
    refs_lock();
    for (int i = 0; i < OBJECTS; i++) {
        if (!mask[i * (sizeof(Obj *) / 4)]) continue;
        Obj **a = &((Obj **)to)[i], *b = ((Obj *const *)from)[i], *old = *a;
        if (b) use(b);
        *a = b;
        unuse(old);
    }
    refs_unlock();
    uint32_t *a = (uint32_t *)to;
    const uint32_t *b = (const uint32_t *)from;
    for (int i = offsetof(State, rs) / 4; i < WORDS; i++) if (mask[i]) a[i] = b[i];
}
static void mark(uint8_t *mask, const void *field, uint32_t bytes) { memset(mask + ((const uint32_t *)field - (const uint32_t *)&D.s), 1, bytes / 4); }
static void marks(uint8_t *mask, uint32_t type)     // D3DSTATEBLOCKTYPE; the lists are what Windows 10 does
{
    static const uint8_t pixel[] = {7, 8, 9, 14, 15, 16, 19, 20, 23, 24, 25, 26, 27, 36, 37, 38, 40, 52, 53, 54, 55, 56, 57, 58, 59, 60, 128, 129, 130, 131, 132, 133, 134, 135, 168, 171, 174, 175, 176, 185, 186, 187, 188, 189,
        190, 191, 192, 193, 194, 195, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207, 208, 209},
        vertex[] = {9, 22, 28, 29, 34, 35, 36, 37, 38, 48, 136, 137, 139, 140, 141, 142, 143, 145, 146, 147, 148, 151, 152, 154, 155, 156, 157, 158, 159, 160, 161, 162, 163, 166, 167, 170, 172, 173, 178, 179, 180, 181, 182, 183, 184};
#define MARK(f) mark(mask, &D.s.f, sizeof D.s.f)
    if (type == 1) { memset(mask, 1, WORDS); return; }
    if (type == 2) {
        for (unsigned i = 0; i < sizeof pixel; i++) MARK(rs[pixel[i]]);
        MARK(ss); MARK(ts); MARK(ps); MARK(pc); MARK(pi); MARK(pbool);
    } else {
        for (unsigned i = 0; i < sizeof vertex; i++) MARK(rs[vertex[i]]);
        for (int i = 0; i < 8; i++) { MARK(ts[i][11]); MARK(ts[i][24]); }
        MARK(vs); MARK(decl); MARK(vc); MARK(vi); MARK(vbool); MARK(vb_freq); MARK(light); MARK(light_on);
    }
}
static Obj *new_block(void)
{
    Obj *o = new_obj(T_STATE, vt_state);
    o->state = calloc(1, sizeof(State));
    o->mask = calloc(1, WORDS);
    return o;
}
N(CreateStateBlock)
{
    Obj *o = new_block();
    marks(o->mask, ARG(1));
    copy_state(o->state, &D.s, o->mask);
    wr32(c->mem, ARG(2), o->addr);
    STD_RET(3, OK);
}
N(BeginStateBlock)
{   // the setters work as always and note what they touch; the end puts the old state back
    static uint8_t all[WORDS];
    if (D.saved) STD_RET(1, INVALIDCALL);
    memset(all, 1, sizeof all);
    State *s = calloc(1, sizeof *s);
    copy_state(s, &D.s, all);
    memset(D.recorded, 0, sizeof D.recorded);
    D.saved = s;
    STD_RET(1, OK);
}
N(EndStateBlock)
{
    if (!D.saved) STD_RET(2, INVALIDCALL);
    Obj *o = new_block();
    State *s = D.saved;
    D.saved = NULL;
    memcpy(o->mask, D.recorded, WORDS);
    copy_state(o->state, &D.s, o->mask);
    copy_state(&D.s, s, o->mask);
    refs_lock();
    for (int i = 0; i < OBJECTS; i++) unuse(((Obj **)s)[i]);
    refs_unlock();
    free(s);
    D.vc_dirty = D.pc_dirty = 1;
    wr32(c->mem, ARG(1), o->addr);
    STD_RET(2, OK);
}
N(state_capture) { Obj *o = THIS; copy_state(o->state, &D.s, o->mask); STD_RET(1, OK); }
N(state_apply) { Obj *o = THIS; copy_state(&D.s, o->state, o->mask); D.vc_dirty = D.pc_dirty = 1; STD_RET(1, OK); }

// ---------------------------------------------------------------- queries
// OpenGL counts samples for one query at a time, Direct3D for any number. So the count is cut into pieces at every begin and
// end, and a query is the sum of the pieces between its own two.
enum { PIECES = 1024 };
static struct { uint32_t gl, count; int known; } piece[PIECES];
static uint32_t pieces;                             // number of the piece being counted, or of the next one
static int piece_open;
static void cut_piece(int more)
{
    if (piece_open) { glEndQuery(GL_SAMPLES_PASSED); pieces++; }
    piece_open = more;
    if (!more) return;
    int k = pieces % PIECES;
    if (!piece[k].gl) glGenQueries(1, &piece[k].gl);
    piece[k].known = 0;
    glBeginQuery(GL_SAMPLES_PASSED, piece[k].gl);
}
static int sum_pieces(Obj *o)                       // 0 while the graphics card is not there yet
{
    uint32_t sum = 0;
    for (uint32_t i = o->first; i != o->last; i++) {
        int k = i % PIECES;
        if (pieces - i >= PIECES) continue;         // too old
        if (!piece[k].known) {
            uint32_t ready = 0;
            glGetQueryObjectuiv(piece[k].gl, GL_QUERY_RESULT_AVAILABLE, &ready);
            if (!ready) return 0;
            glGetQueryObjectuiv(piece[k].gl, GL_QUERY_RESULT, &piece[k].count);
            piece[k].known = 1;
        }
        sum += piece[k].count;
    }
    o->result = sum;
    return 1;
}
N(CreateQuery)
{
    uint32_t t = ARG(1);
    if (t != 8 && t != 9) STD_RET(3, NOTAVAILABLE); // event, occlusion
    if (ARG(2)) { Obj *o = new_obj(T_QUERY, vt_query); o->query_type = t; wr32(c->mem, ARG(2), o->addr); }
    STD_RET(3, OK);
}
N(query_type) { STD_RET(1, THIS->query_type); }
N(query_size) { STD_RET(1, 4); }
N(query_issue)
{
    Obj *o = THIS;
    if (o->query_type == 9) {
        start_gl();
        if (ARG(1) & 2) { if (o->running != 1) counting++; cut_piece(1); o->first = pieces; o->running = 1; }
        else if (o->running == 1) { counting--; cut_piece(counting > 0); o->last = pieces; o->running = 2; }
    }
    STD_RET(2, OK);
}
N(query_data)
{
    Obj *o = THIS;
    uint32_t v = 1, ready = 1;
    if (o->query_type == 9) {
        if (o->running == 2) { if (sum_pieces(o)) o->running = 0; else { ready = 0; if (ARG(3) & 1) glFlush(); } }
        v = o->result;
    }
    if (!ready) STD_RET(4, 1);
    if (ARG(1) && ARG(2)) memcpy(PTR(ARG(1)), &v, min(4, ARG(2)));
    STD_RET(4, OK);
}

// ---------------------------------------------------------------- device
static void defaults(void)
{
    State *s = &D.s;
    static const uint32_t rs[][2] = {{7, 1}, {8, 3}, {9, 2}, {14, 1}, {16, 1}, {19, 2}, {20, 1}, {22, 3}, {23, 4}, {25, 8}, {37, 0x3f800000}, {38, 0x3f800000}, {53, 1}, {54, 1}, {55, 1},
        {56, 8}, {58, ~0u}, {59, ~0u}, {60, ~0u}, {136, 1}, {137, 1}, {139, 0}, {141, 1}, {142, 1}, {145, 1}, {146, 2}, {154, 0x3f800000}, {155, 0x3f800000}, {161, 1}, {162, ~0u},
        {158, 0x3f800000}, {166, 0x46000000}, {178, 0x3f800000}, {179, 0x3f800000}, {182, 0x3f800000}, {168, 15}, {171, 1}, {172, 3}, {173, 1}, {186, 1}, {187, 1}, {188, 1}, {189, 8}, {190, 15}, {191, 15}, {192, 15}, {193, ~0u}, {207, 2}, {208, 1}, {209, 1}};
    for (unsigned i = 0; i < sizeof rs / sizeof *rs; i++) s->rs[rs[i][0]] = rs[i][1];
    for (int i = 0; i < 20; i++) { uint32_t *q = s->ss[i]; q[1] = q[2] = q[3] = 1; q[5] = q[6] = 1; q[10] = 1; }
    for (int i = 0; i < 8; i++) { uint32_t *t = s->ts[i]; t[1] = i ? 1 : 4; t[2] = 2; t[3] = 1; t[4] = i ? 1 : 2; t[5] = 2; t[6] = 1; t[11] = i; t[26] = t[27] = t[28] = 1; }
    for (int i = 0; i < 12; i++) for (int k = 0; k < 4; k++) s->transform[i][5 * k] = 1;
    for (int i = 0; i < 16; i++) s->vb_freq[i] = 1;
}
static void make_buffers(Cpu *c, uint32_t pp)
{
    memcpy(D.present, PTR(pp), 56);
    if (!D.present[0]) D.present[0] = SCREEN_W;
    if (!D.present[1]) D.present[1] = SCREEN_H;
    if (!D.present[2]) D.present[2] = 22;
    memcpy(PTR(pp), D.present, 16);
    D.w = D.present[0]; D.h = D.present[1];
    logf_("d3d9: screen %dx%d, format %u, depth format %u, windowed %u", D.w, D.h, D.present[2], D.present[9] ? D.present[10] : 0, D.present[8]);
    in_fps_option(!D.present[8]);                   // "Full Screen Mode" in the settings means nothing here, so tools/hints.py renames it
    Obj *b = new_surface(D.w, D.h, D.present[2], USAGE_RT, 0), *z = D.present[9] ? new_surface(D.w, D.h, D.present[10], USAGE_DEPTH, 0) : NULL;
    set_ref(&D.back, b);
    set_ref(&D.auto_depth, z);
    release(b);
    if (z) release(z);
    for (int i = 0; i < 4; i++) set_ref(&D.rt[i], i ? NULL : b);
    set_ref(&D.depth, z);
    uint32_t v[6] = {0, 0, D.w, D.h, 0, 0x3f800000}, r[4] = {0, 0, D.w, D.h};
    memcpy(D.s.viewport, v, 24);
    memcpy(D.s.scissor, r, 16);
}
N(CreateDevice)
{   // adapter, type, window, flags, parameters, out
    logf_("d3d9: CreateDevice, flags %x, thread %u", ARG(4), rd32(c->mem, c->fs + 0x24));
    D.self = new_obj(T_DEVICE, vt_device);
    D.chain = new_obj(T_CHAIN, vt_chain);
    defaults();
    make_buffers(c, ARG(5));
    wr32(c->mem, ARG(6), D.self->addr);
    STD_RET(7, OK);
}
N(Reset)
{
    static uint8_t all[WORDS];
    static const State none;
    memset(all, 1, sizeof all);
    copy_state(&D.s, &none, all);
    D.vc_dirty = D.pc_dirty = 1;
    defaults();
    make_buffers(c, ARG(1));
    STD_RET(2, OK);
}
static int film;                                    // set while a film plays: it brings a screen-sized texture for nearly every picture
int rt_film(void) { return __atomic_load_n(&film, __ATOMIC_RELAXED); }
static void present(void)
{
#ifdef LOADING_SCREEN                               // the game shows a few empty pictures long before the first real one: the host's loading screen stays
    static int real;
    if (!real && !D.draws) { logf_("d3d9: frame %u, still empty", ++D.frame); return; }
    real = 1;
#endif
    start_gl();
    uint32_t fb = single(D.back);
    host_gl_present(fb, D.w, D.h);
    forget_all();
    if (++D.frame <= 5 || D.frame % 50 == 0) logf_("d3d9: frame %u, %u draws", D.frame, D.draws);
#ifdef DRAW_TRACE
    trace_frame();
#endif
    static int score;                               // loading in the background draws in between, so no single picture decides
    score = big_upload ? min(score + 2, 16) : max(score - 1, 0);
    big_upload = 0;
    int now = film ? score > 4 : score >= 12;
    if (now != film) logf_("d3d9: frame %u, a film %s", D.frame, now ? "starts" : "ends");
    __atomic_store_n(&film, now, __ATOMIC_RELAXED);
    D.draws = 0;
    bury();
}
N(Present) { present(); STD_RET(5, OK); }
N(chain_present) { present(); STD_RET(6, OK); }
N(GetBackBuffer) { wr32(c->mem, ARG(4), add_ref(D.back)); STD_RET(5, OK); }
N(chain_back) { wr32(c->mem, ARG(3), add_ref(D.back)); STD_RET(4, OK); }
N(GetSwapChain) { wr32(c->mem, ARG(2), add_ref(D.chain)); STD_RET(3, OK); }
N(chain_params) { memcpy(PTR(ARG(1)), D.present, 56); STD_RET(2, OK); }
N(GetNumberOfSwapChains) { STD_RET(1, 1); }
N(GetAvailableTextureMem) { STD_RET(1, 512u << 20); }
N(GetDirect3D) { wr32(c->mem, ARG(1), add_ref(D.d3d)); STD_RET(2, OK); }
N(dev_caps) { STD_RET(2, caps(c, ARG(1))); }
N(dev_mode) { mode(c, ARG(2)); STD_RET(3, OK); }
N(chain_mode) { mode(c, ARG(1)); STD_RET(2, OK); }
N(GetCreationParameters) { uint32_t v[4] = {0, 1, 0x100, 0x40}; memcpy(PTR(ARG(1)), v, 16); STD_RET(2, OK); }
N(SetCursorProperties) { STD_RET(4, OK); }
N(SetCursorPosition) { D.cursor_x = ARG(1); D.cursor_y = ARG(2); STD_RET(4, 0); }
N(ShowCursorD) { uint32_t o = D.shown; D.shown = ARG(1); STD_RET(2, o); }
N(SetGammaRamp) { STD_RET(4, 0); }
N(GetGammaRamp) { for (int i = 0; i < 768; i++) wr16(c->mem, ARG(2) + 2 * i, (i & 255) * 257); STD_RET(3, 0); }
N(GetRasterStatus) { wr32(c->mem, ARG(2), 1); wr32(c->mem, ARG(2) + 4, 0); STD_RET(3, OK); }
N(ValidateDevice) { wr32(c->mem, ARG(1), 1); STD_RET(2, OK); }

N(Direct3DCreate9)
{
    static const Native *const all[] = {vt_d3d, vt_device, vt_texture, vt_cube, vt_volumetex, vt_surface, vt_volume, vt_buffer, vt_decl, vt_shader, vt_state, vt_query, vt_chain};
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++) vtable(all[i]);        // now, before there are several threads
    if (!D.d3d) D.d3d = new_obj(T_D3D, vt_d3d); else add_ref(D.d3d);
    D.d3d->bound = 1;
    logf_("d3d9: Direct3DCreate9(%u)", ARG(0));
    STD_RET(1, D.d3d->addr);
}

// ---------------------------------------------------------------- D3DX
N(D3DXCheckVersion) { STD_RET(2, 1); }
N(D3DXGetVertexShaderProfile) { static uint32_t s; if (!s) s = rt_static("vs_3_0", 7); STD_RET(1, s); }
N(D3DXGetPixelShaderProfile) { static uint32_t s; if (!s) s = rt_static("ps_3_0", 7); STD_RET(1, s); }
static void multiply(Cpu *c, int transpose)
{
    float a[16], b[16], o[16];
    memcpy(a, PTR(ARG(1)), 64); memcpy(b, PTR(ARG(2)), 64);
    for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++)
        o[transpose ? 4 * k + i : 4 * i + k] = a[4 * i] * b[k] + a[4 * i + 1] * b[4 + k] + a[4 * i + 2] * b[8 + k] + a[4 * i + 3] * b[12 + k];
    memcpy(PTR(ARG(0)), o, 64);
    STD_RET(3, ARG(0));
}
N(D3DXMatrixMultiply) { multiply(c, 0); }
N(D3DXMatrixMultiplyTranspose) { multiply(c, 1); }
N(D3DXMatrixTranspose) { float a[16], o[16]; memcpy(a, PTR(ARG(1)), 64); for (int i = 0; i < 16; i++) o[i] = a[i % 4 * 4 + i / 4]; memcpy(PTR(ARG(0)), o, 64); STD_RET(2, ARG(0)); }
static void transform3(Cpu *c, int normal)
{
    float v[3], m[16], o[4];
    memcpy(v, PTR(ARG(1)), 12); memcpy(m, PTR(ARG(2)), 64);
    for (int k = 0; k < 4; k++) o[k] = v[0] * m[k] + v[1] * m[4 + k] + v[2] * m[8 + k] + (normal ? 0 : m[12 + k]);
    memcpy(PTR(ARG(0)), o, normal ? 12 : 16);
    STD_RET(3, ARG(0));
}
N(D3DXVec3Transform) { transform3(c, 0); }
N(D3DXVec3TransformNormal) { transform3(c, 1); }

// ---------------------------------------------------------------- method tables, in the order of d3d9.h; NULL stops with the name
#define M(name, fn) {name, fn}
#define UNK M("QueryInterface", n_QueryInterface), M("AddRef", n_AddRef), M("Release", n_Release)
#define RES UNK, M("GetDevice", n_GetDevice), M("SetPrivateData", n_ret_ok5), M("GetPrivateData", 0), M("FreePrivateData", n_ret_ok2), M("SetPriority", n_ret_ok2), M("GetPriority", n_ret_zero1), \
    M("PreLoad", n_ret_ok1), M("GetType", n_res_type)
#define TEXBASE RES, M("SetLOD", n_tex_set_lod), M("GetLOD", n_tex_get_lod), M("GetLevelCount", n_tex_levels), M("SetAutoGenFilterType", n_ret_ok2), M("GetAutoGenFilterType", 0), M("GenerateMipSubLevels", n_tex_genmips), \
    M("GetLevelDesc", n_tex_desc)
#define DM(n) M("IDirect3DDevice9::" #n, n_##n)
#define DX(n) M("IDirect3DDevice9::" #n, 0)
const Native vt_d3d[] = {UNK, M("RegisterSoftwareDevice", 0), E(GetAdapterCount), E(GetAdapterIdentifier), E(GetAdapterModeCount), E(EnumAdapterModes), E(GetAdapterDisplayMode), E(CheckDeviceType),
    E(CheckDeviceFormat), E(CheckDeviceMultiSampleType), E(CheckDepthStencilMatch), E(CheckDeviceFormatConversion), E(GetDeviceCaps), E(GetAdapterMonitor), E(CreateDevice), {0, 0}};
const Native vt_device[] = {UNK, M("TestCooperativeLevel", n_ret_ok1), DM(GetAvailableTextureMem), M("EvictManagedResources", n_ret_ok1), DM(GetDirect3D), M("GetDeviceCaps", n_dev_caps), M("GetDisplayMode", n_dev_mode),
    DM(GetCreationParameters), DM(SetCursorProperties), DM(SetCursorPosition), M("ShowCursor", n_ShowCursorD), DX(CreateAdditionalSwapChain), DM(GetSwapChain), DM(GetNumberOfSwapChains), DM(Reset), DM(Present),
    DM(GetBackBuffer), DM(GetRasterStatus), M("SetDialogBoxMode", n_ret_ok2), DM(SetGammaRamp), DM(GetGammaRamp), DM(CreateTexture), DM(CreateVolumeTexture), DM(CreateCubeTexture), DM(CreateVertexBuffer),
    DM(CreateIndexBuffer), DM(CreateRenderTarget), DM(CreateDepthStencilSurface), DM(UpdateSurface), DM(UpdateTexture), DM(GetRenderTargetData), DX(GetFrontBufferData), DM(StretchRect), DM(ColorFill),
    DM(CreateOffscreenPlainSurface), DM(SetRenderTarget), DM(GetRenderTarget), DM(SetDepthStencilSurface), DM(GetDepthStencilSurface), M("BeginScene", n_ret_ok1), M("EndScene", n_ret_ok1), DM(Clear),
    DM(SetTransform), DM(GetTransform), DM(MultiplyTransform), DM(SetViewport), DM(GetViewport), DM(SetMaterial), DM(GetMaterial), DM(SetLight), DM(GetLight), DM(LightEnable), DM(GetLightEnable),
    DM(SetClipPlane), DM(GetClipPlane), DM(SetRenderState), DM(GetRenderState), DM(CreateStateBlock), DM(BeginStateBlock), DM(EndStateBlock), M("SetClipStatus", n_ret_ok2), M("GetClipStatus", n_ret_ok2), DM(GetTexture), DM(SetTexture),
    DM(GetTextureStageState), DM(SetTextureStageState), DM(GetSamplerState), DM(SetSamplerState), DM(ValidateDevice), M("SetPaletteEntries", n_ret_ok3), DX(GetPaletteEntries), M("SetCurrentTexturePalette", n_ret_ok2),
    DX(GetCurrentTexturePalette), DM(SetScissorRect), DM(GetScissorRect), M("SetSoftwareVertexProcessing", n_ret_ok2), M("GetSoftwareVertexProcessing", n_ret_zero1), M("SetNPatchMode", n_ret_ok2),
    M("GetNPatchMode", n_ret_float0), DM(DrawPrimitive), DM(DrawIndexedPrimitive), DM(DrawPrimitiveUP), DM(DrawIndexedPrimitiveUP), DX(ProcessVertices), DM(CreateVertexDeclaration), DM(SetVertexDeclaration),
    DM(GetVertexDeclaration), DM(SetFVF), DM(GetFVF), DM(CreateVertexShader), DM(SetVertexShader), DM(GetVertexShader), DM(SetVertexShaderConstantF), DM(GetVertexShaderConstantF), DM(SetVertexShaderConstantI),
    DM(GetVertexShaderConstantI), DM(SetVertexShaderConstantB), DM(GetVertexShaderConstantB), DM(SetStreamSource), DM(GetStreamSource), DM(SetStreamSourceFreq), DM(GetStreamSourceFreq), DM(SetIndices),
    DM(GetIndices), DM(CreatePixelShader), DM(SetPixelShader), DM(GetPixelShader), DM(SetPixelShaderConstantF), DM(GetPixelShaderConstantF), DM(SetPixelShaderConstantI), DM(GetPixelShaderConstantI),
    DM(SetPixelShaderConstantB), DM(GetPixelShaderConstantB), DX(DrawRectPatch), DX(DrawTriPatch), DX(DeletePatch), DM(CreateQuery), {0, 0}};
const Native vt_texture[] = {TEXBASE, M("GetSurfaceLevel", n_tex_surface), M("LockRect", n_tex_lock), M("UnlockRect", n_tex_unlock), M("AddDirtyRect", n_ret_ok2), {0, 0}};
const Native vt_cube[] = {TEXBASE, M("GetCubeMapSurface", n_cube_surface), M("LockRect", n_cube_lock), M("UnlockRect", n_cube_unlock), M("AddDirtyRect", n_ret_ok3), {0, 0}};
const Native vt_volumetex[] = {TEXBASE, M("GetVolumeLevel", n_tex_surface), M("LockBox", n_voltex_lock), M("UnlockBox", n_tex_unlock), M("AddDirtyBox", n_ret_ok2), {0, 0}};
const Native vt_surface[] = {RES, M("GetContainer", n_surf_container), M("GetDesc", n_surf_desc), M("LockRect", n_surf_lock), M("UnlockRect", n_surf_unlock), M("GetDC", 0), M("ReleaseDC", 0), {0, 0}};
const Native vt_volume[] = {UNK, M("GetDevice", n_GetDevice), M("SetPrivateData", n_ret_ok5), M("GetPrivateData", 0), M("FreePrivateData", n_ret_ok2), M("GetContainer", n_surf_container), M("GetDesc", n_surf_desc),
    M("LockBox", n_vol_lock), M("UnlockBox", n_surf_unlock), {0, 0}};
const Native vt_buffer[] = {RES, M("Lock", n_buf_lock), M("Unlock", n_buf_unlock), M("GetDesc", n_buf_desc), {0, 0}};
const Native vt_decl[] = {UNK, M("GetDevice", n_GetDevice), M("GetDeclaration", n_decl_get), {0, 0}};
const Native vt_shader[] = {UNK, M("GetDevice", n_GetDevice), M("GetFunction", n_shader_code), {0, 0}};
const Native vt_state[] = {UNK, M("GetDevice", n_GetDevice), M("Capture", n_state_capture), M("Apply", n_state_apply), {0, 0}};
const Native vt_query[] = {UNK, M("GetDevice", n_GetDevice), M("GetType", n_query_type), M("GetDataSize", n_query_size), M("Issue", n_query_issue), M("GetData", n_query_data), {0, 0}};
const Native vt_chain[] = {UNK, M("Present", n_chain_present), M("GetFrontBufferData", 0), M("GetBackBuffer", n_chain_back), M("GetRasterStatus", 0), M("GetDisplayMode", n_chain_mode), M("GetDevice", n_GetDevice),
    M("GetPresentParameters", n_chain_params), {0, 0}};
const Native natives_d3d[] = {E(Direct3DCreate9), E(D3DXCheckVersion), E(D3DXGetVertexShaderProfile), E(D3DXGetPixelShaderProfile), E(D3DXMatrixMultiply),
    E(D3DXMatrixMultiplyTranspose), E(D3DXMatrixTranspose), E(D3DXVec3Transform), E(D3DXVec3TransformNormal), {0, 0}};
