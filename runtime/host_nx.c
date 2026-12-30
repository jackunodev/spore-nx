// Host services on the Switch: guest memory from the heap, log, picture, controller.
// Host threads: main (console, errors, leaving), input (60 Hz), log (writes the log and the program cache twice a second).
// Core 0 belongs to the game's main thread; its other threads share cores 1 and 2.
#include "runtime.h"
#include "gl.h"
#include "present.h"
#include "input.h"
#include "files_nx.h"
#include "progcache.h"
#include <EGL/egl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <switch.h>
#include <time.h>

#define HOME "/switch/sporeport/"
enum { SCREEN_W = 1280, SCREEN_H = 720, GAME_PRIORITY = 0x3b };     // 0x3b is the one at which threads on the same core take turns
extern const uint32_t rt_image_size;
extern FsFileSystem *sd;                             // files_nx.c
static Handle main_handle;
static int done, exit_code, console_open, console_wanted = 1, leaving, left;
static char fatal[1000];                            // the reason for stopping, shown on screen

// ---------------------------------------------------------------- log: collected in memory, written by the log thread
enum { LOG_SIZE = 1 << 18 };
static char log_text[LOG_SIZE];                     // ring
static uint32_t log_top, log_written, log_shown;    // positions that only grow
static Mutex log_lock, log_file_lock;
static FsFile log_file;
static int log_ok;
static s64 log_size;

void host_log(const char *s)
{
    char t[32];
    uint32_t n = strlen(s), ms = host_ticks_ns() / 1000000;
    if (n > 8000) n = 8000;
    int k = snprintf(t, sizeof t, "[%5u.%03u] ", ms / 1000, ms % 1000);
    // full only when lines come faster than the card takes them: wait a little, then give up old text
    for (int i = 0; i < 100 && log_top - __atomic_load_n(&log_written, __ATOMIC_ACQUIRE) + n + 64 > LOG_SIZE; i++) svcSleepThread(10000000);
    mutexLock(&log_lock);
    uint32_t at = log_top;
    for (int i = 0; i < k; i++) log_text[at++ % LOG_SIZE] = t[i];
    for (uint32_t i = 0; i < n; i++) log_text[at++ % LOG_SIZE] = s[i];
    log_text[at++ % LOG_SIZE] = '\n';
    __atomic_store_n(&log_top, at, __ATOMIC_RELEASE);
    if (!fatal[0] && !strncmp(s, "STOP", 4)) snprintf(fatal, sizeof fatal, "%s", s);
    mutexUnlock(&log_lock);
}
static void open_log(void)
{
    fsFsDeleteFile(sd, HOME "log_old.txt");
    fsFsRenameFile(sd, HOME "log.txt", HOME "log_old.txt");
    fsFsCreateFile(sd, HOME "log.txt", 0, 0);
    log_ok = R_SUCCEEDED(fsFsOpenFile(sd, HOME "log.txt", FsOpenMode_Write | FsOpenMode_Append, &log_file));
}
static void write_log(void)                         // with log_file_lock held
{
    uint32_t top = __atomic_load_n(&log_top, __ATOMIC_ACQUIRE);
    if (top - log_written > LOG_SIZE) log_written = top - LOG_SIZE;
    while (log_written != top) {
        uint32_t from = log_written % LOG_SIZE, n = top - log_written;
        if (n > LOG_SIZE - from) n = LOG_SIZE - from;
        if (log_ok && R_SUCCEEDED(fsFileWrite(&log_file, log_size, log_text + from, n, FsWriteOption_Flush))) log_size += n;
        __atomic_store_n(&log_written, log_written + n, __ATOMIC_RELEASE);
    }
}
static int log_tail(char *out, uint32_t size)       // whole lines from the end
{
    uint32_t top = __atomic_load_n(&log_top, __ATOMIC_ACQUIRE), n = top < size - 1 ? top : size - 1;
    for (uint32_t i = 0; i < n; i++) out[i] = log_text[(top - n + i) % LOG_SIZE];
    out[n] = 0;
    char *line = n < top ? strchr(out, '\n') : NULL;
    if (line) memmove(out, line + 1, strlen(line));
    return strlen(out);
}

static void (*background[8])(void);
void host_background(void (*fn)(void))
{
    static int n;
    int k = __atomic_fetch_add(&n, 1, __ATOMIC_RELAXED);
    if (k < 8) __atomic_store_n(&background[k], fn, __ATOMIC_RELEASE);
}
static void log_thread(void *unused)
{
    (void)unused;
    for (int last = 0; !last;) {
        for (int i = 0; i < 25 && !__atomic_load_n(&leaving, __ATOMIC_ACQUIRE); i++) svcSleepThread(20000000);
        last = __atomic_load_n(&leaving, __ATOMIC_ACQUIRE);
        mutexLock(&log_file_lock);
        write_log();
        mutexUnlock(&log_file_lock);
        nx_files_flush(last);
        for (int i = 0; i < 8; i++) { void (*fn)(void) = __atomic_load_n(&background[i], __ATOMIC_ACQUIRE); if (fn) fn(); }
    }
    mutexLock(&log_file_lock);
    write_log();
    mutexUnlock(&log_file_lock);
    __atomic_store_n(&left, 1, __ATOMIC_RELEASE);
}

void host_exit(int code)                            // ends the calling thread; the main thread does the rest
{
    logf_("finished with code %d", code);
    exit_code = code;
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    if (threadGetCurHandle() == main_handle) for (;;) svcSleepThread(1000000000);
    threadExit();
}
uint64_t host_ticks_ns(void) { return armTicksToNs(armGetSystemTick()); }
uint64_t host_time_unix(void) { return time(NULL); }

// ---------------------------------------------------------------- crashes
// Offsets count from the start of the program: aarch64-none-elf-addr2line -f -e build/sporeport.elf 0xOFFSET
extern char _start[];
u8 __nx_exception_stack[0x8000] __attribute__((aligned(16)));
u64 __nx_exception_stack_size = sizeof __nx_exception_stack;

static int readable(u64 a, u64 n)
{
    MemoryInfo m;
    u32 page;
    return !(a & 7) && R_SUCCEEDED(svcQueryMemory(&m, &page, a)) && m.perm & Perm_R && a + n <= m.addr + m.size;
}
static const char *place(u64 a, char b[48])
{
    if (g_mem && a - (u64)g_mem < g_mem_size) snprintf(b, 48, "guest %x", (unsigned)(a - (u64)g_mem));
    else if (a - (u64)_start < 256u << 20) snprintf(b, 48, "+0x%llx", (unsigned long long)(a - (u64)_start));
    else snprintf(b, 48, "%llx", (unsigned long long)a);
    return b;
}
void __libnx_exception_handler(ThreadExceptionDump *x)
{
    static int busy;
    char a[48], b[48], d[48], t[600];
    if (__atomic_exchange_n(&busy, 1, __ATOMIC_ACQ_REL)) for (;;) svcSleepThread(1000000000);      // a second thread failed too: keep the first report
    u32 kind = x->esr >> 26;       // exception class of the ARM architecture
    snprintf(t, sizeof t, "STOP: crash %x (%s) at %s, called from %s, address %s", x->error_desc,
             kind == 0x18 ? "register the system does not allow, or a cache instruction" : kind == 0x20 ? "jump to a bad address" : kind == 0x24 ? ((x->esr & 0x3f) == 0x21 ? "unaligned atomic access" : "bad memory access") :
             kind == 0x3c ? "deliberate stop, usually after a null pointer" : kind == 0x22 || kind == 0x26 ? "misaligned program counter or stack" : !kind ? "unknown instruction" : "exception",
             place(x->pc.x, a), place(x->lr.x, b), place(x->far.x, d));
    host_log(t);
    logf_("  esr %x, stack pointer %llx, guest memory at %llx, program at %llx", x->esr, (unsigned long long)x->sp.x, (unsigned long long)g_mem, (unsigned long long)_start);
    for (int i = 0; i < 29; i += 4) {
        int n = snprintf(t, sizeof t, " ");
        for (int k = i; k < i + 4 && k < 29; k++) n += snprintf(t + n, sizeof t - n, " x%d %s", k, place(x->cpu_gprs[k].x, a));
        host_log(t);
    }
    u64 fp = x->fp.x;
    int n = snprintf(t, sizeof t, "  calls:");
    for (int i = 0; i < 40 && readable(fp, 16) && n < 550; i++) {
        u64 next = ((u64 *)fp)[0];
        n += snprintf(t + n, sizeof t - n, " %s", place(((u64 *)fp)[1], a));
        if (next <= fp) break;
        fp = next;
    }
    host_log(t);
    // the failed thread may hold any lock, so this waits only for a while
    int have = 0;
    for (int i = 0; i < 200 && !(have = mutexTryLock(&log_file_lock)); i++) svcSleepThread(10000000);
    write_log();
    if (have) mutexUnlock(&log_file_lock);
    if (threadGetCurHandle() == main_handle) return;    // nobody left to show it: the system reports the crash
    exit_code = 11;
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    for (;;) svcSleepThread(1000000000);
}

// ---------------------------------------------------------------- threads
static Mutex kernel_lock;
static CondVar kernel_wake;
void host_lock(void) { mutexLock(&kernel_lock); }
void host_unlock(void) { mutexUnlock(&kernel_lock); }
void host_wait(uint64_t deadline)
{
    uint64_t now = host_ticks_ns();
    if (deadline == UINT64_MAX) condvarWait(&kernel_wake, &kernel_lock);
    else if (deadline > now) condvarWaitTimeout(&kernel_wake, &kernel_lock, deadline - now);
}
void host_wake(void) { condvarWakeAll(&kernel_wake); }
void host_yield(void) { svcSleepThread(YieldType_ToAnyThread); }

typedef struct Start { void (*fn)(void *); void *arg; int ended; struct Start *next; Thread t; } Start;
static void thread_entry(void *p) { Start *s = p; s->fn(s->arg); __atomic_store_n(&s->ended, 1, __ATOMIC_RELEASE); }
int host_thread(void (*fn)(void *), void *arg, uint32_t stack)
{
    static Start *all;
    static Mutex lock;
    static unsigned count;
    Start *s = calloc(1, sizeof *s);
    if (!s) return 0;
    s->fn = fn;
    s->arg = arg;
    mutexLock(&lock);
    for (Start **p = &all, *o; (o = *p);) {         // give back the stacks and handles of threads that have ended
        if (!__atomic_load_n(&o->ended, __ATOMIC_ACQUIRE)) { p = &o->next; continue; }
        *p = o->next;
        threadWaitForExit(&o->t);
        threadClose(&o->t);
        free(o);
    }
    int core = 1 + count++ % 2;
    // translated functions use larger frames than the originals
    Result r = threadCreate(&s->t, thread_entry, s, NULL, ((size_t)stack * 4 + 0xfff) & ~0xffful, GAME_PRIORITY, core);
    if (R_SUCCEEDED(r)) {
        svcSetThreadCoreMask(s->t.handle, core, 1 << 1 | 1 << 2);       // may move between the two, never to the main thread's core
        r = threadStart(&s->t);
        if (R_FAILED(r)) threadClose(&s->t);
    }
    if (R_SUCCEEDED(r)) { s->next = all; all = s; } else free(s);
    mutexUnlock(&lock);
    if (R_FAILED(r)) logf_("cannot create a thread: error %x", r);
    return R_SUCCEEDED(r);
}

// ---------------------------------------------------------------- picture
// Mesa here is linked in and built without its disk cache, which also switches off program binaries: it announces no formats
// and never fills in the driver id it stores in each binary (stack garbage, so loading would always refuse). The two functions
// below repair that. They take effect with -Wl,--wrap=st_init_limits,--wrap=st_get_program_binary_driver_sha1.
// 2284 is the offset of gl_constants::NumProgramBinaryFormats in devkitPro's Mesa 20.1; host_gl_start checks the outcome.
extern void __real_st_init_limits(void *screen, void *constants, void *extensions) __attribute__((weak));
static int *binary_formats;
void __wrap_st_init_limits(void *screen, void *constants, void *extensions)
{
    __real_st_init_limits(screen, constants, extensions);
    int *n = (int *)((char *)constants + 2284);
    if (!*n) { *n = 1; binary_formats = n; }
}
void __wrap_st_get_program_binary_driver_sha1(void *context, uint8_t *id) { (void)context; memset(id, 0x53, 20); }

const char *gl_load(void);
static EGLDisplay display;
static EGLSurface surface;
static Mutex present_lock;
static int present_off;
static uint64_t last_picture;                       // when, 0 before the first

static int gl_failed(const char *what)
{
    snprintf(fatal, sizeof fatal, "STOP: OpenGL: %s, error %x", what, eglGetError());
    host_log(fatal);
    return 0;
}
static EGLConfig config;
static EGLContext context;
static int take_window(void)
{
    // the loading screen owns the window's buffers until the main thread closes it
    __atomic_store_n(&console_wanted, 0, __ATOMIC_RELEASE);
    while (__atomic_load_n(&console_open, __ATOMIC_ACQUIRE)) svcSleepThread(1000000);
    NWindow *window = nwindowGetDefault();
    nwindowSetDimensions(window, SCREEN_W, SCREEN_H);       // docked too: the system enlarges the picture
    surface = eglCreateWindowSurface(display, config, window, NULL);
    if (surface == EGL_NO_SURFACE) return gl_failed("no window surface");
    if (!eglMakeCurrent(display, surface, surface, context)) return gl_failed("context cannot be used");
    eglSwapInterval(display, 1);                    // three buffers, so a late frame does not cost a whole extra one
    return 1;
}
int host_gl_start(void)                             // without the window: the game draws into textures long before its first picture
{
    // An empty file "fast" turns off error checks inside Mesa, which saves time in every call but hides mistakes.
    FsDirEntryType type;
    if (R_SUCCEEDED(fsFsGetEntryType(sd, HOME "fast", &type))) { setenv("MESA_NO_ERROR", "1", 1); host_log("OpenGL error checks are off"); }

    static const EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    static const EGLint version[] = {EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 3, EGL_NONE};
    EGLint n = 0;
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, NULL, NULL)) return gl_failed("no display");
    if (!eglBindAPI(EGL_OPENGL_API)) return gl_failed("desktop OpenGL is missing");
    if (!eglChooseConfig(display, want, &config, 1, &n) || n < 1) return gl_failed("no window format");
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    if (context == EGL_NO_CONTEXT) return gl_failed("no 4.3 core context");
    if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context) && !take_window()) return 0;
    const char *missing = gl_load();
    if (missing) { logf_("STOP: OpenGL function %s is missing", missing); return 0; }
    logf_("OpenGL %s on %s", (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER));

    static const char *const names[] = {"GL_EXT_texture_sRGB_decode", "GL_EXT_texture_compression_s3tc", "GL_EXT_texture_sRGB", "GL_EXT_texture_filter_anisotropic"};
    int count = 0, have[4] = {0}, formats = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (int i = 0; i < count; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, i);
        for (int k = 0; e && k < 4; k++) if (!strcmp(e, names[k])) have[k] = 1;
    }
    for (int k = 0; k < 4; k++) if (!have[k]) logf_("OpenGL: %s is missing, pictures will be wrong", names[k]);
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
    if (binary_formats && formats != 1) { *binary_formats = 0; host_log("this Mesa is laid out differently: no program cache"); }
    while (glGetError()) ;
    return 1;
}
void host_gl_present(unsigned framebuffer, int w, int h)
{
    static unsigned frames;
    if (!surface) {
        if (!take_window()) host_exit(10);
        void (*draw_buffer)(uint32_t) = (void (*)(uint32_t))eglGetProcAddress("glDrawBuffer");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (draw_buffer) draw_buffer(GL_BACK);      // the context began without a window, so it may point nowhere
    }
    mutexLock(&present_lock);
    if (!present_off) {
        draw_picture(framebuffer, w, h, 0, SCREEN_W, SCREEN_H, 1);
        if (frames < 3) { uint32_t e = glGetError(); if (e) logf_("present: OpenGL error %x", e); }
        if (!eglSwapBuffers(display, surface) && frames < 3) logf_("present: swap failed, error %x", eglGetError());
    }
    mutexUnlock(&present_lock);
    __atomic_store_n(&last_picture, host_ticks_ns(), __ATOMIC_RELEASE);
    if (!frames++) {
        struct mallinfo m = mallinfo();
        logf_("first picture; %u MB of native memory in use", (unsigned)((size_t)m.uordblks >> 20));
    }
}

// ---------------------------------------------------------------- controller and touch screen
static void ask_text(const char *now, int longest)  // the console's own keyboard; the game goes on behind it
{
    static char out[1100];
    static const InPad nothing;
    SwkbdConfig k;
    in_poll(&nothing, host_ticks_ns());             // lets go of everything
    Result r = swkbdCreate(&k, 0);
    if (R_FAILED(r)) { logf_("keyboard: error %x", r); return; }
    swkbdConfigMakePresetDefault(&k);
    swkbdConfigSetInitialText(&k, now);
    swkbdConfigSetInitialCursorPos(&k, 1);          // at the end
    swkbdConfigSetStringLenMax(&k, longest);
    swkbdConfigSetReturnButtonFlag(&k, 0);
    r = swkbdShow(&k, out, sizeof out);
    swkbdClose(&k);
    if (R_SUCCEEDED(r)) in_text(out);
    else logf_("keyboard: closed, %x", r);          // also when the player cancels
}
static void input_thread(void *unused)              // a thread of its own: passing messages on needs a lock a stopped game may still hold
{
    (void)unused;
    static const struct { u64 from; uint32_t to; } map[] = {{HidNpadButton_A, PAD_A}, {HidNpadButton_B, PAD_B}, {HidNpadButton_X, PAD_X}, {HidNpadButton_Y, PAD_Y},
        {HidNpadButton_L, PAD_L}, {HidNpadButton_R, PAD_R}, {HidNpadButton_ZL, PAD_ZL}, {HidNpadButton_ZR, PAD_ZR}, {HidNpadButton_Plus, PAD_PLUS}, {HidNpadButton_Minus, PAD_MINUS},
        {HidNpadButton_Up, PAD_UP}, {HidNpadButton_Down, PAD_DOWN}, {HidNpadButton_Left, PAD_LEFT}, {HidNpadButton_Right, PAD_RIGHT}, {HidNpadButton_StickL, PAD_LSTICK}, {HidNpadButton_StickR, PAD_RSTICK}};
    PadState pad;
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();
    while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE) && !__atomic_load_n(&leaving, __ATOMIC_ACQUIRE)) {
        InPad p = {0};
        HidTouchScreenState t = {0};
        padUpdate(&pad);
        u64 b = padGetButtons(&pad);
        for (unsigned i = 0; i < sizeof map / sizeof *map; i++) if (b & map[i].from) p.buttons |= map[i].to;
        HidAnalogStickState l = padGetStickPos(&pad, 0), r = padGetStickPos(&pad, 1);
        p.lx = l.x / 32767.f; p.ly = l.y / 32767.f; p.rx = r.x / 32767.f; p.ry = r.y / 32767.f;
        if (hidGetTouchScreenStates(&t, 1) && t.count > 0) { p.touch = 1; p.tx = t.touches[0].x; p.ty = t.touches[0].y; }
        in_poll(&p, host_ticks_ns());
        char text[1100];
        int longest;
        if (in_wants_text(text, sizeof text, &longest)) ask_text(text, longest);
        svcSleepThread(16666667);
    }
}

// ---------------------------------------------------------------- start and end
static void game_thread(void *mem_size)
{
    uint64_t t = host_ticks_ns();
    int f = host_open("image.bin", 0);
    if (f < 0) { host_log("STOP: image.bin not found in /switch/sporeport"); host_exit(1); }
    int64_t n = host_fsize(f) == rt_image_size ? host_pread(f, g_mem + GUEST_IMAGE, rt_image_size, 0) : 0;
    host_close(f);
    if (n != rt_image_size) { host_log("STOP: image.bin belongs to another build"); host_exit(1); }
    logf_("image loaded, %u ms", (unsigned)((host_ticks_ns() - t) / 1000000));
    rt_init(g_mem, (uint32_t)(uintptr_t)mem_size, rt_image_size);
    rt_boot();
    host_exit(0);
}
static void show_log(void)                          // new text on the console
{
    uint32_t top = __atomic_load_n(&log_top, __ATOMIC_ACQUIRE);
    if (log_shown == top) return;
    if (top - log_shown > 8192) log_shown = top - 8192;
    for (; log_shown != top; log_shown++) putchar(log_text[log_shown % LOG_SIZE]);
    fflush(stdout);
    consoleUpdate(NULL);
}
static void show_loading(uint64_t since)            // until the game draws: proof that something happens. 80 x 45 characters
{
    enum { LINES = 30 };
    static char tail[LINES * 100];
    static unsigned turn;
    unsigned s = (host_ticks_ns() - since) / 1000000000, k = turn++ % 40;
    char bar[41];
    for (int i = 0; i < 40; i++) bar[i] = (i + 40 - k) % 40 < 8 ? '#' : '.';
    bar[40] = 0;
    printf("\x1b[2J\x1b[2;3H\x1b[1mSPORE is loading\x1b[0m   %u:%02u\x1b[4;3H[%s]\x1b[6;3HRead %llu MB, written %llu KB, %u requests to the SD card\x1b[7;3HThe first start takes longest. If the bar stops moving, something is wrong.\n\n", s / 60, s % 60, bar,
        (unsigned long long)(__atomic_load_n(&nx_files.read, __ATOMIC_RELAXED) >> 20), (unsigned long long)(__atomic_load_n(&nx_files.written, __ATOMIC_RELAXED) >> 10), __atomic_load_n(&nx_files.requests, __ATOMIC_RELAXED));
    log_tail(tail, sizeof tail);
    int lines = 0;
    char *from = tail + strlen(tail);
    while (from > tail && lines <= LINES) if (*--from == '\n') lines++;
    if (from > tail || *from == '\n') from++;
    for (char *p = strtok(from, "\n"); p; p = strtok(NULL, "\n")) printf("  %.76s\n", p);
    fflush(stdout);
    consoleUpdate(NULL);
}
// No picture for some seconds: what is the game's main thread doing? It is halted for a moment to look at its calls.
static void report_stall(Thread *game, uint64_t now, uint64_t since)
{
    static ThreadContext x;
    char t[600], a[48];
    if (!envIsSyscallHinted(0x32) || !envIsSyscallHinted(0x33)) return;
    if (R_FAILED(threadPause(game))) return;
    Result r = threadDumpContext(&x, game);
    int n = 0;
    if (R_SUCCEEDED(r)) {                           // no locks may be needed here: the halted thread could hold them
        n = snprintf(t, sizeof t, " %s", place(x.pc.x, a));
        n += snprintf(t + n, sizeof t - n, " (%s)", place(x.lr, a));
        u64 fp = x.fp;
        for (int i = 0; i < 40 && readable(fp, 16) && n < 540; i++) {
            u64 next = ((u64 *)fp)[0];
            n += snprintf(t + n, sizeof t - n, " %s", place(((u64 *)fp)[1], a));
            if (next <= fp) break;
            fp = next;
        }
    }
    threadResume(game);
    logf_("no picture for %u s; card: %u requests, read %llu KB, written %llu KB; main thread at%s", (unsigned)((now - since) / 1000000000), nx_files.requests,
        (unsigned long long)(nx_files.read >> 10), (unsigned long long)(nx_files.written >> 10), n ? t : " (unknown)");
}
static void wait_for_plus(PadState *pad)
{
    printf("\nPress + to leave.\n");
    fflush(stdout);
    consoleUpdate(NULL);
    while (appletMainLoop()) {
        padUpdate(pad);
        if (padGetButtonsDown(pad) & HidNpadButton_Plus) break;
        svcSleepThread(16000000);
    }
}
static void show_error(PadState *pad)               // after the picture has replaced the console
{
    static char details[0x700];
    static union { ErrorApplicationConfig app; ErrorSystemConfig system; } c;
    char text[1200];
    AppletType kind = appletGetAppletType();
    snprintf(text, sizeof text, "%s\n\nThe log is in /switch/sporeport/log.txt", fatal[0] ? fatal : "The game stopped.");
    log_tail(details, sizeof details);
    Result r;
    if (kind == AppletType_Application || kind == AppletType_SystemApplication) {      // the other kinds must use the system's variant
        r = errorApplicationCreate(&c.app, text, details);
        if (R_SUCCEEDED(r)) { errorApplicationSetNumber(&c.app, exit_code); r = errorApplicationShow(&c.app); }
    } else {
        r = errorSystemCreate(&c.system, text, details);
        if (R_SUCCEEDED(r)) r = errorSystemShow(&c.system);
    }
    if (R_SUCCEEDED(r)) return;
    // no error window: take the screen away from OpenGL and use the console again
    logf_("error window failed: %x", r);
    for (int i = 0; i < 100 && !mutexTryLock(&present_lock); i++) svcSleepThread(10000000);
    present_off = 1;                                // the lock stays taken
    nwindowReleaseBuffers(nwindowGetDefault());
    if (!consoleInit(NULL)) return;
    printf("%s\n%s", text, details);
    wait_for_plus(pad);
}
static void leave(void)
{   // Game threads cannot be stopped safely and must not outlive this program's code, so the whole process ends: back to the HOME menu.
    __atomic_store_n(&leaving, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 300 && !__atomic_load_n(&left, __ATOMIC_ACQUIRE); i++) svcSleepThread(10000000);
    serviceDispatch(appletGetServiceSession_SelfController(), 0);       // Exit
    svcSleepThread(5000000000);
    svcExitProcess();
}

int main(int argc, char **argv)
{
    static Thread game, input, logger;
    PadState pad;
    main_handle = threadGetCurHandle();
    sd = fsdevGetDeviceFileSystem("sdmc");
    consoleInit(NULL);
    console_open = 1;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    if (!sd) { printf("No SD card\n"); wait_for_plus(&pad); consoleExit(NULL); return 0; }
    open_log();
    host_mkdir("user");
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);

    // The game gets up to 1536 MB. What stays free holds textures, buffers and Mesa itself, thread stacks and file buffers.
    enum { NATIVE = 900, SMALLEST = 512, LARGEST = 1536 };
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    logf_("SporeNX, built " __DATE__ " " __TIME__ ", started from %s", argc > 0 && argv && argv[0] ? argv[0] : "?");
    logf_("%u MB for this process, %u MB in use", (unsigned)(total >> 20), (unsigned)(used >> 20));
    long mb = (long)(total >> 20) - NATIVE;
    if (mb > LARGEST) mb = LARGEST;
    for (mb &= ~63; mb >= SMALLEST && !(g_mem = aligned_alloc(0x200000, (size_t)mb << 20)); mb -= 64) ;
    int log_runs = R_SUCCEEDED(threadCreate(&logger, log_thread, NULL, NULL, 0x20000, GAME_PRIORITY, 1)) && R_SUCCEEDED(threadStart(&logger));
    if (log_runs) svcSetThreadCoreMask(logger.handle, 1, 1 << 1 | 1 << 2); else left = 1;
    if (!g_mem) { host_log("STOP: not enough memory. Start the homebrew menu through a game (hold R), not through the album."); done = 1; }
    else {
        memset(g_mem, 0, GUEST_IMAGE);
        logf_("guest memory %ld MB", mb);
        // translated code needs a deep native stack
        if (R_FAILED(threadCreate(&game, game_thread, (void *)((uintptr_t)mb << 20), NULL, 16 << 20, GAME_PRIORITY, 0)) || R_FAILED(threadStart(&game))) {
            host_log("STOP: cannot start the game thread");
            done = 1;
        } else if (R_FAILED(threadCreate(&input, input_thread, NULL, NULL, 0x20000, 0x2c, 0)) || R_FAILED(threadStart(&input))) host_log("no input thread");
    }
    uint64_t start = host_ticks_ns(), looked = start, painted = 0;
    int fast = 1, reports = 0;
    while (appletMainLoop()) {
        // The fast mode for loading slows the graphics chip down, so only while there are no pictures, or those of a film.
        uint64_t now = host_ticks_ns(), last = __atomic_load_n(&last_picture, __ATOMIC_ACQUIRE), since = last ? last : start;
        int stalled = now > since && now - since > (last ? 700000000 : 0);
        if ((stalled || rt_film()) != fast) { fast = !fast; appletSetCpuBoostMode(fast ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal); }
        if (!stalled) reports = 0;
        if (stalled && g_mem && game.handle && !__atomic_load_n(&done, __ATOMIC_ACQUIRE) && now - since > 3000000000 && now - looked > 2000000000 && reports < 60) { looked = now; reports++; report_stall(&game, now, since); }
        if (console_open && !__atomic_load_n(&done, __ATOMIC_ACQUIRE) && now - painted > 250000000) { painted = now; show_loading(start); }
        if (console_open && !__atomic_load_n(&console_wanted, __ATOMIC_ACQUIRE)) { consoleExit(NULL); __atomic_store_n(&console_open, 0, __ATOMIC_RELEASE); }
        if (__atomic_load_n(&done, __ATOMIC_ACQUIRE)) {
            if (console_open) { printf("\x1b[2J"); show_log(); wait_for_plus(&pad); }
            else if (exit_code) show_error(&pad);
            break;
        }
        svcSleepThread(16000000);
    }
    leave();
}
