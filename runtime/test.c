// Tests of threads, waiting and files through the same calls the game makes; the guest threads' code is native. Run: bash build.sh test, then emu.py with EMU_ENTRY=emu_test.
#include "runtime.h"
#include <stdio.h>

extern const uint32_t rt_image_size;
void emu_init(void);
enum { WORKERS = 6, ROUNDS = 400 };
static uint32_t cs, mutex, sem, start, tick, tick_ack, done_sem, plain_cs, plain_mutex, in_sem, max_in_sem, apc_count, consumed, tls;

static uint32_t call(Cpu *c, const char *name, int n, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f, uint32_t g)
{
    return rt_callback(c, rt_native(name), n, a, b, d, e, f, g);
}
static uint32_t call7(Cpu *c, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f, uint32_t g, uint32_t h)
{
    return rt_callback(c, rt_native("CreateFileW"), 7, a, b, d, e, f, g, h);
}
#define W1(f, a) call(c, #f, 1, a, 0, 0, 0, 0, 0)
#define W2(f, a, b) call(c, #f, 2, a, b, 0, 0, 0, 0)
#define W3(f, a, b, d) call(c, #f, 3, a, b, d, 0, 0, 0)
#define W4(f, a, b, d, e) call(c, #f, 4, a, b, d, e, 0, 0)
#define CHECK(x) do { if (!(x)) { logf_("FAIL line %d: %s", __LINE__, #x); host_exit(1); } } while (0)

static void t_worker(Cpu *c)
{
    uint32_t id = ARG(0);
    CHECK(W2(WaitForSingleObject, start, -1) == 0);
    W2(TlsSetValue, tls, id * 1000);
    for (int i = 0; i < ROUNDS; i++) {
        W1(EnterCriticalSection, cs);
        W1(EnterCriticalSection, cs);
        uint32_t v = plain_cs;
        if (i % 7 == 0) W1(Sleep, 0);
        plain_cs = v + 1;
        W1(LeaveCriticalSection, cs);
        W1(LeaveCriticalSection, cs);

        CHECK(W2(WaitForSingleObject, mutex, -1) == 0);
        v = plain_mutex;
        if (i % 5 == 0) W1(Sleep, 1);
        plain_mutex = v + 1;
        CHECK(W1(ReleaseMutex, mutex));

        CHECK(W2(WaitForSingleObject, sem, -1) == 0);
        uint32_t in = __atomic_add_fetch(&in_sem, 1, __ATOMIC_SEQ_CST);
        if (in > max_in_sem) max_in_sem = in;
        W1(Sleep, i % 3 == 0);
        __atomic_sub_fetch(&in_sem, 1, __ATOMIC_SEQ_CST);
        W3(ReleaseSemaphore, sem, 1, 0);

        uint32_t p = gm_alloc(16 + i % 900);
        memset(c->mem + p, id, 16 + i % 900);
        W1(SwitchToThread_, 0);
        for (uint32_t k = 0; k < 16u + i % 900; k++) CHECK(c->mem[p + k] == id);
        gm_free(p);
        CHECK(W1(TlsGetValue, tls) == id * 1000);
    }
    W3(ReleaseSemaphore, done_sem, 1, 0);
    STD_RET(1, 100 + id);
}
static void t_yield(Cpu *c) { host_yield(); STD_RET(1, 0); }
static void t_ping(Cpu *c)                          // auto-reset events: each signal wakes exactly one waiter once
{
    for (int i = 0; i < ROUNDS; i++) { CHECK(W2(WaitForSingleObject, tick, -1) == 0); consumed++; W1(SetEvent, tick_ack); }
    STD_RET(1, 7);
}
static void t_apc(Cpu *c) { apc_count += ARG(0); STD_RET(1, 0); }
static void t_alert(Cpu *c) { while (apc_count < 30) CHECK(W2(SleepEx, -1, 1) == 0xc0); STD_RET(1, 9); }

const Native natives_test[] = {{"t_worker", t_worker}, {"SwitchToThread_", t_yield}, {"t_ping", t_ping}, {"t_apc", t_apc}, {"t_alert", t_alert}, {0, 0}};

static uint32_t text(const char *s, int wide)         // guest copy, never freed
{
    uint32_t n = strlen(s) + 1, p = gm_alloc(2 * n);
    if (wide) from_utf8(g_mem, p, n, s); else memcpy(g_mem + p, s, n);
    return p;
}
static uint32_t opened(Cpu *c, const char *path, uint32_t access, uint32_t how)
{
    return call7(c, text(path, 1), access, 1, 0, how, 0x80, 0);
}
#define T "C:\\Users\\Player\\ftest"
#define ERR() call(c, "GetLastError", 0, 0, 0, 0, 0, 0, 0)
static void files(Cpu *c)
{
    uint8_t *m = c->mem;
    uint32_t n = gm_alloc(16), b = gm_alloc(100000), d = gm_alloc(600), hi = gm_alloc(4);
    const uint32_t RD = 0x80000000, WR = 0x40000000;
    // leftovers of an earlier run
    W1(DeleteFileW, text(T "\\a.bin", 1)); W1(DeleteFileW, text(T "\\B.txt", 1)); W1(DeleteFileW, text(T "\\c.txt", 1)); W1(RemoveDirectoryW, text(T, 1));
    CHECK(opened(c, T "\\a.bin", WR, 2) == -1u && ERR() == 3);       // folder missing
    CHECK(W2(CreateDirectoryW, text(T, 1), 0) == 1);
    CHECK(W2(CreateDirectoryW, text(T, 1), 0) == 0 && ERR() == 183);
    CHECK(opened(c, T "\\a.bin", RD, 3) == -1u && ERR() == 2);       // file missing
    uint32_t f = opened(c, T "\\a.bin", RD | WR, 1);
    CHECK(f != -1u);
    for (int i = 0; i < 100000; i++) m[b + i] = i * 7 + (i >> 8);
    CHECK(call(c, "WriteFile", 5, f, b, 100000, n, 0, 0) && rd32(m, n) == 100000);
    CHECK(W4(SetFilePointer, f, 0, 0, 1) == 100000 && W4(SetFilePointer, f, -10, 0, 2) == 99990 && W2(GetFileSize, f, 0) == 100000);
    memset(m + b, 0, 100000);
    CHECK(call(c, "ReadFile", 5, f, b, 50, n, 0, 0) && rd32(m, n) == 10 && m[b] == (uint8_t)(99990 * 7 + (99990 >> 8)));
    CHECK(call(c, "ReadFile", 5, f, b, 50, n, 0, 0) && rd32(m, n) == 0);                   // end of file: success, 0 bytes
    wr32(m, hi, 0);
    CHECK(W4(SetFilePointer, f, 1234, hi, 0) == 1234 && call(c, "ReadFile", 5, f, b, 1000, n, 0, 0));
    for (int i = 0; i < 1000; i++) CHECK(m[b + i] == (uint8_t)((i + 1234) * 7 + ((i + 1234) >> 8)));
    CHECK(W4(SetFilePointer, f, 500, 0, 0) == 500 && W1(SetEndOfFile, f) && W2(GetFileSize, f, 0) == 500);
    CHECK(W4(SetFilePointer, f, -1, 0, 0) == -1u && ERR() == 131);
    CHECK(W1(CloseHandle, f) && !W1(CloseHandle, f));
    CHECK(opened(c, T "\\A.BIN", WR, 1) == -1u && ERR() == 80);
    CHECK(W3(CopyFileW, text(T "\\a.bin", 1), text(T "\\B.txt", 1), 1) && !W3(CopyFileW, text(T "\\a.bin", 1), text(T "\\B.txt", 1), 1));
    CHECK(W3(MoveFileExW, text(T "\\B.txt", 1), text(T "\\c.txt", 1), 0) && W1(GetFileAttributesW, text(T "\\b.txt", 1)) == -1u);
    CHECK(W1(GetFileAttributesW, text(T "\\x\\..\\C.TXT", 1)) == 0x20 && W1(GetFileAttributesW, text("C:/Users/Player/ftest/", 1)) == 0x10);
    char seen[100] = "", one[64];
    uint32_t h = W2(FindFirstFileW, text(T "\\*", 1), d), k = 0;
    CHECK(h != -1u);
    do { to_utf8(m, d + 44, -1, one, 64); strcat(strcat(seen, one), "|"); } while (W2(FindNextFileW, h, d) && ++k < 9);
    CHECK(ERR() == 18 && !strcmp(seen, ".|..|a.bin|c.txt|") && rd32(m, d + 32) == 500 && W1(FindClose, h));
    CHECK(W2(FindFirstFileW, text(T "\\*.dat", 1), d) == -1u && ERR() == 2);
    CHECK(!W1(RemoveDirectoryW, text(T, 1)) && W1(DeleteFileW, text(T "\\a.bin", 1)) && W1(DeleteFileW, text(T "\\c.txt", 1)) && W1(RemoveDirectoryW, text(T, 1)));
    // the game's folder can be read but never changed
    #define GAME "C:\\Games\\SPORE\\"
    CHECK(opened(c, GAME "Data\\new.txt", WR, 2) == -1u && ERR() == 5 && opened(c, GAME "Data\\Config\\Properties.txt", RD | WR, 3) == -1u);
    CHECK(!W1(DeleteFileW, text(GAME "Data\\Config\\Properties.txt", 1)) && !W2(CreateDirectoryW, text(GAME "x", 1), 0));
    CHECK(!W3(MoveFileExW, text(GAME "EULA.txt", 1), text("C:\\Users\\Player\\EULA.txt", 1), 1));
    f = opened(c, "..\\Data\\Spore_Game.package", RD, 3);                  // relative to the program's folder
    CHECK(f != -1u && call(c, "ReadFile", 5, f, b, 4, n, 0, 0) && !memcmp(m + b, "DBPF", 4) && W1(CloseHandle, f));
    f = opened(c, GAME "Data\\Spore_Audio1.package", RD, 3);
    CHECK(W4(SetFilePointer, f, 0, 0, 2) == W2(GetFileSize, f, 0) && W1(CloseHandle, f));
    logf_("files PASS");
}

// The NEON versions of the vector operations against the plain ones, with random values and values at the limits.
static uint32_t rnd32(void) { static uint32_t s = 12345; s ^= s << 13; s ^= s >> 17; return s ^= s << 5; }
static uint32_t odd32(void)
{
    static const uint32_t v[] = {0, 0x7fff7fff, 0x80008000, 0xffffffff, 0x7f7f7f7f, 0x80808080, 0x80000000, 0x7fffffff, 0x00ff0100, 0xff800080};
    uint32_t r = rnd32();
    return r & 0x300 ? rnd32() : v[r % 10];
}
static void neon(void)
{
    unsigned bad = 0;
    for (int k = 0; k < 20000; k++) {
        u4 a = {odd32(), odd32(), odd32(), odd32()}, b = {odd32(), odd32(), odd32(), odd32()};
        uint64_t x = (uint64_t)odd32() << 32 | odd32(), y = (uint64_t)odd32() << 32 | odd32(), n = k % 71 == 70 ? y : k % 71;
        #define SAME(name, p, q) { u4 r = name##_128(a, p), s = plain_##name##_128(a, p); \
            if (memcmp(&r, &s, 16) || name##_64(x, q) != plain_##name##_64(x, q)) { if (bad++ < 10) logf_("%s differs", #name); } }
        SAME(packssdw, b, y)
        SAME(packsswb, b, y)
        SAME(packuswb, b, y)
        SAME(paddb, b, y)
        SAME(paddd, b, y)
        SAME(paddsw, b, y)
        SAME(paddusb, b, y)
        SAME(paddw, b, y)
        SAME(pand, b, y)
        SAME(pcmpgtd, b, y)
        SAME(pmaddwd, b, y)
        SAME(pmaxub, b, y)
        SAME(pminub, b, y)
        SAME(pmulhw, b, y)
        SAME(pmullw, b, y)
        SAME(por, b, y)
        SAME(psubb, b, y)
        SAME(psubd, b, y)
        SAME(psubsw, b, y)
        SAME(psubw, b, y)
        SAME(punpckhbw, b, y)
        SAME(punpckhdq, b, y)
        SAME(punpckhqdq, b, y)
        SAME(punpckhwd, b, y)
        SAME(punpcklbw, b, y)
        SAME(punpckldq, b, y)
        SAME(punpcklqdq, b, y)
        SAME(punpcklwd, b, y)
        SAME(pxor, b, y)
        SAME(pslld, n, n)
        SAME(psllq, n, n)
        SAME(psllw, n, n)
        SAME(psrad, n, n)
        SAME(psraw, n, n)
        SAME(psrld, n, n)
        SAME(psrlq, n, n)
        SAME(psrlw, n, n)
    }
    CHECK(!bad);
    logf_("vector operations PASS");
}

void emu_test(uint8_t *mem, uint64_t size)
{
    emu_init();
    rt_init(mem, (uint32_t)size, rt_image_size);
    Cpu *c = rt_prepare();
    neon();
    cs = gm_alloc(24);
    W1(InitializeCriticalSection, cs);
    mutex = W3(CreateMutexA, 0, 0, 0);
    sem = W4(CreateSemaphoreA, 0, 2, 2, 0);
    done_sem = W4(CreateSemaphoreA, 0, 0, 100, 0);
    start = W4(CreateEventA, 0, 1, 0, 0);
    tick = W4(CreateEventA, 0, 0, 0, 0);
    tick_ack = W4(CreateEventA, 0, 0, 0, 0);
    tls = call(c, "TlsAlloc", 0, 0, 0, 0, 0, 0, 0);
    uint32_t list = gm_alloc(256), code = gm_alloc(4);
    for (int i = 0; i < WORKERS; i++) wr32(mem, list + 4 * i, call(c, "CreateThread", 6, 0, 0, rt_native("t_worker"), i + 1, i % 2 ? 4 : 0, 0));
    for (int i = 1; i < WORKERS; i += 2) CHECK(W1(ResumeThread, rd32(mem, list + 4 * i)) == 1);
    CHECK(W4(WaitForMultipleObjects, WORKERS, list, 1, 30) == 0x102);       // nobody may pass the start event
    W1(SetEvent, start);
    CHECK(W4(WaitForMultipleObjects, WORKERS, list, 1, -1) == 0);
    for (int i = 0; i < WORKERS; i++) {
        CHECK(W2(GetExitCodeThread, rd32(mem, list + 4 * i), code) && rd32(mem, code) == 101u + i);
        CHECK(W2(WaitForSingleObject, done_sem, 0) == 0);
        CHECK(W1(CloseHandle, rd32(mem, list + 4 * i)));
    }
    CHECK(W2(WaitForSingleObject, done_sem, 0) == 0x102);
    logf_("critical section %u, mutex %u, semaphore at most %u", plain_cs, plain_mutex, max_in_sem);
    CHECK(plain_cs == WORKERS * ROUNDS && plain_mutex == WORKERS * ROUNDS && max_in_sem == 2 && in_sem == 0);

    uint32_t t = call(c, "CreateThread", 6, 0, 0, rt_native("t_ping"), 0, 0, 0);
    for (int i = 0; i < ROUNDS; i++) { W1(SetEvent, tick); CHECK(W2(WaitForSingleObject, tick_ack, -1) == 0); CHECK(consumed == i + 1u); }
    CHECK(W2(WaitForSingleObject, t, -1) == 0);
    t = call(c, "CreateThread", 6, 0, 0, rt_native("t_alert"), 0, 0, 0);
    for (int i = 0; i < 30; i++) { CHECK(W3(QueueUserAPC, rt_native("t_apc"), t, 1)); W1(Sleep, i % 2); }
    CHECK(W2(WaitForSingleObject, t, -1) == 0 && apc_count == 30);
    uint32_t t0 = call(c, "GetTickCount", 0, 0, 0, 0, 0, 0, 0);
    W1(Sleep, 250);
    uint32_t dt = call(c, "GetTickCount", 0, 0, 0, 0, 0, 0, 0) - t0;
    CHECK(dt >= 249 && dt < 2000);
    CHECK(W2(WaitForSingleObject, 0x4444, 0) == 0xffffffff);
    files(c);
    logf_("PASS");
    host_exit(0);
}
