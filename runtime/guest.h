// Runtime interface for translated 32-bit x86 code.
// Guest address A lives at c->mem + A. Every translated function is void f_XXXXXXXX(Cpu *c);
// it keeps registers in locals and synchronises them with *c around calls and on return.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef __aarch64__
static inline uint64_t TIME_STAMP(void) { uint64_t t; __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t)); return t; }     // the Switch does not let programs read cntvct_el0
#else
#define TIME_STAMP() __builtin_ia32_rdtsc()
#endif

typedef uint32_t u4 __attribute__((vector_size(16)));
typedef int32_t i4 __attribute__((vector_size(16)));
typedef float f4 __attribute__((vector_size(16)));
typedef double d2 __attribute__((vector_size(16)));
typedef uint64_t q2 __attribute__((vector_size(16)));

typedef struct Cpu {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t fs;                // guest address of the thread information block
    uint32_t top, sw, cw;       // x87: stack top, condition bits, control word
    uint32_t mxcsr, trap;
    uint8_t *mem;
    double st[8];
    uint64_t mm[8];
    u4 xmm[8];
    uint32_t idflag;            // EFLAGS bit 21: programs toggle it to see whether cpuid exists
} Cpu;

void rt_call(Cpu *c, uint32_t target);                      // indirect call or jump, by guest address
void rt_trap(Cpu *c, uint32_t at, const char *why) __attribute__((noreturn));

#define ACCESS(n, T) \
    static inline T rd##n(const uint8_t *m, uint32_t a) { T v; memcpy(&v, m + a, sizeof v); return v; } \
    static inline void wr##n(uint8_t *m, uint32_t a, T v) { memcpy(m + a, &v, sizeof v); }
ACCESS(8, uint8_t) ACCESS(16, uint16_t) ACCESS(32, uint32_t) ACCESS(64, uint64_t)
ACCESS(f32, float) ACCESS(f64, double) ACCESS(128, u4)
#define PARITY(v) (!__builtin_parity((v) & 0xff))

static inline uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint64_t d2q(double f) { uint64_t u; memcpy(&u, &f, 8); return u; }
static inline double q2d(uint64_t u) { double f; memcpy(&f, &u, 8); return f; }

// ---- x87, computed in double precision
#define ST(i) c->st[(c->top + (i)) & 7]
#define FPUSH(v) do { double p_ = (v); c->top = (c->top - 1) & 7; c->st[c->top] = p_; } while (0)
#define FPOP() (c->top = (c->top + 1) & 7)
static inline void fcom(Cpu *c, double a, double b)
{
    c->sw = (c->sw & ~0x4500u) | (a > b ? 0 : a < b ? 0x100 : a == b ? 0x4000 : 0x4500);
}
static inline void fxam(Cpu *c, double v)
{
    c->sw = (c->sw & ~0x4700u) | (signbit(v) ? 0x200 : 0) | (isnan(v) ? 0x100 : isinf(v) ? 0x500 : v == 0 ? 0x4000 : 0x400);
}
static inline double fround(const Cpu *c, double v)
{
    switch ((c->cw >> 10) & 3) {
    case 0: return __builtin_rint(v);
    case 1: return __builtin_floor(v);
    case 2: return __builtin_ceil(v);
    default: return __builtin_trunc(v);
    }
}
static inline uint64_t f2i(double v, int bits)
{
    double lim = bits == 64 ? 0x1p63 : bits == 32 ? 0x1p31 : 0x1p15;
    return v >= -lim && v < lim ? (uint64_t)(int64_t)v : (uint64_t)1 << (bits - 1);
}
static inline double rdf80(const uint8_t *m, uint32_t a)
{
    uint64_t f = rd64(m, a); uint32_t se = rd16(m, a + 8), e = se & 0x7fff;
    double v = !f ? 0 : e == 0x7fff ? (f << 1 ? NAN : INFINITY) : ldexp((double)f, (int)e - 16446);
    return se & 0x8000 ? -v : v;
}
static inline void wrf80(uint8_t *m, uint32_t a, double v)
{
    uint64_t f = 0; uint32_t se = signbit(v) ? 0x8000 : 0; int e;
    if (isnan(v)) { f = 0xc000000000000000ull; se |= 0x7fff; }
    else if (isinf(v)) { f = 0x8000000000000000ull; se |= 0x7fff; }
    else if (v != 0) { f = (uint64_t)ldexp(frexp(fabs(v), &e), 64); se |= e + 16382; }
    wr64(m, a, f); wr16(m, a + 8, se);
}

// ---- string instructions (the direction flag is never set in this program)
static inline void rep_movs(uint8_t *m, uint32_t *di, uint32_t *si, uint32_t *n, uint32_t size)
{
    uint32_t len = *n * size, d = *di, s = *si;
    if (d - s >= len) memmove(m + d, m + s, len);
    else for (uint32_t i = 0; i < len; i += size) memcpy(m + d + i, m + s + i, size);
    *di += len; *si += len; *n = 0;
}

// ---- atomics
// ARM faults on unaligned atomics, x86 does not. The unaligned fallback is not atomic.
#define ATP(T, a) ((T *)(void *)(m + (a)))
static inline uint32_t at_add(uint8_t *m, uint32_t a, uint32_t v)       // returns the old value
{
    if (!(a & 3)) return __atomic_fetch_add(ATP(uint32_t, a), v, __ATOMIC_SEQ_CST);
    uint32_t o = rd32(m, a); wr32(m, a, o + v); return o;
}
static inline uint32_t at_cas(uint8_t *m, uint32_t a, uint32_t e, uint32_t v)   // returns the old value
{
    if (!(a & 3)) { __atomic_compare_exchange_n(ATP(uint32_t, a), &e, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return e; }
    uint32_t o = rd32(m, a); if (o == e) wr32(m, a, v); return o;
}
#define XCHG(n, T) static inline T at_xchg##n(uint8_t *m, uint32_t a, T v) \
{ if (!(a & (sizeof(T) - 1))) return __atomic_exchange_n(ATP(T, a), v, __ATOMIC_SEQ_CST); T o = rd##n(m, a); wr##n(m, a, v); return o; }
XCHG(8, uint8_t) XCHG(16, uint16_t) XCHG(32, uint32_t)
static inline uint32_t at_cas64(uint8_t *m, uint32_t a, uint64_t *e, uint64_t v)
{
    if (!(a & 7)) return __atomic_compare_exchange_n(ATP(uint64_t, a), e, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    uint64_t o = rd64(m, a); if (o == *e) { wr64(m, a, v); return 1; } *e = o; return 0;
}

// ---- SSE and MMX
#define F(v) ((f4)(v))
#define U(v) ((u4)(v))
#define SEL(k, a, b) (((u4)(k) & (u4)(a)) | (~(u4)(k) & (u4)(b)))
static inline u4 minps(u4 a, u4 b) { return SEL(F(a) < F(b), a, b); }
static inline u4 maxps(u4 a, u4 b) { return SEL(F(a) > F(b), a, b); }
static inline u4 mapf(u4 a, int op)
{
    f4 r;
    for (int i = 0; i < 4; i++) {
        float x = F(a)[i];
        r[i] = op == 0 ? __builtin_sqrtf(x) : op == 1 ? 1.0f / __builtin_sqrtf(x) : 1.0f / x;
    }
    return U(r);
}
static inline uint32_t cvt32(double v, int trunc) { return (uint32_t)f2i(trunc ? __builtin_trunc(v) : __builtin_rint(v), 32); }

#define SAT(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
// With NEON the plain versions are called plain_*; guest_neon.h has the real ones and runtime/test.c compares the two.
#ifdef __aarch64__
#define PLAIN(n) plain_##n
#else
#define PLAIN(n) n
#endif
// Packed integer operations for both register widths; x, y are lanes of the operands.
#define PACKED(name, T, expr) PACKED_(name, T, expr)
#define PACKED_(name, T, expr) \
    static inline uint64_t name##_64(uint64_t a, uint64_t b) { T p[8 / sizeof(T)], q[8 / sizeof(T)]; memcpy(p, &a, 8); memcpy(q, &b, 8); \
        for (unsigned i = 0; i < 8 / sizeof(T); i++) { T x = p[i], y = q[i]; p[i] = (T)(expr); } memcpy(&a, p, 8); return a; } \
    static inline u4 name##_128(u4 a, u4 b) { T p[16 / sizeof(T)], q[16 / sizeof(T)]; memcpy(p, &a, 16); memcpy(q, &b, 16); \
        for (unsigned i = 0; i < 16 / sizeof(T); i++) { T x = p[i], y = q[i]; p[i] = (T)(expr); } memcpy(&a, p, 16); return a; }
PACKED(PLAIN(paddb), uint8_t, x + y) PACKED(PLAIN(paddw), uint16_t, x + y) PACKED(PLAIN(paddd), uint32_t, x + y)
PACKED(PLAIN(psubb), uint8_t, x - y) PACKED(PLAIN(psubw), uint16_t, x - y) PACKED(PLAIN(psubd), uint32_t, x - y)
PACKED(PLAIN(paddsw), int16_t, SAT(x + y, -32768, 32767)) PACKED(PLAIN(psubsw), int16_t, SAT(x - y, -32768, 32767))
PACKED(PLAIN(paddusb), uint8_t, SAT(x + y, 0, 255)) PACKED(PLAIN(pminub), uint8_t, x < y ? x : y) PACKED(PLAIN(pmaxub), uint8_t, x > y ? x : y)
PACKED(PLAIN(pmullw), uint16_t, (uint32_t)x * y) PACKED(PLAIN(pmulhw), int16_t, (x * y) >> 16) PACKED(PLAIN(pcmpgtd), int32_t, x > y ? -1 : 0)
PACKED(PLAIN(pand), uint64_t, x & y) PACKED(PLAIN(por), uint64_t, x | y) PACKED(PLAIN(pxor), uint64_t, x ^ y)
// Shifts: the count is the low 64 bits of the second operand.
#define SHIFT(name, T, big, expr) SHIFT_(name, T, big, expr)
#define SHIFT_(name, T, big, expr) \
    static inline uint64_t name##_64(uint64_t a, uint64_t n) { T p[8 / sizeof(T)]; memcpy(p, &a, 8); const unsigned w = 8 * sizeof(T); \
        for (unsigned i = 0; i < 8 / sizeof(T); i++) { T x = p[i]; p[i] = n >= w ? (T)(big) : (T)(expr); } memcpy(&a, p, 8); return a; } \
    static inline u4 name##_128(u4 a, uint64_t n) { T p[16 / sizeof(T)]; memcpy(p, &a, 16); const unsigned w = 8 * sizeof(T); \
        for (unsigned i = 0; i < 16 / sizeof(T); i++) { T x = p[i]; p[i] = n >= w ? (T)(big) : (T)(expr); } memcpy(&a, p, 16); return a; }
SHIFT(PLAIN(psllw), uint16_t, 0, x << n) SHIFT(PLAIN(pslld), uint32_t, 0, x << n) SHIFT(PLAIN(psllq), uint64_t, 0, x << n)
SHIFT(PLAIN(psrlw), uint16_t, 0, x >> n) SHIFT(PLAIN(psrld), uint32_t, 0, x >> n) SHIFT(PLAIN(psrlq), uint64_t, 0, x >> n)
SHIFT(PLAIN(psraw), int16_t, x >> (w - 1), x >> n) SHIFT(PLAIN(psrad), int32_t, x >> (w - 1), x >> n)
// Operations that mix lanes: N is the register size in bytes.
#define MIXED(name, ...) MIXED_(name, __VA_ARGS__)
#define MIXED_(name, ...) \
    static inline uint64_t name##_64(uint64_t a, uint64_t b) { enum { N = 8 }; uint8_t A[N], B[N], R[N]; memcpy(A, &a, N); memcpy(B, &b, N); __VA_ARGS__ memcpy(&a, R, N); return a; } \
    static inline u4 name##_128(u4 a, u4 b) { enum { N = 16 }; uint8_t A[N], B[N], R[N]; memcpy(A, &a, N); memcpy(B, &b, N); __VA_ARGS__ memcpy(&a, R, N); return a; }
#define UNPACK(s, off) for (unsigned i = 0; i < N / 2; i += s) { memcpy(R + 2 * i, A + (off) + i, s); memcpy(R + 2 * i + s, B + (off) + i, s); }
MIXED(PLAIN(punpcklbw), UNPACK(1, 0)) MIXED(PLAIN(punpcklwd), UNPACK(2, 0)) MIXED(PLAIN(punpckldq), UNPACK(4, 0)) MIXED(PLAIN(punpcklqdq), UNPACK(N / 2, 0))
MIXED(PLAIN(punpckhbw), UNPACK(1, N / 2)) MIXED(PLAIN(punpckhwd), UNPACK(2, N / 2)) MIXED(PLAIN(punpckhdq), UNPACK(4, N / 2)) MIXED(PLAIN(punpckhqdq), UNPACK(N / 2, N / 2))
#define PACK(S, D, lo, hi) for (unsigned i = 0; i < N / sizeof(S); i++) { S x; D d; \
    memcpy(&x, A + i * sizeof(S), sizeof x); d = (D)SAT(x, lo, hi); memcpy(R + i * sizeof(D), &d, sizeof d); \
    memcpy(&x, B + i * sizeof(S), sizeof x); d = (D)SAT(x, lo, hi); memcpy(R + N / 2 + i * sizeof(D), &d, sizeof d); }
MIXED(PLAIN(packssdw), PACK(int32_t, int16_t, -32768, 32767)) MIXED(PLAIN(packsswb), PACK(int16_t, int8_t, -128, 127)) MIXED(PLAIN(packuswb), PACK(int16_t, uint8_t, 0, 255))
MIXED(PLAIN(pmaddwd), for (unsigned i = 0; i < N; i += 4) { int16_t x[2]; int16_t y[2]; memcpy(x, A + i, 4); memcpy(y, B + i, 4);
    uint32_t r = (uint32_t)(x[0] * y[0]) + (uint32_t)(x[1] * y[1]); memcpy(R + i, &r, 4); })
#ifdef __aarch64__
#include "guest_neon.h"
#endif
