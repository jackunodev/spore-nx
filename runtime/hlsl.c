// D3DXCompileShader: HLSL to Direct3D 9 bytecode with vkd3d-shader (LGPL-2.1, built by third_party/build_vkd3d.sh).
// Results are kept in user/ShaderCache, as compiling is slow on the Switch.
// The choice of options follows recomp-toolkit's dx/d3dx9_compile.cpp (MIT).
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#if __has_include(<vkd3d_shader.h>)         // build.sh needs -Ithird_party/vkd3d/vkd3d-2.1/include and the library
#define LIBVKD3D_SHADER_SOURCE
#include <vkd3d_shader.h>

enum { OK = 0, INVALIDCALL = 0x8876086c, NOINTERFACE = 0x80004002, FAIL = 0x80004005, OUTOFMEMORY = 0x8007000e };
enum { ROW_MAJOR = 8, COLUMN_MAJOR = 0x10 };                        // D3DXSHADER flags that change the result; the rest are hints
enum { CACHE_VERSION = 1, MAX_MACROS = 64, MAX_CODE = 1 << 20 };    // raise the version whenever the compiler changes

// ---------------------------------------------------------------- ID3DXBuffer: {method table, references, size, 0}, then the data
N(buf_QueryInterface)
{
    static const uint32_t unknown[4] = {0, 0, 0xc0, 0x46000000}, buffer[4] = {0x8ba5fb08, 0x40e25195, 0x980d58ac, 0x02013a9c};
    int known = !memcmp(PTR(ARG(1)), unknown, 16) || !memcmp(PTR(ARG(1)), buffer, 16);
    if (known) __atomic_add_fetch((uint32_t *)PTR(ARG(0) + 4), 1, __ATOMIC_SEQ_CST);
    wr32(c->mem, ARG(2), known ? ARG(0) : 0);
    STD_RET(3, known ? OK : NOINTERFACE);
}
N(buf_AddRef) { STD_RET(1, __atomic_add_fetch((uint32_t *)PTR(ARG(0) + 4), 1, __ATOMIC_SEQ_CST)); }
N(buf_Release)
{
    uint32_t n = __atomic_sub_fetch((uint32_t *)PTR(ARG(0) + 4), 1, __ATOMIC_SEQ_CST);
    if (n > 0xffff) rt_stop(c, "Release of a dead ID3DXBuffer %x", ARG(0));
    if (!n) gm_free(ARG(0));
    STD_RET(1, n);
}
N(buf_GetBufferPointer) { STD_RET(1, ARG(0) + 16); }
N(buf_GetBufferSize) { STD_RET(1, rd32(c->mem, ARG(0) + 8)); }
uint32_t rt_native_at(const Native *n);
static uint32_t new_buffer(const void *data, uint32_t size)
{
    static const Native methods[5] = {{"ID3DXBuffer::QueryInterface", n_buf_QueryInterface}, {"ID3DXBuffer::AddRef", n_buf_AddRef},
        {"ID3DXBuffer::Release", n_buf_Release}, {"ID3DXBuffer::GetBufferPointer", n_buf_GetBufferPointer}, {"ID3DXBuffer::GetBufferSize", n_buf_GetBufferSize}};
    static uint32_t table;
    uint32_t t = __atomic_load_n(&table, __ATOMIC_ACQUIRE);
    if (!t) {                                                       // two threads may both make one, which is harmless
        uint32_t v[5];
        for (int k = 0; k < 5; k++) v[k] = rt_native_at(&methods[k]);
        t = rt_static(v, sizeof v);
        __atomic_store_n(&table, t, __ATOMIC_RELEASE);
    }
    uint32_t a = gm_alloc(16 + size), head[4] = {t, 1, size, 0};
    if (!a) return 0;
    memcpy(g_mem + a, head, 16);
    memcpy(g_mem + a + 16, data, size);
    return a;
}

// ---------------------------------------------------------------- cache: one file per shader, named after a hash of all inputs
typedef struct { uint64_t a, b; } Key;                              // b only guards against two shaders with the same name
static void mix(Key *k, const void *p, size_t n)
{
    for (const uint8_t *s = p; n; n--, s++) { k->a = (k->a ^ *s) * 0x100000001b3; k->b = (k->b ^ *s) * 0x9e3779b97f4a7c15; k->b ^= k->b >> 29; }
}
static void mix_string(Key *k, const char *s) { mix(k, s, strlen(s) + 1); }
typedef struct { uint32_t magic, version; uint64_t b, sum; uint32_t size, zero; } CacheHead;
enum { CACHE_MAGIC = 0x434c5348 };                                  // "HSLC"
static uint64_t checksum(const void *p, uint32_t n) { Key k = {0xcbf29ce484222325, 1}; mix(&k, p, n); return k.a; }
static void cache_path(Key k, char *path, size_t size) { snprintf(path, size, "user/ShaderCache/%016llx.bin", (unsigned long long)k.a); }
static void *cache_load(Key k, uint32_t *size)
{
    char path[64];
    CacheHead h;
    void *code = NULL;
    cache_path(k, path, sizeof path);
    int f = host_open(path, 0);
    if (f < 0) return NULL;
    if (host_pread(f, &h, sizeof h, 0) == sizeof h && h.magic == CACHE_MAGIC && h.version == CACHE_VERSION && h.b == k.b && h.size && h.size <= MAX_CODE &&
        (code = malloc(h.size)) && (host_pread(f, code, h.size, sizeof h) != h.size || checksum(code, h.size) != h.sum)) {
        free(code);                                                 // cut short, for example by a power loss: compile again
        code = NULL;
    }
    host_close(f);
    if (code) *size = h.size;
    return code;
}
static void cache_store(Key k, const void *code, uint32_t size)
{
    char path[64];
    CacheHead h = {CACHE_MAGIC, CACHE_VERSION, k.b, checksum(code, size), size, 0};
    host_mkdir("user/ShaderCache");
    cache_path(k, path, sizeof path);
    int f = host_open(path, HF_WRITE | HF_CREATE | HF_TRUNC);
    if (f < 0) return;
    if (host_pwrite(f, code, size, sizeof h) == size) host_pwrite(f, &h, sizeof h, 0);     // the head last: it makes the file valid
    host_close(f);
}

// ---------------------------------------------------------------- compiler
static void log_lines(const char *what, const char *s, int max)
{
    for (int n = 0; s && *s && n < max; n++) {
        int len = strcspn(s, "\r\n");
        if (len) logf_("hlsl: %s%.*s", what, len > 200 ? 200 : len, s);
        s += len + strspn(s + len, "\r\n");
    }
}
static void vkd3d_log(const char *fmt, va_list v)                   // comes in pieces: "vkd3d:<class>:<channel>:<function> ", then the message
{
    char b[300];
    if (!strncmp(fmt, "vkd3d:", 6)) return;
    vsnprintf(b, sizeof b, fmt, v);
    log_lines("vkd3d: ", b, 4);
}
static int no_include(const char *name, bool local, const char *parent, void *context, struct vkd3d_shader_code *out)
{
    (void)local; (void)parent; (void)context; (void)out;
    logf_("hlsl: #include \"%s\" without an include handler", name);
    return VKD3D_ERROR;
}

// vkd3d writes clip(x) as "texkill r1.x", but the instruction tests the whole register, so stale values in y, z and w would remove
// pixels. Put "mov rN, r1.x" in front, with rN a register the shader does not use. Returns the new size in bytes.
static uint32_t fix_texkill(const uint32_t *in, uint32_t size, uint32_t *out)
{
    enum { MOV = 1, TEXKILL = 65, DEF = 81, DEFI = 48, DEFB = 47, DCL = 31, ALL = 0xf << 16 };
    uint32_t n = size / 4, used = 0, k, o = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) used = used ? 32 - __builtin_clz(used) : 0;       // now the first register above all used ones
        out[0] = in[0];
        for (k = o = 1; k < n && in[k] != 0xffff;) {
            uint32_t op = in[k] & 0xffff, len = 1 + (op == 0xfffe ? in[k] >> 16 & 0x7fff : in[k] >> 24 & 15);
            if (k + len > n) return 0;
            if (pass && op == TEXKILL && (in[k + 1] & ALL) != ALL && used < 32) {
                uint32_t mask = in[k + 1] >> 16 & 15, swizzle = 0;
                for (int c = 0; c < 4; c++) swizzle |= (mask >> c & 1 ? c : __builtin_ctz(mask | 16) & 3) << (16 + 2 * c);
                out[o++] = MOV | 2 << 24;
                out[o++] = 0x80000000 | ALL | used;
                out[o++] = (in[k + 1] & 0xf000ffff) | swizzle;
                out[o++] = in[k];
                out[o++] = 0x80000000 | ALL | used;
                k += len;
                continue;
            }
            if (!pass && op != 0xfffe && op != DEF && op != DEFI && op != DEFB && op != DCL)
                for (uint32_t i = 1; i < len; i++) if (!(in[k + i] & 0x70001800) && in[k + i] >> 31) used |= 1u << (in[k + i] & 31);
            for (uint32_t i = 0; i < len; i++) out[o++] = in[k++];
        }
    }
    out[o++] = 0xffff;
    return 4 * o;
}

N(D3DXCompileShader)
{
    uint32_t src = ARG(0), len = ARG(1), defines = ARG(2), flags = ARG(6), out = ARG(7), errors = ARG(8), from = rd32(c->mem, c->esp);
    if (ARG(3)) rt_stop(c, "D3DXCompileShader with an include handler");
    if (ARG(9)) rt_stop(c, "D3DXCompileShader with a constant table");
    if (errors) wr32(c->mem, errors, 0);
    if (!src || !ARG(4) || !ARG(5) || !out) STD_RET(10, INVALIDCALL);
    wr32(c->mem, out, 0);
    const char *text = PTR(src), *entry = PTR(ARG(4)), *profile = PTR(ARG(5));
    while (len && !text[len - 1]) len--;                            // a terminating zero is not part of the program

    Key key = {0xcbf29ce484222325, 0x84222325cbf29ce4};
    uint32_t order = flags & ROW_MAJOR;
    mix(&key, text, len); mix(&key, &len, 4); mix_string(&key, entry); mix_string(&key, profile); mix(&key, &order, 4);
    struct vkd3d_shader_macro macros[MAX_MACROS];
    unsigned n_macros = 0;
    for (; defines && rd32(c->mem, defines); defines += 8, n_macros++) {
        if (n_macros == MAX_MACROS) rt_stop(c, "D3DXCompileShader with more than %d macros", MAX_MACROS);
        uint32_t value = rd32(c->mem, defines + 4);
        macros[n_macros] = (struct vkd3d_shader_macro){PTR(rd32(c->mem, defines)), value ? PTR(value) : ""};
        mix_string(&key, macros[n_macros].name); mix_string(&key, macros[n_macros].value);
    }

    uint32_t size = 0, a;
    void *cached = cache_load(key, &size);
    if (cached) {
        a = new_buffer(cached, size);
        free(cached);
        wr32(c->mem, out, a);
        STD_RET(10, a ? OK : OUTOFMEMORY);
    }

    const struct vkd3d_shader_compile_option options[] = {{VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_2_1},
        {VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ORDER, order ? VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ROW_MAJOR : VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_COLUMN_MAJOR},
        {VKD3D_SHADER_COMPILE_OPTION_BACKWARD_COMPATIBILITY, VKD3D_SHADER_COMPILE_OPTION_DOUBLE_AS_FLOAT_ALIAS | VKD3D_SHADER_COMPILE_OPTION_BACKCOMPAT_ALLOW_HALF_GLOBALS}};
    struct vkd3d_shader_preprocess_info pre = {.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO, .macros = macros, .macro_count = n_macros, .pfn_open_include = no_include};
    struct vkd3d_shader_hlsl_source_info hlsl = {.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO, .next = &pre, .entry_point = entry,
        .profile = !strncmp(profile, "ps_1_", 5) ? "ps_2_0" : profile};           // as newer versions of D3DX do
    struct vkd3d_shader_compile_info info = {.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO, .next = &hlsl, .source = {text, len}, .source_type = VKD3D_SHADER_SOURCE_HLSL,
        .target_type = VKD3D_SHADER_TARGET_D3D_BYTECODE, .options = options, .option_count = 3, .log_level = VKD3D_SHADER_LOG_WARNING};
    struct vkd3d_shader_code code = {0};
    char *messages = NULL;
    uint64_t t = host_ticks_ns();
    vkd3d_shader_set_log_callback(vkd3d_log);
    int r = vkd3d_shader_compile(&info, &code, &messages);
    // vkd3d uses more temporaries than Microsoft's compiler. The limits of the old models mean nothing here, so ask for more.
    if (r < 0 && messages && strstr(messages, "exceeds limits") && profile[0] && profile[1] == 's' && (profile[3] == '1' || !strcmp(profile + 3, "2_0"))) {
        char *messages2 = NULL;
        hlsl.profile = profile[0] == 'v' ? "vs_2_a" : "ps_2_a";
        r = vkd3d_shader_compile(&info, &code, &messages2);
        if (r < 0) vkd3d_shader_free_messages(messages2);
        else { vkd3d_shader_free_messages(messages); messages = messages2; }
    }
    t = (host_ticks_ns() - t) / 1000000;
    uint32_t *fixed = NULL;
    if (r >= 0 && code.size) {
        fixed = malloc(3 * code.size + 16);
        size = fix_texkill(code.code, code.size, fixed);
        if (!size || size > MAX_CODE) r = -1;
    }
    if (r < 0 || !code.size) {
        free(fixed);
        logf_("hlsl: %s %s with %u bytes of source does not compile (%d), called from %x, flags %x", profile, entry, len, r, from, flags);
        log_lines("", messages, 12);
        char *head = strndup(text, len < 3000 ? len : 3000);
        log_lines("| ", head, 60);
        free(head);
        if (errors) wr32(c->mem, errors, new_buffer(messages && *messages ? messages : "compilation failed", messages && *messages ? strlen(messages) + 1 : 19));
        vkd3d_shader_free_messages(messages);
        vkd3d_shader_free_shader_code(&code);
        STD_RET(10, FAIL);
    }
    logf_("hlsl: %s, %u bytes of source to %u bytes of code in %u ms", profile, len, size, (unsigned)t);
    vkd3d_shader_free_messages(messages);
    vkd3d_shader_free_shader_code(&code);
    cache_store(key, fixed, size);
    a = new_buffer(fixed, size);
    free(fixed);
    wr32(c->mem, out, a);
    STD_RET(10, a ? OK : OUTOFMEMORY);
}
#else
N(D3DXCompileShader) { rt_stop(c, "D3DXCompileShader: built without the HLSL compiler"); }
#endif

const Native natives_hlsl[] = {E(D3DXCompileShader), {0, 0}};
