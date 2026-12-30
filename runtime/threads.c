// Threads, waiting, and the kernel objects behind Windows handles.
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

enum { MAX_HANDLES = 8192, INFINITE = 0xffffffff, CUR_PROCESS = 0xffffffff, CUR_THREAD = 0xfffffffe };
static Object *handles[MAX_HANDLES];                // handle = 4 * index
static uint32_t handle_hint = 1, next_tid = 2;
#define TID rd32(c->mem, c->fs + 0x24)

static uint32_t new_handle(Object *o)
{
    for (uint32_t i = 0; i < MAX_HANDLES; i++) {
        uint32_t k = (handle_hint + i) % MAX_HANDLES;
        if (!k || handles[k]) continue;
        handles[k] = o;
        o->refs++;
        handle_hint = k + 1;
        return 4 * k;
    }
    logf_("STOP: out of handles");
    host_exit(9);
}

uint32_t ko_new(int kind, Object **o)
{
    *o = calloc(1, sizeof **o);
    if (!*o) { host_log("STOP: native memory exhausted"); host_exit(9); }
    (*o)->kind = kind;
    (*o)->fd = -1;
    return new_handle(*o);
}

Object *ko_get(uint32_t h, int kind)
{
    Object *o = h % 4 == 0 && h / 4 < MAX_HANDLES ? handles[h / 4] : NULL;
    return o && (!kind || o->kind == kind) ? o : NULL;
}

static void unref(Object *o)
{
    if (--o->refs) return;
    if (o->kind == K_FILE || o->kind == K_FIND) file_release(o);
    free(o);
}

// the calling thread's own object, kept in the TIB as a handle that is never closed
static Object *self(Cpu *c)
{
    uint32_t h = rd32(c->mem, c->fs + 0xf00);
    if (!h) {                                       // main thread, first use
        Object *o;
        h = ko_new(K_THREAD, &o);
        o->tid = TID;
        wr32(c->mem, c->fs + 0xf00, h);
    }
    return handles[h / 4];
}
static Object *thread_of(Cpu *c, uint32_t h) { return h == CUR_THREAD ? self(c) : ko_get(h, K_THREAD); }

N(CloseHandle)
{
    uint32_t h = ARG(0);
    host_lock();
    Object *o = ko_get(h, 0);
    if (o) { handles[h / 4] = NULL; unref(o); }
    host_unlock();
    if (!o && h != CUR_PROCESS && h != CUR_THREAD) { SET_ERROR(6); STD_RET(1, 0); }
    STD_RET(1, 1);
}
N(DuplicateHandle)
{
    uint32_t h = ARG(1), r = 0;
    host_lock();
    Object *o = h == CUR_THREAD ? self(c) : ko_get(h, 0);
    if (o) {
        r = new_handle(o);
        if (ARG(6) & 1 && h != CUR_THREAD) { handles[h / 4] = NULL; unref(o); }     // close the source
    } else if (h == CUR_PROCESS) r = h;
    host_unlock();
    if (r && ARG(3)) wr32(c->mem, ARG(3), r);
    if (!r) SET_ERROR(6);
    STD_RET(7, r != 0);
}

// ---- mutexes, events, semaphores
static uint32_t create(Cpu *c, int kind, uint32_t name, Object **out)
{
    const char *n = name ? PTR(name) : "";
    host_lock();
    for (uint32_t k = 1; *n && k < MAX_HANDLES; k++)
        if (handles[k] && handles[k]->kind == kind && !strncmp(handles[k]->name, n, 63)) {
            uint32_t h = new_handle(handles[k]);
            *out = NULL;
            SET_ERROR(183);                         // already exists
            return h;
        }
    uint32_t h = ko_new(kind, out);
    snprintf((*out)->name, sizeof (*out)->name, "%s", n);
    SET_ERROR(0);
    return h;                                       // the lock is still held
}
N(CreateMutexA)
{
    Object *o;
    uint32_t h = create(c, K_MUTEX, ARG(2), &o);
    if (o) { o->count = !ARG(1); if (ARG(1)) { o->owner = TID; o->depth = 1; } }
    host_unlock();
    STD_RET(3, h);
}
N(CreateEventA)
{
    Object *o;
    uint32_t h = create(c, K_EVENT, ARG(3), &o);
    if (o) { o->manual = ARG(1) != 0; o->count = ARG(2) != 0; }
    host_unlock();
    STD_RET(4, h);
}
N(CreateSemaphoreA)
{
    Object *o;
    uint32_t h = create(c, K_SEMAPHORE, ARG(3), &o);
    if (o) { o->count = ARG(1); o->depth = ARG(2); }
    host_unlock();
    STD_RET(4, h);
}
N(ReleaseMutex)
{
    int ok = 0;
    host_lock();
    Object *o = ko_get(ARG(0), K_MUTEX);
    if (o && o->owner == TID && o->depth) {
        ok = 1;
        if (!--o->depth) { o->owner = 0; o->count = 1; host_wake(); }
    }
    host_unlock();
    if (!ok) SET_ERROR(288);
    STD_RET(1, ok);
}
static void set_event(Cpu *c, int v)
{
    host_lock();
    Object *o = ko_get(ARG(0), K_EVENT);
    if (o) { o->count = v; if (v) host_wake(); }
    host_unlock();
    if (!o) SET_ERROR(6);
    STD_RET(1, o != NULL);
}
N(SetEvent) { set_event(c, 1); }
N(ResetEvent) { set_event(c, 0); }
N(ReleaseSemaphore)
{
    int ok = 0;
    host_lock();
    Object *o = ko_get(ARG(0), K_SEMAPHORE);
    if (o && (int32_t)ARG(1) > 0 && (int64_t)o->count + ARG(1) <= (int32_t)o->depth) {
        ok = 1;
        if (ARG(2)) wr32(c->mem, ARG(2), o->count);
        o->count += ARG(1);
        host_wake();
    }
    host_unlock();
    if (!ok) SET_ERROR(298);
    STD_RET(3, ok);
}

// ---- waiting
static int ready(Cpu *c, Object *o) { return o->count > 0 || (o->kind == K_MUTEX && o->owner == TID); }
static void take(Cpu *c, Object *o)
{
    if (o->kind == K_MUTEX) { o->owner = TID; o->depth++; o->count = 0; }
    else if (o->kind == K_SEMAPHORE || (o->kind == K_EVENT && !o->manual)) o->count--;
}
static uint64_t deadline(uint32_t ms) { return ms == INFINITE ? UINT64_MAX : host_ticks_ns() + ms * 1000000ull; }

static uint32_t wait_for(Cpu *c, const uint32_t *h, uint32_t n, int all, uint32_t ms, int alertable)
{
    uint64_t end = deadline(ms);
    Object *o[64];
    host_lock();
    Object *me = self(c);
    for (uint32_t i = 0; i < n; i++) {
        o[i] = h[i] == CUR_THREAD ? me : ko_get(h[i], 0);
        if (!o[i]) { host_unlock(); SET_ERROR(6); return 0xffffffff; }
    }
    for (uint32_t i = 0; i < n; i++) o[i]->refs++;  // stays valid if another thread closes the handle
    uint32_t r;
    for (;;) {
        if (alertable && me->apcs) {
            uint32_t fn = me->apc[0][0], arg = me->apc[0][1];
            memmove(me->apc, me->apc + 1, --me->apcs * sizeof me->apc[0]);
            host_unlock();
            rt_callback(c, fn, 1, arg);
            host_lock();
            if (me->apcs) continue;
            r = 0xc0;
            break;
        }
        uint32_t k = 0;
        if (all) { while (k < n && ready(c, o[k])) k++; if (n && k == n) { for (k = 0; k < n; k++) take(c, o[k]); r = 0; break; } }
        else { while (k < n && !ready(c, o[k])) k++; if (k < n) { take(c, o[k]); r = k; break; } }
        if (end != UINT64_MAX && host_ticks_ns() >= end) { r = 0x102; break; }
        host_wait(end);
    }
    for (uint32_t i = 0; i < n; i++) unref(o[i]);
    host_unlock();
    return r;
}
N(WaitForSingleObject) { uint32_t h = ARG(0); STD_RET(2, wait_for(c, &h, 1, 0, ARG(1), 0)); }
static void wait_many(Cpu *c, int alertable, int args)
{
    uint32_t h[64], n = ARG(0);
    if (n > 64) { SET_ERROR(87); STD_RET(args, 0xffffffff); }
    memcpy(h, PTR(ARG(1)), 4 * n);
    STD_RET(args, wait_for(c, h, n, ARG(2) != 0, ARG(3), alertable));
}
N(WaitForMultipleObjects) { wait_many(c, 0, 4); }
N(WaitForMultipleObjectsEx) { wait_many(c, ARG(4) != 0, 5); }
static uint32_t do_sleep(Cpu *c, uint32_t ms, int alertable)
{
    if (!ms && !(alertable && self(c)->apcs)) { host_yield(); return 0; }
    uint32_t r = wait_for(c, NULL, 0, 0, ms, alertable);
    return r == 0xc0 ? r : 0;
}
N(Sleep) { do_sleep(c, ARG(0), 0); STD_RET(1, 0); }
N(SleepEx) { STD_RET(2, do_sleep(c, ARG(0), ARG(1) != 0)); }

// ---- threads
static void thread_main(void *p)
{
    Object *o = p;
    Cpu state __attribute__((aligned(16))) = {0}, *c = &state;
    c->mem = g_mem;
    c->fs = o->tib;
    c->esp = rd32(g_mem, o->tib + 4) - 0x100;
    c->cw = 0x27f;
    c->mxcsr = 0x1f80;
    host_lock();
    while (o->suspended) host_wait(UINT64_MAX);
    host_unlock();
    rt_tls_callbacks(c, 2);
    uint32_t code = rt_callback(c, o->entry, 1, o->arg);
    rt_tls_callbacks(c, 3);
    uint32_t tls = rd32(g_mem, o->tib + 0x2c), keep = rd32(g_mem, o->tib + 0xf00);
    gm_free(rd32(g_mem, tls));
    gm_free(tls);
    gm_unpages(o->stack, 0);                        // also holds the TIB
    host_lock();
    o->exit_code = code;
    o->count = 1;
    handles[keep / 4] = NULL;
    unref(o);
    unref(o);
    host_wake();
    host_unlock();
}

static uint32_t start_thread(Cpu *c, uint32_t stack, uint32_t entry, uint32_t arg, uint32_t flags, uint32_t tid_out)
{
    if (stack < 0x100000) stack = 0x100000;
    Object *o;
    uint32_t base = gm_pages(stack + 0x10000);      // thread information block first, then the stack
    if (!base) { SET_ERROR(8); return 0; }
    host_lock();
    uint32_t h = ko_new(K_THREAD, &o), keep = new_handle(o), tid = next_tid++;
    o->refs++;                                      // held by the running thread
    o->tid = tid; o->entry = entry; o->arg = arg; o->tib = base; o->stack = base; o->exit_code = 259;
    o->suspended = flags & 4 ? 1 : 0;
    host_unlock();
    rt_thread_block(base, base + 0x10000, base + 0x10000 + stack, tid);
    wr32(g_mem, base + 0xf00, keep);
    if (tid_out) wr32(c->mem, tid_out, tid);
    logf_("thread %u: entry %x, argument %x, stack %u KB%s", tid, entry, arg, stack >> 10, flags & 4 ? ", suspended" : "");
    if (!host_thread(thread_main, o, stack)) rt_stop(c, "cannot create a thread");
    return h;
}
N(CreateThread) { STD_RET(6, start_thread(c, ARG(1), ARG(2), ARG(3), ARG(4), ARG(5))); }
N(_beginthreadex) { CDECL_RET(start_thread(c, ARG(1), ARG(2), ARG(3), ARG(4), ARG(5))); }
N(ResumeThread)
{
    uint32_t old = 0xffffffff;
    host_lock();
    Object *o = thread_of(c, ARG(0));
    if (o) { old = o->suspended; if (old) o->suspended--; host_wake(); }
    host_unlock();
    STD_RET(1, old);
}
N(GetExitCodeThread)
{
    host_lock();
    Object *o = thread_of(c, ARG(0));
    if (o) wr32(c->mem, ARG(1), o->count > 0 ? o->exit_code : 259);
    host_unlock();
    STD_RET(2, o != NULL);
}
N(QueueUserAPC)
{
    int ok = 0;
    host_lock();
    Object *o = thread_of(c, ARG(1));
    if (o && o->apcs < 32) { o->apc[o->apcs][0] = ARG(0); o->apc[o->apcs++][1] = ARG(2); ok = 1; host_wake(); }
    host_unlock();
    STD_RET(3, ok);
}
N(GetThreadPriority) { host_lock(); Object *o = thread_of(c, ARG(0)); int p = o ? o->priority : 0x7fffffff; host_unlock(); STD_RET(1, p); }
N(SetThreadPriority) { host_lock(); Object *o = thread_of(c, ARG(0)); if (o) o->priority = ARG(1); host_unlock(); STD_RET(2, o != NULL); }
N(SetThreadAffinityMask) { STD_RET(2, 7); }
N(SetThreadIdealProcessor) { STD_RET(2, 0); }
N(GetProcessAffinityMask) { wr32(c->mem, ARG(1), 7); wr32(c->mem, ARG(2), 7); STD_RET(3, 1); }
N(SetProcessAffinityMask) { STD_RET(2, 1); }

// ---- critical sections: {debug info, lock count, recursion count, owner, semaphore, spin count}
static int cs_waiters;
static void cs_init(Cpu *c, uint32_t p) { memset(PTR(p), 0, 24); wr32(c->mem, p + 4, -1); }
static int cs_try(Cpu *c, uint32_t p)
{
    uint32_t me = TID, *owner = PTR(p + 12), free_ = 0;
    if (__atomic_load_n(owner, __ATOMIC_RELAXED) != me && !__atomic_compare_exchange_n(owner, &free_, me, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return 0;
    wr32(c->mem, p + 8, rd32(c->mem, p + 8) + 1);
    return 1;
}
static void cs_enter(Cpu *c, uint32_t p)
{
    if (cs_try(c, p)) return;
    host_lock();
    __atomic_add_fetch(&cs_waiters, 1, __ATOMIC_SEQ_CST);
    while (!cs_try(c, p)) host_wait(UINT64_MAX);
    __atomic_sub_fetch(&cs_waiters, 1, __ATOMIC_SEQ_CST);
    host_unlock();
}
static void cs_leave(Cpu *c, uint32_t p)
{
    uint32_t n = rd32(c->mem, p + 8) - 1;
    wr32(c->mem, p + 8, n);
    if (n) return;
    __atomic_store_n((uint32_t *)PTR(p + 12), 0, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&cs_waiters, __ATOMIC_SEQ_CST)) { host_lock(); host_wake(); host_unlock(); }
}
N(InitializeCriticalSection) { cs_init(c, ARG(0)); STD_RET(1, 0); }
N(InitializeCriticalSectionAndSpinCount) { cs_init(c, ARG(0)); STD_RET(2, 1); }
N(EnterCriticalSection) { cs_enter(c, ARG(0)); STD_RET(1, 0); }
N(TryEnterCriticalSection) { STD_RET(1, cs_try(c, ARG(0))); }
N(LeaveCriticalSection) { cs_leave(c, ARG(0)); STD_RET(1, 0); }
N(DeleteCriticalSection) { STD_RET(1, 0); }

// ---- thread local storage: slots live in the TIB at 0xe10
static uint64_t tls_used;
N(TlsAlloc)
{
    uint32_t r = 0xffffffff;
    host_lock();
    for (int i = 0; i < 60; i++) if (!(tls_used >> i & 1)) { tls_used |= 1ull << i; r = i; break; }
    host_unlock();
    if (r != 0xffffffff) wr32(c->mem, c->fs + 0xe10 + 4 * r, 0);
    STD_RET(0, r);
}
N(TlsFree) { host_lock(); if (ARG(0) < 60) tls_used &= ~(1ull << ARG(0)); host_unlock(); STD_RET(1, 1); }
N(TlsGetValue) { SET_ERROR(0); STD_RET(1, ARG(0) < 60 ? rd32(c->mem, c->fs + 0xe10 + 4 * ARG(0)) : 0); }
N(TlsSetValue) { if (ARG(0) < 60) wr32(c->mem, c->fs + 0xe10 + 4 * ARG(0), ARG(1)); STD_RET(2, ARG(0) < 60); }

const Native natives_threads[] = {
    E(CloseHandle), {"FindClose", n_CloseHandle}, {"FindCloseChangeNotification", n_CloseHandle}, E(DuplicateHandle), E(CreateMutexA), E(CreateEventA), E(CreateSemaphoreA), E(ReleaseMutex), E(SetEvent), E(ResetEvent),
    E(ReleaseSemaphore), E(WaitForSingleObject), E(WaitForMultipleObjects), E(WaitForMultipleObjectsEx), E(Sleep), E(SleepEx),
    E(CreateThread), E(_beginthreadex), E(ResumeThread), E(GetExitCodeThread), E(QueueUserAPC), E(GetThreadPriority), E(SetThreadPriority),
    E(SetThreadAffinityMask), E(SetThreadIdealProcessor), E(GetProcessAffinityMask), E(SetProcessAffinityMask),
    E(InitializeCriticalSection), E(InitializeCriticalSectionAndSpinCount), E(EnterCriticalSection), E(TryEnterCriticalSection),
    E(LeaveCriticalSection), E(DeleteCriticalSection), E(TlsAlloc), E(TlsFree), E(TlsGetValue), E(TlsSetValue), {0, 0}};
