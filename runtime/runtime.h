// Shared declarations of the runtime around the translated code.
#pragma once
#include "guest.h"
#include <stdarg.h>
#include <stddef.h>

typedef void (*GuestFn)(Cpu *c);
typedef struct { uint32_t addr; GuestFn fn; } FuncEntry;
extern const FuncEntry rt_functions[];          // sorted by address, generated
extern const unsigned rt_function_count;

typedef struct { const char *name; uint32_t iat; GuestFn fn; } ImportEntry;
extern ImportEntry rt_imports[];                // generated; fn is NULL when not implemented
extern const unsigned rt_import_count;

// ---- guest address space: one contiguous block starting at guest address 0
enum {
    GUEST_TIB = 0x10000,            // thread information block of the main thread
    GUEST_THUNKS = 0x20000,         // one 16-byte slot per imported function
    GUEST_DATA = 0x30000,           // variables exported by the C runtime, command line
    GUEST_STACK = 0x100000,         // main thread stack, grows down from GUEST_STACK_TOP
    GUEST_STACK_TOP = 0x300000,
    GUEST_IMAGE = 0x400000,
};
extern uint8_t *g_mem;
extern uint32_t g_heap_start, g_mem_size;       // guest range handed out by the page allocator

void rt_init(uint8_t *mem, uint32_t size, uint32_t image_size);   // image already copied to GUEST_IMAGE
Cpu *rt_prepare(void);
void rt_boot(void);

uint32_t gm_pages(uint32_t size);               // zeroed, 64 KB aligned; 0 on failure
void gm_unpages(uint32_t addr, uint32_t size);
uint32_t gm_alloc(uint32_t size);
void gm_free(uint32_t addr);
uint32_t gm_size(uint32_t addr);

// ---- imported functions: arguments are on the guest stack above the return address
#define ARG(n) rd32(c->mem, c->esp + 4 + 4 * (n))
#define PTR(a) ((void *)(c->mem + (uint32_t)(a)))
#define CDECL_RET(v) do { c->eax = (uint32_t)(v); c->esp += 4; return; } while (0)
#define STD_RET(n, v) do { uint32_t v_ = (uint32_t)(v); c->eax = v_; c->esp += 4 + 4 * (n); return; } while (0)
#define FP_RET(v) do { FPUSH(v); c->esp += 4; return; } while (0)
uint32_t rt_callback(Cpu *c, uint32_t fn, unsigned n, ...);    // call guest code from native code

// ---- services of the machine we run on (host_emu.c or host_nx.c)
void host_log(const char *s);
void host_exit(int code) __attribute__((noreturn));
uint64_t host_ticks_ns(void);
uint64_t host_time_unix(void);
// One lock guards all kernel-like state. host_wait releases it, sleeps until the next host_wake or the
// deadline (host_ticks_ns time, UINT64_MAX for none), and takes it again.
void host_lock(void);
void host_unlock(void);
void host_wait(uint64_t deadline_ns);
void host_wake(void);
void host_yield(void);
int host_thread(void (*fn)(void *), void *arg, uint32_t stack);     // 0 on failure

// Files. Paths are UTF-8, separated by '/', and start with "game/" (never written) or "user/".
typedef struct { uint32_t dir; uint32_t pad; uint64_t size; uint64_t mtime; } HostStat;    // mtime: Unix seconds
enum { HF_WRITE = 1, HF_CREATE = 2, HF_TRUNC = 4 };
int host_open(const char *path, int mode);                          // -1 on failure
void host_close(int f);
int64_t host_pread(int f, void *buf, uint64_t n, uint64_t off);
int64_t host_pwrite(int f, const void *buf, uint64_t n, uint64_t off);
int64_t host_fsize(int f);
int host_ftruncate(int f, uint64_t size);                           // the rest return 0 on success
int host_stat(const char *path, HostStat *st);
int host_mkdir(const char *path);
int host_remove(const char *path);
int host_rename(const char *from, const char *to);
int host_opendir(const char *path);                                 // -1 on failure
int host_readdir(int d, char name[512], HostStat *st);              // 1 when an entry was read
void host_closedir(int d);

// ---- natives and state shared between the runtime's files
typedef struct { const char *name; GuestFn fn; } Native;
#define E(name) {#name, n_##name}
#define N(name) static void n_##name(Cpu *c)
#define LAST_ERROR (c->fs + 0x34)
#define SET_ERROR(e) wr32(c->mem, LAST_ERROR, (e))
uint32_t gm_alloc_aligned(uint32_t size, uint32_t align);
uint32_t gm_region(uint32_t a, uint32_t *size);
uint32_t rt_static(const void *p, uint32_t n);
uint32_t rt_native(const char *name);        // guest address of a native function, 0 when there is none
void rt_thread_block(uint32_t tib, uint32_t lo, uint32_t hi, uint32_t tid);
void rt_tls_callbacks(Cpu *c, uint32_t reason);
void rt_stop(Cpu *c, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));

// kernel objects (threads.c)
enum { K_FREE, K_MUTEX, K_EVENT, K_SEMAPHORE, K_THREAD, K_FILE, K_FIND };
typedef struct Object {
    uint8_t kind, manual;
    int32_t refs, count;            // count > 0: signalled
    uint32_t owner, depth;          // mutex
    char name[64];
    uint32_t tid, exit_code, entry, arg, tib, stack; int suspended, priority; // thread
    uint32_t apc[32][2]; int apcs;
    int fd, writable, append; uint64_t pos; char *path;                       // file, find
    struct FindList *find;
} Object;
uint32_t ko_new(int kind, Object **o);      // new object and a handle to it; call with the lock held
Object *ko_get(uint32_t handle, int kind);  // NULL when the handle is not of this kind (0: any)
void file_release(Object *o);

// Input from the host, in window coordinates and Windows key codes (user.c); callable from any thread.
enum { IN_LEFT = 1, IN_RIGHT = 2, IN_MIDDLE = 16 };                         // the MK_ values
void in_mouse(int x, int y, int buttons, int wheel);        // state of the buttons now; wheel in notches
void in_key(int vk, int down);                              // key code only, no text
void in_char(int unit);                                     // text, one UTF-16 unit at a time
void in_cursor(int *x, int *y);                             // where the game believes the cursor is
typedef struct { int w, h, hot_x, hot_y; uint32_t id; const uint32_t *pixels; } Pointer;       // BGRA, top row first; id changes with the picture
int in_pointer(Pointer *p, int *x, int *y);                 // 0 while the game hides the pointer
uint8_t *rt_load_file(Cpu *c, int arg, int wide, uint32_t *size);       // file named by an argument of the current native; free() it

int to_utf8(const uint8_t *m, uint32_t w, int len, char *out, int size);    // len -1: up to the zero; returns bytes
int from_utf8(uint8_t *m, uint32_t w, int size, const char *s);             // returns units written without the zero
int wstr_ieq(const char *a, const char *b);
int rt_format(Cpu *c, char *out, uint32_t size, const char *f, uint32_t ap);
int rt_film(void);                                          // a film is shown: much work for the processor, hardly any for the graphics chip
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
