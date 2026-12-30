// Host services for running the port directly on a Windows PC: fast testing with this PC's graphics card.
// usage: spore.exe [seconds]   environment: SPORE_DIR, SPORE_USER, SHOTS (folder), SHOT_EVERY, SHOW=1 for a visible window
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#undef min
#undef max
#undef ERROR
#include "runtime.h"
#include "gl.h"
#include "present.h"
#include "input.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

extern const uint32_t rt_image_size;
static CRITICAL_SECTION log_lock;
static LARGE_INTEGER freq, start;
static double limit = 1e9;

uint64_t host_ticks_ns(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (uint64_t)((double)t.QuadPart * 1e9 / freq.QuadPart); }
uint64_t host_time_unix(void) { return time(NULL); }
static double seconds(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)(t.QuadPart - start.QuadPart) / freq.QuadPart; }
void host_log(const char *s)
{
    EnterCriticalSection(&log_lock);
    printf("[%7.2f] %s\n", seconds(), s);
    fflush(stdout);
    LeaveCriticalSection(&log_lock);
}

// ---- where every thread is, for crashes and hangs: program offsets, turned into names by tools/pcrun.py
static HANDLE all_threads[256];
static int thread_count;
static void walk(CONTEXT *x)
{
    uint64_t base = (uint64_t)GetModuleHandleW(NULL), end = base + 0x20000000, *sp = (uint64_t *)x->Rsp;
    MEMORY_BASIC_INFORMATION m;
    printf("  @%llx", (unsigned long long)(x->Rip - base));
    if (VirtualQuery(sp, &m, sizeof m)) {
        uint64_t *top = (uint64_t *)((char *)m.BaseAddress + m.RegionSize);
        for (int n = 0; sp < top && n < 40; sp++) if (*sp > base + 0x1000 && *sp < end) { printf(" @%llx", (unsigned long long)(*sp - base)); n++; }
    }
    printf("\n");
}
static void dump_threads(void)
{
    DWORD me = GetCurrentThreadId();
    for (int i = 0; i < thread_count; i++) {
        if (GetThreadId(all_threads[i]) == me || WaitForSingleObject(all_threads[i], 0) == WAIT_OBJECT_0) continue;
        CONTEXT x = {.ContextFlags = CONTEXT_FULL};
        SuspendThread(all_threads[i]);
        if (GetThreadContext(all_threads[i], &x)) { printf("  host thread %d:", i + 1); walk(&x); }
        ResumeThread(all_threads[i]);
    }
    fflush(stdout);
}
void host_exit(int code)
{
    CONTEXT x;
    RtlCaptureContext(&x);
    EnterCriticalSection(&log_lock);
    printf("[%7.2f] stopped: exit %d\n", seconds(), code);
    if (code) { walk(&x); dump_threads(); }
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), code);
    __builtin_unreachable();
}
static LONG CALLBACK crash(EXCEPTION_POINTERS *e)
{
    DWORD k = e->ExceptionRecord->ExceptionCode;
    if (k != EXCEPTION_ACCESS_VIOLATION && k != EXCEPTION_ILLEGAL_INSTRUCTION && k != EXCEPTION_STACK_OVERFLOW && k != EXCEPTION_INT_DIVIDE_BY_ZERO) return EXCEPTION_CONTINUE_SEARCH;
    uint64_t a = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    EnterCriticalSection(&log_lock);
    if (a - (uint64_t)g_mem < 1ull << 32) printf("[%7.2f] CRASH %lx, access to guest %llx\n", seconds(), k, (unsigned long long)(a - (uint64_t)g_mem));
    else printf("[%7.2f] CRASH %lx, access to %llx\n", seconds(), k, (unsigned long long)a);
    walk(e->ContextRecord);
    dump_threads();
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 20);
    return EXCEPTION_CONTINUE_SEARCH;
}

// ---- threads
static SRWLOCK kernel_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE kernel_wake = CONDITION_VARIABLE_INIT;
void host_lock(void) { AcquireSRWLockExclusive(&kernel_lock); }
void host_unlock(void) { ReleaseSRWLockExclusive(&kernel_lock); }
void host_wait(uint64_t deadline)
{
    uint64_t now = host_ticks_ns();
    if (deadline == UINT64_MAX) SleepConditionVariableSRW(&kernel_wake, &kernel_lock, INFINITE, 0);
    else if (deadline > now) SleepConditionVariableSRW(&kernel_wake, &kernel_lock, (DWORD)((deadline - now + 999999) / 1000000), 0);
}
void host_wake(void) { WakeAllConditionVariable(&kernel_wake); }
void host_yield(void) { SwitchToThread(); }
typedef struct { void (*fn)(void *); void *arg; } Start;
static DWORD WINAPI thread_entry(void *p) { Start s = *(Start *)p; free(p); s.fn(s.arg); return 0; }
int host_thread(void (*fn)(void *), void *arg, uint32_t stack)
{
    Start *s = malloc(sizeof *s);
    *s = (Start){fn, arg};
    HANDLE h = CreateThread(NULL, (SIZE_T)stack * 4, thread_entry, s, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h && thread_count < 256) all_threads[thread_count++] = h;
    return h != NULL;
}

// ---- files: "game/..." is the installed copy, opened for reading only; "user/..." is a private folder
static wchar_t root[2][512];
static int wide(const char *p, wchar_t *o)          // 0 when the path is neither
{
    int k = !strncmp(p, "game", 4) ? 0 : !strncmp(p, "user", 4) ? 1 : -1;
    if (k < 0 || (p[4] && p[4] != '/') || strstr(p, "..")) return 0;
    int n = wcslen(wcscpy(o, root[k]));
    if (!MultiByteToWideChar(CP_UTF8, 0, p + 4, -1, o + n, 1000 - n)) return 0;
    for (; *o; o++) if (*o == '/') *o = '\\';
    return 1;
}
static int writable(const char *p) { return !strncmp(p, "user", 4); }
static HANDLE files[1024];
int host_open(const char *p, int mode)
{
    wchar_t w[1024];
    if (!wide(p, w) || (mode && !writable(p))) return -1;
    DWORD how = mode & HF_TRUNC ? CREATE_ALWAYS : mode & HF_CREATE ? OPEN_ALWAYS : OPEN_EXISTING;
    HANDLE h = CreateFileW(w, GENERIC_READ | (mode & HF_WRITE ? GENERIC_WRITE : 0), 7, NULL, how, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    for (int i = 0; i < 1024; i++) if (!InterlockedCompareExchangePointer(&files[i], h, NULL)) return i;
    CloseHandle(h);
    return -1;
}
void host_close(int f) { HANDLE h = files[f]; files[f] = NULL; CloseHandle(h); }
int64_t host_pread(int f, void *b, uint64_t n, uint64_t at)
{
    OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = at >> 32};
    DWORD r = 0;
    return ReadFile(files[f], b, (DWORD)n, &r, &o) || GetLastError() == ERROR_HANDLE_EOF ? r : -1;
}
int64_t host_pwrite(int f, const void *b, uint64_t n, uint64_t at)
{
    OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = at >> 32};
    DWORD r = 0;
    return WriteFile(files[f], b, (DWORD)n, &r, &o) ? r : -1;
}
int64_t host_fsize(int f) { LARGE_INTEGER n; return GetFileSizeEx(files[f], &n) ? n.QuadPart : -1; }
int host_ftruncate(int f, uint64_t n) { FILE_END_OF_FILE_INFO e = {.EndOfFile.QuadPart = (int64_t)n}; return !SetFileInformationByHandle(files[f], FileEndOfFileInfo, &e, sizeof e); }
static void fill(HostStat *st, DWORD attr, uint64_t size, FILETIME t)
{
    uint64_t v = (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime;
    *st = (HostStat){(attr & FILE_ATTRIBUTE_DIRECTORY) != 0, 0, attr & FILE_ATTRIBUTE_DIRECTORY ? 0 : size, v / 10000000 - 11644473600ull};
}
int host_stat(const char *p, HostStat *st)
{
    wchar_t w[1024];
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!wide(p, w) || !GetFileAttributesExW(w, GetFileExInfoStandard, &d)) return -1;
    fill(st, d.dwFileAttributes, (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow, d.ftLastWriteTime);
    return 0;
}
int host_mkdir(const char *p) { wchar_t w[1024]; return !writable(p) || !wide(p, w) || !CreateDirectoryW(w, NULL); }
int host_remove(const char *p)
{
    wchar_t w[1024];
    HostStat st;
    if (strncmp(p, "user/", 5) || !wide(p, w) || host_stat(p, &st)) return -1;
    return st.dir ? !RemoveDirectoryW(w) : !DeleteFileW(w);
}
int host_rename(const char *p, const char *q)
{
    wchar_t a[1024], b[1024];
    return strncmp(p, "user/", 5) || strncmp(q, "user/", 5) || !wide(p, a) || !wide(q, b) || !MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
}
static struct { HANDLE h; WIN32_FIND_DATAW d; int have; } dirs[64];
int host_opendir(const char *p)
{
    wchar_t w[1024];
    if (!wide(p, w)) return -1;
    wcscat(w, L"\\*");
    host_lock();
    int k = 0;
    while (k < 64 && dirs[k].h) k++;
    if (k < 64) { dirs[k].h = FindFirstFileW(w, &dirs[k].d); dirs[k].have = 1; if (dirs[k].h == INVALID_HANDLE_VALUE) { dirs[k].h = NULL; k = 64; } }
    host_unlock();
    return k < 64 ? k : -1;
}
int host_readdir(int k, char name[512], HostStat *st)
{
    while (dirs[k].have || FindNextFileW(dirs[k].h, &dirs[k].d)) {
        WIN32_FIND_DATAW *d = &dirs[k].d;
        dirs[k].have = 0;
        if (!wcscmp(d->cFileName, L".") || !wcscmp(d->cFileName, L"..") || !WideCharToMultiByte(CP_UTF8, 0, d->cFileName, -1, name, 512, NULL, NULL)) continue;
        fill(st, d->dwFileAttributes, (uint64_t)d->nFileSizeHigh << 32 | d->nFileSizeLow, d->ftLastWriteTime);
        return 1;
    }
    return 0;
}
void host_closedir(int k) { FindClose(dirs[k].h); dirs[k].h = NULL; }

// ---- OpenGL 4.3 on a window
const char *gl_load(void *(*get)(const char *));
static HWND window;
static HDC dc;
static HMODULE gl_dll;
static void *(WINAPI *wgl_get)(const char *);
static void *gl_get(const char *n) { void *p = wgl_get(n); return p ? p : (void *)GetProcAddress(gl_dll, n); }
static LRESULT CALLBACK window_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CLOSE) host_exit(0);
    if (m >= WM_MOUSEMOVE && m <= WM_MBUTTONDBLCLK) {
        RECT r;
        GetClientRect(h, &r);
        if (w & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) SetCapture(h); else ReleaseCapture();
        if (r.right && r.bottom) in_mouse((short)LOWORD(l) * 1280 / r.right, (short)HIWORD(l) * 720 / r.bottom, w & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON), 0);
        return 0;
    }
    if (m == WM_MOUSEWHEEL) { int x, y; in_cursor(&x, &y); in_mouse(x, y, w & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON), (short)HIWORD(w) / 120); return 0; }
    if (m == WM_KEYDOWN || m == WM_KEYUP) { in_key(w, m == WM_KEYDOWN); return 0; }
    if (m == WM_CHAR) { in_char(w); return 0; }
    if (m == WM_SETCURSOR && LOWORD(l) == HTCLIENT) { SetCursor(NULL); return 1; }      // the port draws its own
    return DefWindowProcW(h, m, w, l);
}

// Remote control for tests: lines appended to the file named by CONTROL are carried out, one per frame.
// move X Y | down | up | rdown | rup | click X Y | wheel N | key VK | hold VK | letgo VK | text ABC | answer ABC | wait FRAMES | shot FILE | quit
static char shot_path[512];
static InPad pad;                                   // a controller moved by commands: pad LX LY RX RY BUTTONS
static int pad_used;
static void control(void)
{
    static long at;
    static int buttons, waiting, release, held_key;
    char line[600], a[512] = "";
    int x, y, px, py;
    const char *path = getenv("CONTROL");
    in_cursor(&px, &py);
    if (release && !--release) { in_mouse(px, py, buttons = 0, 0); return; }
    if (held_key) { in_key(held_key, 0); held_key = 0; return; }
    if (release || (waiting && waiting--) || !path) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, at, SEEK_SET);
    int got = fgets(line, sizeof line, f) && strchr(line, '\n');
    if (got) at = ftell(f);
    fclose(f);
    if (!got) return;
    line[strcspn(line, "\r\n")] = 0;
    logf_("control: %s", line);
    if (sscanf(line, "move %d %d", &x, &y) == 2) in_mouse(x, y, buttons, 0);
    else if (sscanf(line, "click %d %d", &x, &y) == 2) { in_mouse(x, y, 0, 0); in_mouse(x, y, buttons = IN_LEFT, 0); release = 4; }
    else if (!strcmp(line, "down")) in_mouse(px, py, buttons |= IN_LEFT, 0);
    else if (!strcmp(line, "up")) in_mouse(px, py, buttons &= ~IN_LEFT, 0);
    else if (!strcmp(line, "rdown")) in_mouse(px, py, buttons |= IN_RIGHT, 0);
    else if (!strcmp(line, "rup")) in_mouse(px, py, buttons &= ~IN_RIGHT, 0);
    else if (sscanf(line, "wheel %d", &x) == 1) in_mouse(px, py, buttons, x);
    else if (sscanf(line, "key %d", &x) == 1) in_key(held_key = x, 1);
    else if (sscanf(line, "hold %d", &x) == 1) in_key(x, 1);
    else if (sscanf(line, "letgo %d", &x) == 1) in_key(x, 0);
    else if (sscanf(line, "wait %d", &x) == 1) waiting = x;
    else if (sscanf(line, "shot %511[^\n]", a) == 1) strcpy(shot_path, a);
    else if (!strncmp(line, "pad ", 4)) { pad = (InPad){0}; pad_used = 1; sscanf(line + 4, "%f %f %f %f %u", &pad.lx, &pad.ly, &pad.rx, &pad.ry, &pad.buttons); }
    else if (!strncmp(line, "text ", 5)) for (char *p = line + 5; *p; p++) in_char(*p);
    else if (!strncmp(line, "answer ", 7)) in_text(line + 7);           // as the console's keyboard would
    else if (!strcmp(line, "quit")) host_exit(0);
}
int host_gl_start(void)
{
    int show = getenv("SHOW") != NULL;
    WNDCLASSW k = {.lpfnWndProc = window_proc, .lpszClassName = L"sporeport", .hInstance = GetModuleHandleW(NULL), .style = CS_OWNDC, .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW)};
    RegisterClassW(&k);
    RECT r = {0, 0, 1280, 720};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
    window = CreateWindowW(L"sporeport", L"Spore port", WS_OVERLAPPEDWINDOW, 60, 60, r.right - r.left, r.bottom - r.top, NULL, NULL, k.hInstance, NULL);
    if (show) ShowWindow(window, SW_SHOWNOACTIVATE);
    dc = GetDC(window);
    gl_dll = LoadLibraryW(L"opengl32.dll");
    void *(WINAPI *make)(HDC) = (void *)GetProcAddress(gl_dll, "wglCreateContext");
    BOOL (WINAPI *current)(HDC, void *) = (void *)GetProcAddress(gl_dll, "wglMakeCurrent");
    wgl_get = (void *)GetProcAddress(gl_dll, "wglGetProcAddress");
    PIXELFORMATDESCRIPTOR p = {sizeof p, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    if (!SetPixelFormat(dc, ChoosePixelFormat(dc, &p), &p) || !current(dc, make(dc))) return 0;
    void *(WINAPI *attribs)(HDC, void *, const int *) = wgl_get("wglCreateContextAttribsARB");
    const int want[] = {0x2091, 4, 0x2092, 3, 0x9126, 1, 0};
    void *ctx = attribs ? attribs(dc, NULL, want) : NULL;
    if (!ctx || !current(dc, ctx)) return 0;
    BOOL (WINAPI *swap_interval)(int) = wgl_get("wglSwapIntervalEXT");
    if (swap_interval) swap_interval(0);
    const char *miss = gl_load(gl_get);
    if (miss) { logf_("OpenGL function missing: %s", miss); return 0; }
    logf_("OpenGL %s, %s", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    return 1;
}
static uint32_t crc_of(const uint8_t *p, size_t n, uint32_t c) { while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320 & -(c & 1)); } return c; }
static void chunk(FILE *f, const char *type, const uint8_t *p, uint32_t n)
{
    uint8_t h[8] = {n >> 24, n >> 16, n >> 8, n, type[0], type[1], type[2], type[3]};
    uint32_t c = ~crc_of(p, n, crc_of(h + 4, 4, ~0u));
    uint8_t e[4] = {c >> 24, c >> 16, c >> 8, c};
    fwrite(h, 1, 8, f); fwrite(p, 1, n, f); fwrite(e, 1, 4, f);
}
static void save_png(const char *path, const uint8_t *rgba, int w, int h)      // stored without compression
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t row = 1 + w * 3, a = 1, b = 0, n = 2;
    uint8_t *z = malloc((size_t)h * (row + 5) + 16), ih[13] = {w >> 24, w >> 16, w >> 8, w, h >> 24, h >> 16, h >> 8, h, 8, 2};
    z[0] = 0x78; z[1] = 1;
    for (int y = 0; y < h; y++) {
        uint8_t *q = z + n;
        q[0] = y == h - 1; q[1] = row; q[2] = row >> 8; q[3] = ~row; q[4] = ~row >> 8; q[5] = 0;
        for (int x = 0; x < w; x++) memcpy(q + 6 + 3 * x, rgba + 4 * (y * w + x), 3);
        for (uint32_t i = 0; i < row; i++) { a = (a + q[5 + i]) % 65521; b = (b + a) % 65521; }
        n += row + 5;
    }
    z[n++] = b >> 8; z[n++] = b; z[n++] = a >> 8; z[n++] = a;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    chunk(f, "IHDR", ih, 13); chunk(f, "IDAT", z, n); chunk(f, "IEND", z, 0);
    fclose(f);
    free(z);
}
void host_gl_present(unsigned fb, int w, int h)
{
    static int frame, every = -1;
    static uint64_t last;
    MSG m;
    while (PeekMessageW(&m, window, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    control();
    if (pad_used) in_poll(&pad, host_ticks_ns());
    char t[1100];
    int longest;
    if (in_wants_text(t, sizeof t, &longest)) logf_("keyboard wanted for \"%s\", at most %d", t, longest);
    if (every < 0) every = getenv("SHOT_EVERY") ? atoi(getenv("SHOT_EVERY")) : 0;
    frame++;
    const char *dir = getenv("SHOTS");
    uint64_t now = host_ticks_ns();
    if (*shot_path || (dir && (every ? frame % every == 0 : now - last > 1000000000ull))) {       // by default one picture a second
        char path[600];
        uint8_t *p = malloc((size_t)w * h * 4);
        last = now;
        static uint32_t copy, texture;              // drawn like the window, so the pointer is included; its rows are bottom first
        if (!copy) {
            glGenTextures(1, &texture);
            glActiveTexture(GL_TEXTURE0 + 30);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
            glGenFramebuffers(1, &copy);
            glBindFramebuffer(GL_FRAMEBUFFER, copy);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        }
        draw_picture(fb, w, h, copy, w, h, 1);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, copy);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        for (int y = 0; y < h; y++) glReadPixels(0, h - 1 - y, w, 1, GL_RGBA, GL_UNSIGNED_BYTE, p + (size_t)y * w * 4);
        if (*shot_path) strcpy(path, shot_path); else snprintf(path, sizeof path, "%s/frame%05d.png", dir, frame);
        *shot_path = 0;
        save_png(path, p, w, h);
        free(p);
    }
    RECT r;
    GetClientRect(window, &r);
    draw_picture(fb, w, h, 0, r.right, r.bottom, 1);
    SwapBuffers(dc);
    if (seconds() > limit) { host_log("time limit"); host_exit(0); }
}

// ---- start
static DWORD WINAPI game(void *size) { rt_init(g_mem, (uint32_t)(uintptr_t)size, rt_image_size); rt_boot(); host_exit(0); return 0; }
static void folder(int k, const char *env, const char *fallback)
{
    const char *p = getenv(env);
    wchar_t t[512];
    MultiByteToWideChar(CP_UTF8, 0, p ? p : fallback, -1, t, 512);
    GetFullPathNameW(t, 512, root[k], NULL);
}
int main(int argc, char **argv)
{
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    InitializeCriticalSection(&log_lock);
    AddVectoredExceptionHandler(1, crash);
    timeBeginPeriod(1);
    if (argc > 1) limit = atof(argv[1]);
    folder(0, "SPORE_DIR", "C:/Games/SPORE");
    folder(1, "SPORE_USER", "build/user");
    CreateDirectoryW(root[1], NULL);
    if (getenv("SHOTS")) CreateDirectoryA(getenv("SHOTS"), NULL);
    size_t size = 1536u << 20;
    g_mem = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);         // the rest of the 4 GB faults
    if (!g_mem || !VirtualAlloc(g_mem + 0x10000, size - 0x10000, MEM_COMMIT, PAGE_READWRITE)) { host_log("no memory"); return 1; }
    FILE *f = fopen("build/image.bin", "rb");
    if (!f || fread(g_mem + GUEST_IMAGE, 1, rt_image_size, f) != rt_image_size) { host_log("build/image.bin missing"); return 1; }
    fclose(f);
    HANDLE h = CreateThread(NULL, 64 << 20, game, (void *)size, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    all_threads[thread_count++] = h;
    while (WaitForSingleObject(h, 200) == WAIT_TIMEOUT)
        if (seconds() > limit + 5) { EnterCriticalSection(&log_lock); printf("[%7.2f] time limit, no frame for 5 s\n", seconds()); dump_threads(); TerminateProcess(GetCurrentProcess(), 0); }
    return 0;
}
