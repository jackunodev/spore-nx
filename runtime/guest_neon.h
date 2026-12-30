// MMX and SSE2 integer operations with NEON. The same results as the plain versions in guest.h (compared by runtime/test.c).
#pragma once
#include <arm_neon.h>
#define D(t, a) vreinterpret_##t##_u64(vcreate_u64(a))
#define R64(t, v) vget_lane_u64(vreinterpret_u64_##t(v), 0)
#define Q(t, a) vreinterpretq_##t##_u32((uint32x4_t)(a))
#define vreinterpretq_u32_u32(v) (v)
#define R128(t, v) ((u4)vreinterpretq_u32_##t(v))
#define NEON2(name, t, op) \
    static inline uint64_t name##_64(uint64_t a, uint64_t b) { return R64(t, op##_##t(D(t, a), D(t, b))); } \
    static inline u4 name##_128(u4 a, u4 b) { return R128(t, op##q_##t(Q(t, a), Q(t, b))); }
NEON2(paddb, u8, vadd) NEON2(paddw, u16, vadd) NEON2(paddd, u32, vadd) NEON2(psubb, u8, vsub) NEON2(psubw, u16, vsub) NEON2(psubd, u32, vsub)
NEON2(paddsw, s16, vqadd) NEON2(psubsw, s16, vqsub) NEON2(paddusb, u8, vqadd) NEON2(pminub, u8, vmin) NEON2(pmaxub, u8, vmax) NEON2(pmullw, u16, vmul)
static inline uint64_t pand_64(uint64_t a, uint64_t b) { return a & b; }
static inline uint64_t por_64(uint64_t a, uint64_t b) { return a | b; }
static inline uint64_t pxor_64(uint64_t a, uint64_t b) { return a ^ b; }
static inline u4 pand_128(u4 a, u4 b) { return a & b; }
static inline u4 por_128(u4 a, u4 b) { return a | b; }
static inline u4 pxor_128(u4 a, u4 b) { return a ^ b; }
static inline uint64_t pcmpgtd_64(uint64_t a, uint64_t b) { return R64(u32, vcgt_s32(D(s32, a), D(s32, b))); }
static inline u4 pcmpgtd_128(u4 a, u4 b) { return (u4)vcgtq_s32(Q(s32, a), Q(s32, b)); }
static inline uint64_t pmulhw_64(uint64_t a, uint64_t b) { return R64(s16, vshrn_n_s32(vmull_s16(D(s16, a), D(s16, b)), 16)); }
static inline u4 pmulhw_128(u4 a, u4 b)
{
    int16x8_t x = Q(s16, a), y = Q(s16, b);
    return R128(s16, vuzp2q_s16(vreinterpretq_s16_s32(vmull_s16(vget_low_s16(x), vget_low_s16(y))), vreinterpretq_s16_s32(vmull_high_s16(x, y))));
}
static inline uint64_t pmaddwd_64(uint64_t a, uint64_t b) { int32x4_t p = vmull_s16(D(s16, a), D(s16, b)); return R64(s32, vpadd_s32(vget_low_s32(p), vget_high_s32(p))); }
static inline u4 pmaddwd_128(u4 a, u4 b)
{
    int16x8_t x = Q(s16, a), y = Q(s16, b);
    return R128(s32, vpaddq_s32(vmull_s16(vget_low_s16(x), vget_low_s16(y)), vmull_high_s16(x, y)));
}
// Shifts: from the lane width on, the result is 0 or all sign.
#define NEON_SHIFT(name, t, s, sign, bits, max) \
    static inline uint64_t name##_64(uint64_t a, uint64_t n) { int k = n > max ? max : (int)n; return R64(t, vshl_##t(D(t, a), vdup_n_s##bits(s k))); } \
    static inline u4 name##_128(u4 a, uint64_t n) { int k = n > max ? max : (int)n; return R128(t, vshlq_##t(Q(t, a), vdupq_n_s##bits(s k))); }
NEON_SHIFT(psllw, u16, , 0, 16, 16) NEON_SHIFT(pslld, u32, , 0, 32, 32) NEON_SHIFT(psrlw, u16, -, 0, 16, 16) NEON_SHIFT(psrld, u32, -, 0, 32, 32)
NEON_SHIFT(psraw, s16, -, 1, 16, 15) NEON_SHIFT(psrad, s32, -, 1, 32, 31)
static inline uint64_t psllq_64(uint64_t a, uint64_t n) { return n > 63 ? 0 : a << n; }
static inline uint64_t psrlq_64(uint64_t a, uint64_t n) { return n > 63 ? 0 : a >> n; }
static inline u4 psllq_128(u4 a, uint64_t n) { return (u4)vshlq_u64((uint64x2_t)a, vdupq_n_s64(n > 64 ? 64 : (int64_t)n)); }
static inline u4 psrlq_128(u4 a, uint64_t n) { return (u4)vshlq_u64((uint64x2_t)a, vdupq_n_s64(-(n > 64 ? 64 : (int64_t)n))); }
#define NEON_UNPACK(low, high, t) \
    static inline uint64_t low##_64(uint64_t a, uint64_t b) { return R64(t, vzip1_##t(D(t, a), D(t, b))); } \
    static inline uint64_t high##_64(uint64_t a, uint64_t b) { return R64(t, vzip2_##t(D(t, a), D(t, b))); } \
    static inline u4 low##_128(u4 a, u4 b) { return R128(t, vzip1q_##t(Q(t, a), Q(t, b))); } \
    static inline u4 high##_128(u4 a, u4 b) { return R128(t, vzip2q_##t(Q(t, a), Q(t, b))); }
NEON_UNPACK(punpcklbw, punpckhbw, u8) NEON_UNPACK(punpcklwd, punpckhwd, u16)
static inline uint64_t punpckldq_64(uint64_t a, uint64_t b) { return (uint32_t)a | b << 32; }
static inline uint64_t punpckhdq_64(uint64_t a, uint64_t b) { return a >> 32 | (b >> 32 << 32); }
static inline u4 punpckldq_128(u4 a, u4 b) { return (u4)vzip1q_u32((uint32x4_t)a, (uint32x4_t)b); }
static inline u4 punpckhdq_128(u4 a, u4 b) { return (u4)vzip2q_u32((uint32x4_t)a, (uint32x4_t)b); }
#define punpcklqdq_64 plain_punpcklqdq_64
#define punpckhqdq_64 plain_punpckhqdq_64
static inline u4 punpcklqdq_128(u4 a, u4 b) { return (u4)vzip1q_u64((uint64x2_t)a, (uint64x2_t)b); }
static inline u4 punpckhqdq_128(u4 a, u4 b) { return (u4)vzip2q_u64((uint64x2_t)a, (uint64x2_t)b); }
static inline uint64_t packssdw_64(uint64_t a, uint64_t b) { return R64(s16, vqmovn_s32(vcombine_s32(D(s32, a), D(s32, b)))); }
static inline uint64_t packsswb_64(uint64_t a, uint64_t b) { return R64(s8, vqmovn_s16(vcombine_s16(D(s16, a), D(s16, b)))); }
static inline uint64_t packuswb_64(uint64_t a, uint64_t b) { return R64(u8, vqmovun_s16(vcombine_s16(D(s16, a), D(s16, b)))); }
static inline u4 packssdw_128(u4 a, u4 b) { return R128(s16, vqmovn_high_s32(vqmovn_s32(Q(s32, a)), Q(s32, b))); }
static inline u4 packsswb_128(u4 a, u4 b) { return R128(s8, vqmovn_high_s16(vqmovn_s16(Q(s16, a)), Q(s16, b))); }
static inline u4 packuswb_128(u4 a, u4 b) { return R128(u8, vqmovun_high_s16(vqmovun_s16(Q(s16, a)), Q(s16, b))); }
#undef D
#undef Q
#undef R64
#undef R128
#undef vreinterpretq_u32_u32
#undef NEON2
#undef NEON_SHIFT
#undef NEON_UNPACK
