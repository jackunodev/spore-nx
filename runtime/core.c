// Guest address space, function dispatch, memory allocators and process start.
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>

extern const uint32_t rt_entry, rt_text_lo, rt_text_hi, rt_tls_dir[5];
extern const Native natives_crt[], natives_win[], natives_threads[], natives_files[], natives_user[], natives_d3d[];
extern const Native natives_test[] __attribute__((weak)), natives_hlsl[] __attribute__((weak)), natives_sound[] __attribute__((weak));     // optional parts
static const Native *const all_natives[] = {natives_crt, natives_win, natives_threads, natives_files, natives_user, natives_d3d, natives_hlsl, natives_sound, natives_test};
enum { TABLES = sizeof all_natives / sizeof *all_natives };

uint8_t *g_mem;
uint32_t g_heap_start, g_mem_size;

void logf_(const char *fmt, ...)
{
    char b[1024];
    va_list v;
    va_start(v, fmt);
    vsnprintf(b, sizeof b, fmt, v);
    va_end(v);
    host_log(b);
}

// ---------------------------------------------------------------- dispatch by guest address
static uint32_t *block_first;       // first function at or after each 16-byte block of .text

static GuestFn find_function(uint32_t a)
{
    if (a < rt_text_lo || a >= rt_text_hi) return NULL;
    for (uint32_t i = block_first[(a - rt_text_lo) >> 4]; i < rt_function_count && rt_functions[i].addr <= a; i++)
        if (rt_functions[i].addr == a) return rt_functions[i].fn;
    return NULL;
}

// natives reached by address although the game does not import them
enum { MAX_EXTRA = 1024 };
static const Native *extra[MAX_EXTRA];
static unsigned extra_count;
uint32_t rt_native(const char *name)
{
    uint32_t r = 0;
    host_lock();
    for (int t = 0; t < TABLES && !r; t++)
        for (const Native *n = all_natives[t]; n && n->name && !r; n++)
            if (!strcmp(n->name, name)) {
                unsigned k = 0;
                while (k < extra_count && extra[k] != n) k++;
                if (k == MAX_EXTRA) break;
                if (k == extra_count) extra[extra_count++] = n;
                r = GUEST_THUNKS + 16 * (rt_import_count + k);
            }
    host_unlock();
    return r;
}

#ifdef EMU
void emu_safepoint(void);
#else
#define emu_safepoint()
#endif

uint32_t rt_native_at(const Native *n)          // the same for one entry of a method table
{
    host_lock();
    unsigned k = 0;
    while (k < extra_count && extra[k] != n) k++;
    if (k == MAX_EXTRA) { host_log("STOP: too many native methods"); host_exit(9); }
    if (k == extra_count) extra[extra_count++] = n;
    host_unlock();
    return GUEST_THUNKS + 16 * (rt_import_count + k);
}

void rt_call(Cpu *c, uint32_t t)
{
    emu_safepoint();
    GuestFn f = find_function(t);
    if (f) { f(c); return; }
    uint32_t k = (t - GUEST_THUNKS) >> 4;
    if (t >= GUEST_THUNKS && k < rt_import_count && !(t & 15)) {
        if (rt_imports[k].fn) { rt_imports[k].fn(c); return; }
        logf_("STOP: import not implemented: %s, called from %x, args %x %x %x %x", rt_imports[k].name,
              rd32(c->mem, c->esp), ARG(0), ARG(1), ARG(2), ARG(3));
        host_exit(3);
    }
    if (t >= GUEST_THUNKS && k - rt_import_count < extra_count && !(t & 15)) {
        const Native *n = extra[k - rt_import_count];
        if (!n->fn) rt_stop(c, "method not implemented: %s, args %x %x %x %x", n->name, ARG(0), ARG(1), ARG(2), ARG(3));
        n->fn(c);
        return;
    }
    logf_("STOP: call to unknown address %x, return address %x", t, rd32(c->mem, c->esp));
    host_exit(4);
}

void rt_stop(Cpu *c, const char *fmt, ...)
{
    char b[512];
    va_list v;
    va_start(v, fmt);
    vsnprintf(b, sizeof b, fmt, v);
    va_end(v);
    logf_("STOP: %s, called from %x, thread %u", b, rd32(c->mem, c->esp), rd32(c->mem, c->fs + 0x24));
    host_exit(3);
}

void rt_trap(Cpu *c, uint32_t at, const char *why)
{
    (void)c;
    logf_("STOP: %s at %x", why, at);
    host_exit(5);
}

uint32_t rt_callback(Cpu *c, uint32_t fn, unsigned n, ...)
{
    uint32_t esp = c->esp;
    va_list v;
    va_start(v, n);
    c->esp -= 4 * n;
    for (unsigned i = 0; i < n; i++) wr32(c->mem, c->esp + 4 * i, va_arg(v, uint32_t));
    va_end(v);
    c->esp -= 4;
    wr32(c->mem, c->esp, 0);
    rt_call(c, fn);
    c->esp = esp;                   // the same for cdecl and stdcall callees
    return c->eax;
}

// ---------------------------------------------------------------- memory
static char lock_;
static void lock(void) { while (__atomic_test_and_set(&lock_, __ATOMIC_ACQUIRE)) host_yield(); }
static void unlock(void) { __atomic_clear(&lock_, __ATOMIC_RELEASE); }

enum { PAGE = 0x10000 };
static uint32_t run_len[PAGE];      // length of the allocation starting at each page, 0 if none
static uint8_t page_used[PAGE];
static uint32_t page_hint;

static uint32_t pages_locked(uint32_t size)
{
    uint32_t n = (uint32_t)(((uint64_t)size + PAGE - 1) / PAGE), end = g_mem_size / PAGE, first = g_heap_start / PAGE;
    if (!n || n > end) return 0;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t run = 0;
        for (uint32_t p = pass ? first : page_hint; p < end; p++) {
            run = page_used[p] ? 0 : run + 1;
            if (run == n) {
                uint32_t s = p + 1 - n;
                memset(page_used + s, 1, n);
                run_len[s] = n;
                page_hint = p + 1;
                memset(g_mem + s * PAGE, 0, (size_t)n * PAGE);
                return s * PAGE;
            }
        }
    }
    return 0;
}

static void unpages_locked(uint32_t a)
{
    uint32_t s = a / PAGE;
    if (a % PAGE || !run_len[s]) return;
    memset(page_used + s, 0, run_len[s]);
    run_len[s] = 0;
    if (s < page_hint) page_hint = s;
}

uint32_t gm_pages(uint32_t size) { lock(); uint32_t a = pages_locked(size); unlock(); return a; }
void gm_unpages(uint32_t a, uint32_t size) { (void)size; lock(); unpages_locked(a); unlock(); }

// the allocation containing a, or 0; *size is its length in bytes
uint32_t gm_region(uint32_t a, uint32_t *size)
{
    uint32_t p = a / PAGE;
    if (a >= g_mem_size || !page_used[p]) return 0;
    while (!run_len[p]) p--;
    *size = run_len[p] * PAGE;
    return p * PAGE;
}

// Size classes with free lists; every block has a 16-byte header {size, class, magic, base}.
enum { CLASSES = 60, LARGE = 0xff, MAGIC = 0x5350524d };
static uint32_t free_list[CLASSES], class_size[CLASSES], bump, bump_end;

static void init_classes(void)
{
    uint32_t s = 16;
    for (int k = 0; k < CLASSES; k++) { class_size[k] = s; s += s < 256 ? 16 : (1u << (29 - __builtin_clz(s))); }
}

static uint32_t alloc_locked(uint32_t size, uint32_t *cls)
{
    int k = 0;
    while (k < CLASSES && class_size[k] < size) k++;
    if (k == CLASSES || class_size[k] > 0x8000) { *cls = LARGE; return size > 0xfff00000u ? 0 : pages_locked(size + 16); }
    *cls = k;
    uint32_t b = free_list[k];
    if (b) { free_list[k] = rd32(g_mem, b); return b; }
    uint32_t need = class_size[k] + 16;
    if (bump_end - bump < need) {
        bump = pages_locked(16 * PAGE);
        if (!bump) { bump_end = 0; return 0; }
        bump_end = bump + 16 * PAGE;
    }
    b = bump;
    bump += need;
    return b;
}

uint32_t gm_alloc(uint32_t size)
{
    uint32_t cls;
    lock();
    uint32_t b = alloc_locked(size ? size : 1, &cls);
    unlock();
    if (!b) { logf_("guest heap exhausted, request %u", size); return 0; }
    wr32(g_mem, b, size); wr32(g_mem, b + 4, cls); wr32(g_mem, b + 8, MAGIC); wr32(g_mem, b + 12, b);
    return b + 16;
}

uint32_t gm_alloc_aligned(uint32_t size, uint32_t align)
{
    if (align <= 16) return gm_alloc(size);
    uint32_t a = gm_alloc(size + align);
    if (!a) return 0;
    uint32_t r = (a + align - 1) & -align;
    if (r != a) {                   // copy the header; its last word leads back to the block
        memcpy(g_mem + r - 16, g_mem + a - 16, 16);
        wr32(g_mem, r - 16, size);
    }
    return r;
}

uint32_t gm_size(uint32_t a) { return rd32(g_mem, a - 16); }

void gm_free(uint32_t a)
{
    if (!a) return;
    if (rd32(g_mem, a - 8) != MAGIC) { logf_("STOP: free of a bad pointer %x", a); host_exit(6); }
    uint32_t b = rd32(g_mem, a - 4), cls = rd32(g_mem, a - 12);
    wr32(g_mem, a - 8, 0);
    lock();
    if (cls == LARGE) unpages_locked(b);
    else { wr32(g_mem, b, free_list[cls]); free_list[cls] = b; }
    unlock();
}

// ---------------------------------------------------------------- start
static uint32_t data_top = GUEST_DATA;
uint32_t rt_static(const void *p, uint32_t n)      // small permanent guest data
{
    uint32_t len = n;
    n = (n + 15) & ~15u;
    uint32_t a = __atomic_fetch_add(&data_top, n, __ATOMIC_SEQ_CST);
    if (a + n > GUEST_STACK) { host_log("STOP: guest static data full"); host_exit(9); }
    if (p) memcpy(g_mem + a, p, len);
    return a;
}

static Cpu main_cpu __attribute__((aligned(16)));

void rt_init(uint8_t *mem, uint32_t size, uint32_t image_size)
{
    g_mem = mem;
    g_mem_size = size;
    g_heap_start = (GUEST_IMAGE + image_size + 2 * PAGE - 1) & -PAGE;
    page_hint = g_heap_start / PAGE;
    init_classes();

    uint32_t blocks = ((rt_text_hi - rt_text_lo) >> 4) + 1, i = 0;
    block_first = malloc(blocks * sizeof *block_first);
    for (uint32_t b = 0; b < blocks; b++) {
        while (i < rt_function_count && rt_functions[i].addr < rt_text_lo + 16 * b) i++;
        block_first[b] = i;
    }

    unsigned have = 0;
    for (unsigned k = 0; k < rt_import_count; k++) {
        ImportEntry *e = &rt_imports[k];
        for (int t = 0; t < TABLES && !e->fn; t++)
            for (const Native *n = all_natives[t]; n && n->name; n++)
                if (!strcmp(n->name, strchr(n->name, '!') ? e->name : strchr(e->name, '!') + 1)) { e->fn = n->fn; break; }
        have += e->fn != NULL;
        wr32(mem, e->iat, GUEST_THUNKS + 16 * k);
        if (strstr(e->name, "!_acmdln"))            // variables, not functions
            wr32(mem, e->iat, rt_static((uint32_t[]){rt_static("SporeApp.exe", 13)}, 4));
        else if (strstr(e->name, "!_adjust_fdiv"))
            wr32(mem, e->iat, rt_static((uint32_t[]){0}, 4));
    }
    logf_("runtime: %u functions, %u of %u imports implemented, heap from %x to %x", rt_function_count, have, rt_import_count,
          g_heap_start, g_mem_size);
}

void rt_thread_block(uint32_t tib, uint32_t lo, uint32_t hi, uint32_t tid)
{
    uint8_t *m = g_mem;
    wr32(m, tib, 0xffffffff);                       // end of the exception handler chain
    wr32(m, tib + 4, hi);
    wr32(m, tib + 8, lo);
    wr32(m, tib + 0x18, tib);
    wr32(m, tib + 0x20, 1000);                      // process and thread id
    wr32(m, tib + 0x24, tid);
    uint32_t n = rt_tls_dir[1] - rt_tls_dir[0], block = gm_alloc(n + rt_tls_dir[4] + 16), array = gm_alloc(256);
    memcpy(m + block, m + rt_tls_dir[0], n);
    memset(m + block + n, 0, rt_tls_dir[4]);
    wr32(m, array, block);
    wr32(m, tib + 0x2c, array);
}

void rt_tls_callbacks(Cpu *c, uint32_t reason)
{
    for (uint32_t cb = rt_tls_dir[3]; cb && rd32(c->mem, cb); cb += 4) rt_callback(c, rd32(c->mem, cb), 3, GUEST_IMAGE, reason, 0);
}

Cpu *rt_prepare(void)              // main thread state just before the entry point runs
{
    Cpu *c = &main_cpu;
    c->mem = g_mem;
    c->esp = GUEST_STACK_TOP - 0x100;
    c->cw = 0x27f;
    c->mxcsr = 0x1f80;
    c->fs = GUEST_TIB;
    wr32(g_mem, rt_tls_dir[2], 0);
    rt_thread_block(GUEST_TIB, GUEST_STACK, GUEST_STACK_TOP, 1);
    return c;
}

void rt_boot(void)
{
    Cpu *c = rt_prepare();
    rt_tls_callbacks(c, 1);
    c->esp -= 4;
    wr32(c->mem, c->esp, 0);
    rt_call(c, rt_entry);
    logf_("entry point returned %x", c->eax);
}

// WinMain, wrapped at link time
void __real_f_00f489e0(Cpu *c);
static int stop_at_winmain;
void rt_stop_at_winmain(void) { stop_at_winmain = 1; }      // for tools/bootcmp.py
void __wrap_f_00f489e0(Cpu *c)
{
    logf_("WinMain reached: instance %x, command line \"%s\", show %u", ARG(0), (char *)PTR(ARG(2)), ARG(3));
    if (stop_at_winmain) host_exit(0);
    __real_f_00f489e0(c);
}
