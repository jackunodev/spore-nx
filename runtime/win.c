// Windows system functions. Only what start-up needs; anything else stops with its name in the log.
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <time.h>

enum { PROCESS = 0xffffffff, THREAD = 0xfffffffe, DEFAULT_HEAP = 0x00140000 };

// ---- interlocked operations (stdcall)
N(InterlockedIncrement) { STD_RET(1, at_add(c->mem, ARG(0), 1) + 1); }
N(InterlockedDecrement) { STD_RET(1, at_add(c->mem, ARG(0), -1) - 1); }
N(InterlockedExchangeAdd) { STD_RET(2, at_add(c->mem, ARG(0), ARG(1))); }
N(InterlockedExchange) { STD_RET(2, at_xchg32(c->mem, ARG(0), ARG(1))); }
N(InterlockedCompareExchange) { STD_RET(3, at_cas(c->mem, ARG(0), ARG(2), ARG(1))); }

// ---- memory
N(VirtualAlloc)
{
    uint32_t a = ARG(0), n = ARG(1), type = ARG(2);
    if (!a) a = gm_pages(n);                        // reserved and committed alike
    else if (type & 0x2000) a = 0;                  // cannot reserve at a chosen address
    if (!a) wr32(c->mem, LAST_ERROR, 8);
    STD_RET(4, a);
}
N(VirtualQuery)
{
    uint32_t a = ARG(0) & ~0xfffu, n = 0, base = gm_region(a, &n), end = base + n;
    if (!base && a < g_heap_start) base = GUEST_IMAGE, end = g_heap_start;
    uint32_t v[7] = {a, base, 4, base ? end - a : 0x10000, base ? 0x1000 : 0x10000, base ? 4 : 1, base ? 0x20000 : 0};
    memcpy(PTR(ARG(1)), v, 28);
    STD_RET(3, 28);
}
N(VirtualFree) { if (ARG(2) & 0x8000) gm_unpages(ARG(0), 0); STD_RET(3, 1); }
N(GetProcessHeap) { STD_RET(0, DEFAULT_HEAP); }
N(HeapAlloc) { uint32_t p = gm_alloc(ARG(2)); if (p && ARG(1) & 8) memset(PTR(p), 0, ARG(2)); STD_RET(3, p); }
N(HeapFree) { gm_free(ARG(2)); STD_RET(3, 1); }
N(GlobalAlloc) { uint32_t p = gm_alloc(ARG(1)); if (p && ARG(0) & 0x40) memset(PTR(p), 0, ARG(1)); STD_RET(2, p); }
N(GlobalFree) { gm_free(ARG(0)); STD_RET(1, 0); }
N(GlobalMemoryStatus)
{
    uint32_t p = ARG(0), v[8] = {32, 40, 0x40000000, 0x20000000, 0x40000000, 0x20000000, 0x7ffe0000, 0x60000000};
    memcpy(PTR(p), v, 32);
    STD_RET(1, 0);
}
N(GlobalMemoryStatusEx)
{
    uint32_t p = ARG(0);
    uint64_t v[7] = {0x40000000, 0x20000000, 0x40000000, 0x20000000, 0x7ffe0000, 0x60000000, 0};
    wr32(c->mem, p + 4, 50);
    memcpy(PTR(p + 8), v, 56);
    STD_RET(1, 1);
}

// ---- time
N(QueryPerformanceCounter) { wr64(c->mem, ARG(0), host_ticks_ns() / 100); STD_RET(1, 1); }
N(QueryPerformanceFrequency) { wr64(c->mem, ARG(0), 10000000); STD_RET(1, 1); }
N(GetTickCount) { STD_RET(0, host_ticks_ns() / 1000000); }
N(GetSystemTimeAsFileTime) { wr64(c->mem, ARG(0), (host_time_unix() + 11644473600ull) * 10000000); STD_RET(1, 0); }
N(timeBeginPeriod) { STD_RET(1, 0); }

// ---- process, threads, modules
N(GetStartupInfoA) { memset(PTR(ARG(0)), 0, 68); wr32(c->mem, ARG(0), 68); STD_RET(1, 0); }
N(GetCurrentProcess) { STD_RET(0, PROCESS); }
N(GetCurrentThread) { STD_RET(0, THREAD); }
N(GetCurrentProcessId) { STD_RET(0, rd32(c->mem, c->fs + 0x20)); }
N(GetCurrentThreadId) { STD_RET(0, rd32(c->mem, c->fs + 0x24)); }
N(GetLastError) { STD_RET(0, rd32(c->mem, LAST_ERROR)); }
N(SetLastError) { wr32(c->mem, LAST_ERROR, ARG(0)); STD_RET(1, 0); }
N(IsDebuggerPresent) { STD_RET(0, 0); }
N(SetUnhandledExceptionFilter) { STD_RET(1, 0); }
N(OutputDebugStringA) { logf_("debug: %s", (char *)PTR(ARG(0))); STD_RET(1, 0); }
N(GetSystemInfo)
{
    uint32_t v[9] = {0, 4096, 0x10000, 0x7ffeffff, 7, 3, 586, 0x10000, 0x0f060006};
    memcpy(PTR(ARG(0)), v, 36);
    STD_RET(1, 0);
}
N(GetVersion) { STD_RET(0, 0x1db10106); }                                   // Windows 7
N(GetVersionExA) { uint32_t p = ARG(0), v[4] = {6, 1, 7601, 2}; memcpy(PTR(p + 4), v, 16); wr8(c->mem, p + 20, 0); STD_RET(1, 1); }
N(GetVersionExW) { uint32_t p = ARG(0), v[4] = {6, 1, 7601, 2}; memcpy(PTR(p + 4), v, 16); wr16(c->mem, p + 20, 0); STD_RET(1, 1); }

// ---- environment variables
static struct { char name[64], value[256]; } env[64];
static int env_find(const char *n) { for (int i = 0; i < 64; i++) if (env[i].name[0] && !strcasecmp(env[i].name, n)) return i; return -1; }
N(GetEnvironmentVariableA)
{
    int i = env_find(PTR(ARG(0)));
    if (i < 0) { wr32(c->mem, LAST_ERROR, 203); STD_RET(3, 0); }
    uint32_t n = strlen(env[i].value);
    if (n >= ARG(2)) STD_RET(3, n + 1);
    memcpy(PTR(ARG(1)), env[i].value, n + 1);
    STD_RET(3, n);
}
N(SetEnvironmentVariableA)
{
    const char *n = PTR(ARG(0));
    int i = env_find(n);
    if (!ARG(1)) { if (i >= 0) env[i].name[0] = 0; STD_RET(2, 1); }
    for (int k = 0; i < 0 && k < 64; k++) if (!env[k].name[0]) i = k;
    if (i < 0) STD_RET(2, 0);
    snprintf(env[i].name, sizeof env[i].name, "%s", n);
    snprintf(env[i].value, sizeof env[i].value, "%s", (char *)PTR(ARG(1)));
    STD_RET(2, 1);
}

// ---- names and priorities
N(GetCommandLineA) { static uint32_t s; if (!s) s = rt_static("SporeApp.exe", 13); STD_RET(0, s); }
N(GetPriorityClass) { STD_RET(1, 0x20); }
N(SetPriorityClass) { STD_RET(2, 1); }
N(WSAStartup)
{
    uint32_t p = ARG(1);
    memset(PTR(p), 0, 400);
    wr16(c->mem, p, ARG(0)); wr16(c->mem, p + 2, 0x202);
    STD_RET(2, 0);
}


// ---- modules: the system ones are part of the runtime, no other can be loaded
static uint32_t module(Cpu *c, const char *how, const char *n)
{
    static const char *const known[] = {"kernel32", "user32"};
    if (!*n || !strcasecmp(n, "SporeApp.exe")) return GUEST_IMAGE;
    for (int i = 0; i < 2; i++) { int k = strlen(known[i]); if (!strncasecmp(n, known[i], k) && (!n[k] || !strcasecmp(n + k, ".dll"))) return 0x7c800000 + 0x10000 * i; }
    logf_("%s(%s): none", how, n);
    SET_ERROR(126);
    return 0;
}
static uint32_t module_w(Cpu *c, const char *how) { char n[260] = ""; if (ARG(0)) to_utf8(c->mem, ARG(0), -1, n, sizeof n); return module(c, how, n); }
N(GetModuleHandleA) { STD_RET(1, module(c, "GetModuleHandleA", ARG(0) ? PTR(ARG(0)) : "")); }
N(GetModuleHandleW) { STD_RET(1, module_w(c, "GetModuleHandleW")); }
N(LoadLibraryA) { STD_RET(1, module(c, "LoadLibraryA", PTR(ARG(0)))); }
N(LoadLibraryW) { STD_RET(1, module_w(c, "LoadLibraryW")); }
N(GetProcAddress)
{
    uint32_t r = ARG(1) > 0xffff ? rt_native(PTR(ARG(1))) : 0;
    if (!r) { logf_("GetProcAddress(%s): none", ARG(1) > 0xffff ? (char *)PTR(ARG(1)) : "ordinal"); SET_ERROR(127); }
    STD_RET(2, r);
}
N(FreeLibrary) { STD_RET(1, 1); }
N(GetModuleInformation) { SET_ERROR(6); STD_RET(4, 0); }
N(EnumResourceNamesA) { STD_RET(4, 1); }
N(GetFileVersionInfoSizeA) { SET_ERROR(1812); STD_RET(2, 0); }              // no version resource
N(GetFileVersionInfoA) { STD_RET(4, 0); }
N(GetFileVersionInfoW) { STD_RET(4, 0); }
N(VerQueryValueW) { STD_RET(4, 0); }
N(OpenProcess) { SET_ERROR(5); STD_RET(3, 0); }
N(VerQueryValueA) { STD_RET(4, 0); }

// ---- memory
N(LocalAlloc) { uint32_t p = gm_alloc(ARG(1)); if (p && ARG(0) & 0x40) memset(PTR(p), 0, ARG(1)); STD_RET(2, p); }
N(LocalFree) { gm_free(ARG(0)); STD_RET(1, 0); }
N(GlobalLock) { STD_RET(1, ARG(0)); }
N(GlobalUnlock) { STD_RET(1, 1); }
N(GlobalSize) { STD_RET(1, gm_size(ARG(0))); }

// ---- errors
N(RaiseException)
{
    if (ARG(0) == 0x406d1388) {                     // only names a thread for a debugger
        uint32_t p = ARG(3), n = p ? rd32(c->mem, p + 4) : 0;
        if (n) logf_("thread %u is called \"%s\"", rd32(c->mem, c->fs + 0x24), (char *)PTR(n));
        STD_RET(4, 0);
    }
    rt_stop(c, "exception %x raised", ARG(0));
}
N(UnhandledExceptionFilter) { STD_RET(1, 1); }
N(TerminateProcess) { rt_stop(c, "game ended itself with code %x", ARG(1)); }
N(FormatMessageA)
{
    char b[64];
    int n = snprintf(b, sizeof b, "Windows error %u", ARG(2));
    if (ARG(0) & 0x100) { uint32_t p = gm_alloc(n + 1); memcpy(PTR(p), b, n + 1); wr32(c->mem, ARG(4), p); }
    else if ((uint32_t)n < ARG(5)) memcpy(PTR(ARG(4)), b, n + 1);
    else n = 0;
    STD_RET(7, n);
}

// ---- language: always US English
N(GetACP) { STD_RET(0, 1252); }
N(GetSystemDefaultLCID) { STD_RET(0, 0x409); }
N(GetLocaleInfoW)
{
    static const struct { uint32_t id; const char *v; } t[] = {{0x1, "0409"}, {0x2, "English (United States)"}, {0x3, "ENU"}, {0x6, "United States"},
        {0x7, "USA"}, {0xe, "."}, {0xf, ","}, {0x10, "3;0"}, {0x11, "2"}, {0x12, "1"}, {0x14, "$"}, {0x16, "."}, {0x17, ","}, {0x1d, "/"}, {0x1e, ":"},
        {0x1f, "M/d/yyyy"}, {0x20, "dddd, MMMM d, yyyy"}, {0x59, "en"}, {0x5a, "US"}, {0x1001, "English"}, {0x1002, "United States"},
        {0x1003, "h:mm:ss tt"}, {0x1004, "1252"}, {0x23, "0"}, {0x28, "AM"}, {0x29, "PM"}, {0xd, "0"}, {0x21, "0"}, {0x100c, "0"}};
    uint32_t id = ARG(1) & 0xffff, n = ARG(3);
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (t[i].id == id) {
        if (ARG(1) & 0x20000000) { if (n) wr32(c->mem, ARG(2), strtoul(t[i].v, 0, id == 1 ? 16 : 10)); STD_RET(4, 2); }
        if (n && n <= strlen(t[i].v)) { SET_ERROR(122); STD_RET(4, 0); }
        if (n) from_utf8(c->mem, ARG(2), n, t[i].v);
        STD_RET(4, strlen(t[i].v) + 1);
    }
    logf_("GetLocaleInfoW: item %x not known", id);
    SET_ERROR(87);
    STD_RET(4, 0);
}
static uint32_t wide_len(Cpu *c, uint32_t p) { uint32_t n = 0; while (rd16(c->mem, p + 2 * n)) n++; return n; }
static uint32_t low(uint32_t x) { return (x >= 'A' && x <= 'Z') || (x >= 0xc0 && x <= 0xde && x != 0xd7) ? x + 32 : x; }
static uint32_t up(uint32_t x) { return (x >= 'a' && x <= 'z') || (x >= 0xe0 && x <= 0xfe && x != 0xf7) ? x - 32 : x; }
N(LCMapStringW)
{
    uint32_t f = ARG(1), s = ARG(2), n = ARG(3), d = ARG(4), size = ARG(5);
    if (f & 0x400) rt_stop(c, "LCMapStringW sort keys not supported");
    if ((int32_t)n < 0) n = wide_len(c, s) + 1;
    if (size && size < n) { SET_ERROR(122); STD_RET(6, 0); }
    for (uint32_t i = 0; size && i < n; i++) { uint32_t x = rd16(c->mem, s + 2 * i); wr16(c->mem, d + 2 * i, f & 0x100 ? low(x) : f & 0x200 ? up(x) : x); }
    STD_RET(6, n);
}
N(CompareStringW)
{
    uint32_t a = ARG(2), n = ARG(3), b = ARG(4), m = ARG(5), fold = ARG(1) & 1;
    if ((int32_t)n < 0) n = wide_len(c, a);
    if ((int32_t)m < 0) m = wide_len(c, b);
    int r = 0;
    for (int pass = 0; pass < 2 - (int)fold && !r; pass++)   // letters first, then lower case before upper case
        for (uint32_t i = 0; !r && (i < n || i < m); i++) {
            if (i >= n || i >= m) { r = i < n ? 1 : -1; break; }
            int x = rd16(c->mem, a + 2 * i), y = rd16(c->mem, b + 2 * i);
            r = pass ? y - x : (int)low(x) - (int)low(y);
        }
    STD_RET(6, r < 0 ? 1 : r ? 3 : 2);
}

// ---- clock
static void civil(int64_t days, int *y, int *m, int *d)
{
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yoe + era * 400 + (*m <= 2);
}
static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return era * 146097ll + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
N(GetSystemTime)
{
    uint64_t t = host_time_unix();
    int y, m, d;
    civil(t / 86400, &y, &m, &d);
    uint16_t v[8] = {y, m, (t / 86400 + 4) % 7, d, t / 3600 % 24, t / 60 % 60, t % 60, host_ticks_ns() / 1000000 % 1000};
    memcpy(PTR(ARG(0)), v, 16);
    STD_RET(1, 0);
}
N(SystemTimeToFileTime)
{
    uint16_t v[8];
    memcpy(v, PTR(ARG(0)), 16);
    if (v[1] < 1 || v[1] > 12 || v[3] < 1 || v[3] > 31) { SET_ERROR(87); STD_RET(2, 0); }
    int64_t t = days_from_civil(v[0], v[1], v[3]) * 86400 + v[4] * 3600 + v[5] * 60 + v[6];
    wr64(c->mem, ARG(1), (t + 11644473600ll) * 10000000 + v[7] * 10000);
    STD_RET(2, 1);
}
static uint32_t tm_buffer;
static uint32_t to_tm(Cpu *c, uint32_t p)            // local time is UTC
{
    int64_t t = rd64(c->mem, p), days = t / 86400;
    if (t < 0) return 0;
    int y, m, d;
    civil(days, &y, &m, &d);
    int32_t v[9] = {t % 60, t / 60 % 60, t / 3600 % 24, d, m - 1, y - 1900, (days + 4) % 7, days - days_from_civil(y, 1, 1), 0};
    host_lock();
    if (!tm_buffer) tm_buffer = rt_static(NULL, 36);
    host_unlock();
    memcpy(PTR(tm_buffer), v, 36);
    return tm_buffer;
}
N(_localtime64) { CDECL_RET(to_tm(c, ARG(0))); }
N(_gmtime64) { CDECL_RET(to_tm(c, ARG(0))); }
N(strftime)
{
    struct tm t = {0};
    int32_t v[9];
    char f[256], *o = f;
    memcpy(v, PTR(ARG(3)), 36);
    t.tm_sec = v[0]; t.tm_min = v[1]; t.tm_hour = v[2]; t.tm_mday = v[3]; t.tm_mon = v[4]; t.tm_year = v[5]; t.tm_wday = v[6]; t.tm_yday = v[7];
    for (const char *p = PTR(ARG(2)); *p && o < f + 250; p++) { *o++ = *p; if (*p == '%' && p[1] == '#') p++; }      // "%#d" and the like
    *o = 0;
    CDECL_RET(strftime(PTR(ARG(0)), ARG(1), f, &t));
}
N(_mktime64)
{
    int32_t v[9];
    memcpy(v, PTR(ARG(0)), 36);
    int y = v[5] + 1900 + v[4] / 12, m = v[4] % 12;
    if (m < 0) { m += 12; y--; }
    int64_t t = (days_from_civil(y, m + 1, 1) + v[3] - 1) * 86400 + v[2] * 3600ll + v[1] * 60ll + v[0];
    if (t < 0) { c->edx = -1; CDECL_RET(-1); }
    uint32_t save = tm_buffer ? 0 : rt_static(NULL, 36);
    if (save) tm_buffer = save;
    int64_t days = t / 86400;
    int yy, mm, dd;
    civil(days, &yy, &mm, &dd);
    int32_t r[9] = {t % 60, t / 60 % 60, t / 3600 % 24, dd, mm - 1, yy - 1900, (days + 4) % 7, days - days_from_civil(yy, 1, 1), 0};
    memcpy(PTR(ARG(0)), r, 36);
    c->edx = t >> 32;
    CDECL_RET(t);
}
N(GetProcessTimes)
{
    uint64_t t = host_ticks_ns() / 100;
    wr64(c->mem, ARG(1), (host_time_unix() + 11644473600ull) * 10000000 - t);
    wr64(c->mem, ARG(2), 0); wr64(c->mem, ARG(3), 0); wr64(c->mem, ARG(4), t);
    STD_RET(5, 1);
}
N(SetThreadExecutionState) { STD_RET(1, 0x80000000); }

// ---- user and computer
static uint32_t name_a(Cpu *c, uint32_t p, uint32_t size, const char *s, int count_zero)
{
    uint32_t n = strlen(s), have = rd32(c->mem, size);
    wr32(c->mem, size, n + (have <= n || count_zero));
    if (have <= n) { SET_ERROR(count_zero ? 122 : 111); return 0; }
    memcpy(PTR(p), s, n + 1);
    return 1;
}
N(GetUserNameA) { STD_RET(2, name_a(c, ARG(0), ARG(1), "Player", 1)); }
N(GetComputerNameA) { STD_RET(2, name_a(c, ARG(0), ARG(1), "SWITCH", 0)); }
N(GetComputerNameExA) { STD_RET(3, name_a(c, ARG(1), ARG(2), "switch", 0)); }
N(GetUserNameW)
{
    uint32_t have = rd32(c->mem, ARG(1));
    wr32(c->mem, ARG(1), 7);
    if (have < 7) { SET_ERROR(122); STD_RET(2, 0); }
    from_utf8(c->mem, ARG(0), 7, "Player");
    STD_RET(2, 1);
}
N(RegisterEventSourceA) { STD_RET(2, 0); }
N(DeregisterEventSource) { STD_RET(1, 1); }
N(ReportEventA) { STD_RET(9, 1); }

// ---- registry: the entries the GOG installer writes, plus whatever the game sets while it runs
typedef struct { const char *key, *name; uint32_t type; const char *s; uint32_t v; } RegValue;
static RegValue reg[256] = {
#define SPORE "HKLM\\SOFTWARE\\Electronic Arts\\SPORE"
    {SPORE, "installcompleted", 4, 0, 1}, {SPORE, "reindexyesorno", 4, 0, 0}, {SPORE, "appdir", 1, "Spore", 0},
    {SPORE, "installloc", 1, "C:\\Games\\SPORE", 0}, {SPORE, "datadir", 1, "C:\\Games\\SPORE\\Data", 0},
    {SPORE, "playerdir", 1, "My Spore Creations", 0}, {SPORE, "locale", 1, "en-us", 0},
#define PACK1 "HKLM\\SOFTWARE\\Electronic Arts\\SPORE Creepy and Cute Parts Pack"
    {PACK1, "ProductKey", 1, "", 0}, {PACK1, "AddOnID", 4, 0, 1}, {PACK1, "PackID", 4, 0, 0x6f4b5d1}, {PACK1, "DataDir", 1, "C:\\Games\\SPORE\\bp1content\\", 0},
#define PACK2 "HKLM\\SOFTWARE\\Electronic Arts\\SPORE_EP1"
    {PACK2, "ProductKey", 1, "", 0}, {PACK2, "AddOnID", 4, 0, 2}, {PACK2, "PackID", 4, 0, 0x7a7f786}, {PACK2, "DataDir", 1, "C:\\Games\\SPORE\\DataEP1\\", 0},
};
static char *reg_keys[1024];                        // handle = 0x1000 + index
static uint32_t reg_key_count;
static void reg_name(Cpu *c, uint32_t p, int wide, char *out, int size)
{
    *out = 0;
    if (!p) return;
    if (wide) to_utf8(c->mem, p, -1, out, size);
    else snprintf(out, size, "%s", (char *)PTR(p));
}
static const char *reg_root(uint32_t h)
{
    if (h >= 0x1000 && h < 0x1000 + reg_key_count) return reg_keys[h - 0x1000];
    return h == 0x80000000 ? "HKCR" : h == 0x80000001 ? "HKCU" : h == 0x80000002 ? "HKLM" : h == 0x80000003 ? "HKU" : "?";
}
static uint32_t reg_open(Cpu *c, int wide)
{
    char sub[512], full[1024];
    reg_name(c, ARG(1), wide, sub, sizeof sub);
    host_lock();
    snprintf(full, sizeof full, "%s%s%s", reg_root(ARG(0)), *sub ? "\\" : "", sub);
    int n = strlen(full), found = !*sub;
    if (n && full[n - 1] == '\\') full[--n] = 0;
    for (int i = 0; i < 256 && reg[i].key; i++) if (!strncasecmp(reg[i].key, full, n) && (!reg[i].key[n] || reg[i].key[n] == '\\')) found = 1;
    uint32_t h = 0;
    if (found) {
        while (h < reg_key_count && strcasecmp(reg_keys[h], full)) h++;
        if (h == reg_key_count) { if (h == 1024) rt_stop(c, "too many registry keys"); reg_keys[reg_key_count++] = strdup(full); }
        wr32(c->mem, ARG(4), 0x1000 + h);
    }
    host_unlock();
    if (!found) logf_("registry: no key %s", full);
    return found ? 0 : 2;
}
N(RegOpenKeyExW) { STD_RET(5, reg_open(c, 1)); }
N(RegOpenKeyExA) { STD_RET(5, reg_open(c, 0)); }
N(RegCloseKey) { STD_RET(1, 0); }
static uint32_t reg_query(Cpu *c, int wide)
{
    char name[256];
    uint32_t data = ARG(4), size = ARG(5), r = 2;
    reg_name(c, ARG(1), wide, name, sizeof name);
    host_lock();
    const char *key = reg_root(ARG(0));
    for (int i = 0; i < 256 && reg[i].key; i++) {
        if (strcasecmp(reg[i].key, key) || strcasecmp(reg[i].name, name)) continue;
        uint32_t need = reg[i].type == 4 ? 4 : (strlen(reg[i].s) + 1) * (wide ? 2 : 1), have = size ? rd32(c->mem, size) : 0;
        if (ARG(3)) wr32(c->mem, ARG(3), reg[i].type);
        if (size) wr32(c->mem, size, need);
        r = 0;
        if (data && have < need) r = 234;
        else if (data && reg[i].type == 4) wr32(c->mem, data, reg[i].v);
        else if (data && wide) from_utf8(c->mem, data, need / 2, reg[i].s);
        else if (data) memcpy(PTR(data), reg[i].s, need);
        break;
    }
    if (r == 2) logf_("registry: no value %s, %s", key, name);
    host_unlock();
    return r;
}
N(RegQueryValueExW) { STD_RET(6, reg_query(c, 1)); }
N(RegQueryValueExA) { STD_RET(6, reg_query(c, 0)); }
N(RegSetValueExA) { logf_("registry: write of %s ignored", (char *)PTR(ARG(1))); STD_RET(6, 5); }
N(RegEnumKeyExW)
{
    char seen[64][64];
    uint32_t want = ARG(1), n = 0, r = 259;
    host_lock();
    const char *key = reg_root(ARG(0));
    int len = strlen(key);
    for (int i = 0; i < 256 && reg[i].key && n < 64; i++) {
        if (strncasecmp(reg[i].key, key, len) || reg[i].key[len] != '\\') continue;
        snprintf(seen[n], 64, "%.*s", (int)strcspn(reg[i].key + len + 1, "\\"), reg[i].key + len + 1);
        uint32_t k = 0;
        while (k < n && strcasecmp(seen[k], seen[n])) k++;
        if (k < n) continue;
        if (n++ == want) {
            uint32_t have = rd32(c->mem, ARG(3));
            r = have > strlen(seen[k]) ? 0 : 234;
            if (!r) wr32(c->mem, ARG(3), from_utf8(c->mem, ARG(2), have, seen[k]));
            break;
        }
    }
    host_unlock();
    STD_RET(8, r);
}

// ---- Steam. The GOG edition replaces steam_api.dll with a stub that needs no Steam; these give the stub's answers.
static void stub_owns(Cpu *c) { STD_RET(1, 1); }    // its list of add-ons has none of Spore's ids; for those it always says yes
N(SteamAPI_Init) { CDECL_RET(1); }
N(SteamAPI_Shutdown) { CDECL_RET(0); }
N(SteamApps)
{
    static uint32_t object;
    uint32_t v[16], owns = rt_native("stub_owns");  // takes the lock itself
    host_lock();
    if (!object) {
        for (int i = 0; i < 16; i++) v[i] = owns;
        uint32_t table = rt_static(v, sizeof v);
        object = rt_static(&table, 4);
    }
    host_unlock();
    CDECL_RET(object);
}

const Native natives_win[] = {
    {"stub_owns", stub_owns},
    E(InterlockedIncrement), E(InterlockedDecrement), E(InterlockedExchangeAdd), E(InterlockedExchange), E(InterlockedCompareExchange),
        E(VirtualAlloc), E(VirtualFree), E(GetProcessHeap), E(HeapAlloc), E(HeapFree),
    E(GlobalAlloc), E(GlobalFree), E(GlobalMemoryStatus), E(GlobalMemoryStatusEx), E(QueryPerformanceCounter), E(QueryPerformanceFrequency),
    E(GetTickCount), {"timeGetTime", n_GetTickCount}, {"timeEndPeriod", n_timeBeginPeriod}, E(timeBeginPeriod), E(GetSystemTimeAsFileTime),
    E(GetStartupInfoA), E(GetCurrentProcess), E(GetCurrentThread), E(GetCurrentProcessId), E(GetCurrentThreadId), E(GetLastError),
    E(SetLastError), E(IsDebuggerPresent), E(SetUnhandledExceptionFilter), E(OutputDebugStringA), E(GetSystemInfo), E(GetVersion),
    E(GetVersionExA), E(GetVersionExW), E(GetModuleHandleA), E(GetProcAddress), E(GetEnvironmentVariableA), E(SetEnvironmentVariableA), E(GetCommandLineA),     E(VirtualQuery), E(GetPriorityClass), E(SetPriorityClass),
    E(LoadLibraryA), {"#115", n_WSAStartup},     
    E(GetModuleHandleW), E(LoadLibraryW), E(FreeLibrary), E(GetModuleInformation), E(EnumResourceNamesA), E(GetFileVersionInfoSizeA), E(GetFileVersionInfoA), E(VerQueryValueA), E(GetFileVersionInfoW), E(VerQueryValueW), E(OpenProcess), E(LocalAlloc), E(LocalFree), E(GlobalLock), E(GlobalUnlock), E(GlobalSize), E(RaiseException), E(UnhandledExceptionFilter), E(TerminateProcess), E(FormatMessageA), E(GetACP), E(GetSystemDefaultLCID), E(GetLocaleInfoW), E(LCMapStringW), E(CompareStringW), E(GetSystemTime), E(SystemTimeToFileTime), E(_localtime64), E(_mktime64), E(_gmtime64), E(strftime), E(GetProcessTimes), E(SetThreadExecutionState), E(GetUserNameA), E(GetComputerNameA), E(GetComputerNameExA), E(GetUserNameW), E(RegisterEventSourceA), E(DeregisterEventSource), E(ReportEventA), E(RegOpenKeyExW), E(RegOpenKeyExA), E(RegCloseKey), E(RegQueryValueExW), E(RegQueryValueExA), E(RegSetValueExA), E(RegEnumKeyExW), E(SteamAPI_Init), E(SteamAPI_Shutdown), E(SteamApps), {0, 0}};
