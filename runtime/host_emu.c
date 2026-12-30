// Host services inside the PC emulator (tools/emu.py), reached with svc instructions.
#include "runtime.h"
#include <reent.h>
#include <stdlib.h>
#include <sys/lock.h>

extern const uint32_t rt_image_size;
#define P(x) ((uint64_t)(uintptr_t)(x))
static uint64_t sys4(int n, uint64_t a, uint64_t b, uint64_t d, uint64_t e)
{
    register uint64_t x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = d, x3 __asm__("x3") = e, x8 __asm__("x8") = n;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory");
    return x0;
}
#define sys(n, a) sys4(n, a, 0, 0, 0)
void host_log(const char *s) { sys(1, P(s)); }
void host_exit(int code) { sys(2, code); __builtin_unreachable(); }
uint64_t host_ticks_ns(void) { return sys(3, 0); }
uint64_t host_time_unix(void) { return sys(4, 0); }

// ---- threads: the emulator switches between them at svc instructions
static uint32_t kernel_lock;
static void take(uint32_t *l) { while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) host_yield(); }
void host_yield(void) { sys(5, 0); }
void host_lock(void) { take(&kernel_lock); }
void host_unlock(void) { __atomic_store_n(&kernel_lock, 0, __ATOMIC_RELEASE); }
void host_wait(uint64_t deadline) { sys4(6, P(&kernel_lock), deadline, 0, 0); take(&kernel_lock); }     // releases it in one step
void host_wake(void) { sys(7, 0); }

// The emulator can only change threads at an svc, so every indirect call or import counts down to one.
void emu_safepoint(void)
{
    static int left = 1000;
    if (--left < 0) left = sys(9, 0);
}

typedef struct { uint8_t tls[256]; struct _reent reent; } Local;
static void set_local(Local *l) { memset(l, 0, sizeof *l); _REENT_INIT_PTR(&l->reent); __asm__ volatile("msr tpidr_el0, %0" : : "r"(l)); }
static Local *local(void) { Local *l; __asm__("mrs %0, tpidr_el0" : "=r"(l)); return l; }
void *__aarch64_read_tp(void) { return local(); }
struct _reent *__syscall_getreent(void) { return &local()->reent; }
typedef struct { void (*fn)(void *); void *arg; } Start;
static void thread_entry(Start *s)
{
    Local l __attribute__((aligned(16)));
    Start t = *s;
    free(s);
    set_local(&l);
    t.fn(t.arg);
}
int host_thread(void (*fn)(void *), void *arg, uint32_t stack)
{
    Start *s = malloc(sizeof *s);
    *s = (Start){fn, arg};
    return sys4(8, P(thread_entry), P(s), stack, 0);
}

// ---- files
int host_open(const char *p, int mode) { return sys4(20, P(p), mode, 0, 0); }
void host_close(int f) { sys(21, f); }
int64_t host_pread(int f, void *b, uint64_t n, uint64_t at) { return sys4(22, f, P(b), n, at); }
int64_t host_pwrite(int f, const void *b, uint64_t n, uint64_t at) { return sys4(23, f, P(b), n, at); }
int64_t host_fsize(int f) { return sys(24, f); }
int host_ftruncate(int f, uint64_t n) { return sys4(25, f, n, 0, 0); }
int host_stat(const char *p, HostStat *st) { return sys4(26, P(p), P(st), 0, 0); }
int host_mkdir(const char *p) { return sys(27, P(p)); }
int host_remove(const char *p) { return sys(28, P(p)); }
int host_rename(const char *a, const char *b) { return sys4(29, P(a), P(b), 0, 0); }
int host_opendir(const char *p) { return sys(30, P(p)); }
int host_readdir(int d, char name[512], HostStat *st) { return sys4(31, d, P(name), P(st), 0); }
void host_closedir(int d) { sys(32, d); }

// ---- what newlib needs
static uint8_t heap[64 << 20] __attribute__((aligned(16)));
static size_t heap_top;
void *_sbrk_r(struct _reent *r, ptrdiff_t n) { (void)r; if (heap_top + n > sizeof heap) return (void *)-1; void *p = heap + heap_top; heap_top += n; return p; }
void __libc_lock_acquire(_LOCK_T *l) { take(l); }
void __libc_lock_release(_LOCK_T *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }
int __libc_lock_try_acquire(_LOCK_T *l) { return __atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE); }
// the lock word holds the owner: its per-thread block's address / 16, which fits as the program lies below 64 GB
void __libc_lock_acquire_recursive(_LOCK_RECURSIVE_T *l)
{
    uint32_t me = P(local()) >> 4, none = 0;
    if (__atomic_load_n(&l->lock, __ATOMIC_RELAXED) != me)
        for (; !__atomic_compare_exchange_n(&l->lock, &none, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); none = 0) host_yield();
    l->counter++;
}
void __libc_lock_release_recursive(_LOCK_RECURSIVE_T *l) { if (!--l->counter) __atomic_store_n(&l->lock, 0, __ATOMIC_RELEASE); }
int __libc_lock_try_acquire_recursive(_LOCK_RECURSIVE_T *l) { __libc_lock_acquire_recursive(l); return 0; }

static Local main_local __attribute__((aligned(16)));
void emu_init(void) { set_local(&main_local); }
void emu_start(uint8_t *mem, uint64_t size)     // the emulator has copied the image already
{
    emu_init();
    rt_init(mem, (uint32_t)size, rt_image_size);
    rt_boot();
    host_exit(0);
}

// ---- OpenGL: calls go straight to the PC's driver (gl_calls.c)
int host_gl_start(void) { return sys(101, 0); }
void host_gl_present(unsigned fb, int w, int h) { sys4(102, fb, w, h, 0); }
