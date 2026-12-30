// GCC's __builtin_shuffle for clang, which has none. Force-included by tools/compile.py in the PC build.
#pragma once
#include "guest.h"
static inline __attribute__((always_inline)) u4 shuffle_2(u4 a, u4 b, u4 k)
{
#define P(i) (k[i] & 4 ? b[k[i] & 3] : a[k[i] & 3])
    return (u4){P(0), P(1), P(2), P(3)};
#undef P
}
static inline __attribute__((always_inline)) u4 shuffle_1(u4 a, u4 k) { return shuffle_2(a, a, k); }
// The braces of the last argument do not protect its commas: 5 arguments mean one source, 6 mean two.
#define SHUFFLE_PICK(a, b, c, d, e, f, name, ...) name
#define __builtin_shuffle(...) SHUFFLE_PICK(__VA_ARGS__, shuffle_2, shuffle_1)(__VA_ARGS__)
