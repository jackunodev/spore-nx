// The parts of MSVCR90.dll the game imports.
#include "runtime.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

#define S(n) ((char *)PTR(ARG(n)))
#define G(p) ((uint32_t)((uint8_t *)(p) - c->mem))
#define ARGD(n) rdf64(c->mem, c->esp + 4 + 4 * (n))
typedef uint16_t W;
#define WS(n) ((W *)PTR(ARG(n)))

// ---- memory
N(malloc) { CDECL_RET(gm_alloc(ARG(0))); }
N(free) { gm_free(ARG(0)); CDECL_RET(0); }
static uint32_t resize(Cpu *c, uint32_t p, uint32_t n, uint32_t align)
{
    if (p && !n) { gm_free(p); return 0; }
    uint32_t q = gm_alloc_aligned(n, align);
    if (p && q) { uint32_t o = gm_size(p); memcpy(PTR(q), PTR(p), o < n ? o : n); gm_free(p); }
    return q;
}
N(realloc) { CDECL_RET(resize(c, ARG(0), ARG(1), 16)); }
N(_aligned_malloc) { CDECL_RET(gm_alloc_aligned(ARG(0), ARG(1))); }
N(_aligned_free) { gm_free(ARG(0)); CDECL_RET(0); }
N(_aligned_realloc) { CDECL_RET(resize(c, ARG(0), ARG(1), ARG(2))); }
N(memset) { memset(S(0), ARG(1), ARG(2)); CDECL_RET(ARG(0)); }
N(memcpy) { memmove(S(0), S(1), ARG(2)); CDECL_RET(ARG(0)); }
N(memchr) { void *r = memchr(S(0), ARG(1), ARG(2)); CDECL_RET(r ? G(r) : 0); }

// ---- start and exit
N(ret0) { CDECL_RET(0); }
N(first) { CDECL_RET(ARG(0)); }
static uint32_t var_fmode, var_commode, var_errno;
N(__p__fmode) { if (!var_fmode) var_fmode = rt_static((uint32_t[]){0x4000}, 4); CDECL_RET(var_fmode); }
N(__p__commode) { if (!var_commode) var_commode = rt_static((uint32_t[]){0}, 4); CDECL_RET(var_commode); }
N(_errno) { if (!var_errno) var_errno = rt_static((uint32_t[]){0}, 4); CDECL_RET(var_errno); }
N(__getmainargs)
{
    uint32_t name = rt_static("SporeApp.exe", 13), argv = rt_static((uint32_t[]){name, 0}, 8), env = rt_static((uint32_t[]){0}, 4);
    wr32(c->mem, ARG(0), 1); wr32(c->mem, ARG(1), argv); wr32(c->mem, ARG(2), env);
    CDECL_RET(0);
}
static uint32_t initterm(Cpu *c, int stop)
{
    uint32_t n = 0, a = ARG(0), e = ARG(1), r = 0;
    for (; a < e; a += 4) {
        uint32_t f = rd32(c->mem, a);
        if (!f) continue;
        r = rt_callback(c, f, 0);
        n++;
        if (n % 1000 == 0) logf_("initialisers: %u done", n);
        if (stop && r) { logf_("initialiser %x failed: %x", f, r); return r; }
    }
    logf_("initialisers: %u run from %x", n, ARG(0));
    return 0;
}
N(_initterm) { initterm(c, 0); CDECL_RET(0); }
N(_initterm_e) { CDECL_RET(initterm(c, 1)); }
N(_exit) { logf_("game called exit(%d)", ARG(0)); host_exit(ARG(0) ? 1 : 0); }
N(abort) { logf_("STOP: abort, from %x", rd32(c->mem, c->esp)); host_exit(7); }
N(_purecall) { logf_("STOP: pure virtual call, from %x", rd32(c->mem, c->esp)); host_exit(7); }
N(_controlfp_s) { if (ARG(0)) wr32(c->mem, ARG(0), 0x9001f); CDECL_RET(0); }
N(_controlfp) { CDECL_RET(0x9001f); }
N(_ismbblead) { CDECL_RET(0); }
N(_time32) { uint32_t t = host_time_unix(); if (ARG(0)) wr32(c->mem, ARG(0), t); CDECL_RET(t); }
N(_time64) { uint64_t t = host_time_unix(); if (ARG(0)) wr64(c->mem, ARG(0), t); c->edx = t >> 32; CDECL_RET(t); }
static uint32_t rand_state = 1;
N(rand) { rand_state = rand_state * 214013 + 2531011; CDECL_RET(rand_state >> 16 & 0x7fff); }
N(getenv) { CDECL_RET(0); }

// ---- strings
N(strcmp) { CDECL_RET(strcmp(S(0), S(1))); }
N(strncmp) { CDECL_RET(strncmp(S(0), S(1), ARG(2))); }
static int icmp(const char *a, const char *b, uint32_t n)
{
    for (; n; n--, a++, b++) { int x = tolower((uint8_t)*a), y = tolower((uint8_t)*b); if (x != y || !x) return x - y; }
    return 0;
}
N(_stricmp) { CDECL_RET(icmp(S(0), S(1), 0xffffffff)); }
N(_strnicmp) { CDECL_RET(icmp(S(0), S(1), ARG(2))); }
N(strncpy) { strncpy(S(0), S(1), ARG(2)); CDECL_RET(ARG(0)); }
N(strncat) { strncat(S(0), S(1), ARG(2)); CDECL_RET(ARG(0)); }
#define PRET(e) do { char *r_ = (e); CDECL_RET(r_ ? G(r_) : 0); } while (0)
N(strchr) { PRET(strchr(S(0), ARG(1))); }
N(strrchr) { PRET(strrchr(S(0), ARG(1))); }
N(strstr) { PRET(strstr(S(0), S(1))); }
N(strpbrk) { PRET(strpbrk(S(0), S(1))); }
N(strspn) { CDECL_RET(strspn(S(0), S(1))); }
N(strcspn) { CDECL_RET(strcspn(S(0), S(1))); }
N(_strlwr) { for (char *p = S(0); *p; p++) *p = tolower((uint8_t)*p); CDECL_RET(ARG(0)); }
N(atoi) { CDECL_RET(strtol(S(0), 0, 10)); }
N(atof) { FP_RET(strtod(S(0), 0)); }
#define ENDPTR(k, e) do { if (ARG(k)) wr32(c->mem, ARG(k), G(e)); } while (0)
N(strtol) { char *e; int64_t v = strtoll(S(0), &e, ARG(2)); ENDPTR(1, e); CDECL_RET(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v); }
static uint32_t to_ulong(const char *s, char **e, int radix)      // too large: ULONG_MAX, negated after a minus sign
{
    int64_t v = strtoll(s, e, radix);
    return v > UINT32_MAX ? UINT32_MAX : v < -(int64_t)UINT32_MAX ? 1 : (uint32_t)v;
}
N(strtoul) { char *e; uint32_t v = to_ulong(S(0), &e, ARG(2)); ENDPTR(1, e); CDECL_RET(v); }
N(_strtoui64) { char *e; uint64_t v = strtoull(S(0), &e, ARG(2)); ENDPTR(1, e); c->edx = v >> 32; CDECL_RET(v); }
N(strtod) { char *e; double v = strtod(S(0), &e); ENDPTR(1, e); FP_RET(v); }
#define CTYPE(f) N(f) { CDECL_RET(ARG(0) < 256 && f(ARG(0))); }
CTYPE(isupper) CTYPE(isprint) CTYPE(isdigit) CTYPE(isspace) CTYPE(isalnum) CTYPE(isalpha) CTYPE(isxdigit)
N(tolower) { CDECL_RET(ARG(0) < 256 ? tolower(ARG(0)) : ARG(0)); }
N(toupper) { CDECL_RET(ARG(0) < 256 ? toupper(ARG(0)) : ARG(0)); }
static W wlow(W x) { return x < 128 ? tolower(x) : x; }
static int wcmp(const W *a, const W *b, uint32_t n, int fold)
{
    for (; n; n--, a++, b++) { W x = fold ? wlow(*a) : *a, y = fold ? wlow(*b) : *b; if (x != y || !x) return x - y; }
    return 0;
}
N(_wcsicmp) { CDECL_RET(wcmp(WS(0), WS(1), 0xffffffff, 1)); }
N(_wcsnicmp) { CDECL_RET(wcmp(WS(0), WS(1), ARG(2), 1)); }
N(wcsncmp) { CDECL_RET(wcmp(WS(0), WS(1), ARG(2), 0)); }
N(wcschr) { W *p = WS(0), x = ARG(1); while (*p != x && *p) p++; CDECL_RET(*p == x ? G(p) : 0); }
N(wcsrchr) { W *p = WS(0), x = ARG(1), *r = 0; do if (*p == x) r = p; while (*p++); CDECL_RET(r ? G(r) : 0); }
N(wcsncpy) { W *d = WS(0), *s = WS(1); for (uint32_t n = ARG(2); n; n--) { *d++ = *s; if (*s) s++; } CDECL_RET(ARG(0)); }
N(towupper) { CDECL_RET(ARG(0) < 128 ? toupper(ARG(0)) : ARG(0)); }
N(towlower) { CDECL_RET(wlow(ARG(0))); }

// ---- floating point to text, as this C runtime does it: 17 significant digits, then decimal rounding with halves up
// Writes the digits of |v| rounded to n significant digits (n may be 0 or negative); returns the decimal point's position.
static int fp_digits(double v, int n, char *out)
{
    char t[40];
    if (v == 0) { *out = 0; return 0; }
    snprintf(t, sizeof t, "%.16e", fabs(v));
    int dec = atoi(strchr(t, 'e') + 1) + 1;
    out[0] = t[0];
    memcpy(out + 1, t + 2, 16);
    out[17] = 0;
    if (n >= 17) return dec;
    int up = n >= 0 && out[n] >= '5', k = n;
    if (n < 0) { *out = 0; return dec; }
    while (up && k > 0) { if (out[k - 1] == '9') { k--; continue; } out[k - 1]++; up = 0; break; }
    out[up ? 0 : k] = 0;
    if (up) { strcpy(out, "1"); dec++; }
    return dec;
}
// digit i of the number, 0 beyond the ones kept
static char digit(const char *d, int i) { int n = strlen(d); return i >= 0 && i < n ? d[i] : '0'; }
static int put_fixed(double v, int prec, int point, char *o)
{
    char d[24];
    int dec = fp_digits(v, 0x7fff, d), n = 0;
    dec = fp_digits(v, dec + prec, d);
    if (dec <= 0) o[n++] = '0';
    for (int i = 0; i < dec; i++) o[n++] = digit(d, i);
    if (prec || point) o[n++] = '.';
    for (int i = 0; i < prec; i++) o[n++] = digit(d, dec + i);
    return n;
}
static int put_exp(double v, int prec, int point, char e, char *o)
{
    char d[24];
    int dec = fp_digits(v, prec + 1, d), n = 0;
    o[n++] = digit(d, 0);
    if (prec || point) o[n++] = '.';
    for (int i = 1; i <= prec; i++) o[n++] = digit(d, i);
    return n + sprintf(o + n, "%c%+04d", e, v == 0 ? 0 : dec - 1);
}
static void fp_text(char *tmp, const char *spec, double v, char t)
{
    char body[700], sign[2] = "";
    const char *f = spec + 1;
    int left = 0, zero = 0, alt = 0, width = 0, prec = 6, n;
    for (; *f && strchr("-+ #0", *f); f++) { if (*f == '-') left = 1; if (*f == '0') zero = 1; if (*f == '#') alt = 1; if (*f == '+' || (*f == ' ' && !*sign)) *sign = *f; }
    for (; isdigit((uint8_t)*f); f++) width = width * 10 + *f - '0';
    if (*f == '.') prec = atoi(f + 1);
    if (signbit(v)) *sign = '-';
    if (!isfinite(v)) n = sprintf(body, "%s", isinf(v) ? "1.#INF" : signbit(v) && isnan(v) ? "1.#IND" : "1.#QNAN");
    else if (t == 'f') n = put_fixed(v, prec, alt, body);
    else if (t == 'e' || t == 'E') n = put_exp(v, prec, alt, t, body);
    else {
        char d[24];
        if (!prec) prec = 1;
        int x = v == 0 ? 0 : fp_digits(v, prec, d) - 1;
        int is_exp = x < -4 || x >= prec;
        n = is_exp ? put_exp(v, prec - 1, alt, t == 'g' ? 'e' : 'E', body) : put_fixed(v, prec - 1 - x, alt, body);
        if (!alt) {                                 // drop trailing zeros of the fraction
            body[n] = 0;
            char *e = strpbrk(body, "eE"), *end = e ? e : body + n;
            if (memchr(body, '.', end - body)) {
                char *k = end;
                while (k[-1] == '0') k--;
                if (k[-1] == '.') k--;
                memmove(k, end, body + n - end + 1);
                n -= end - k;
            }
        }
    }
    int pad = width - n - (int)strlen(sign), k = 0;
    if (!left && !zero) while (pad-- > 0) tmp[k++] = ' ';
    if (*sign) tmp[k++] = *sign;
    if (!left && zero) while (pad-- > 0) tmp[k++] = '0';
    memcpy(tmp + k, body, n);
    k += n;
    if (left) while (pad-- > 0) tmp[k++] = ' ';
    tmp[k] = 0;
}

// ---- formatted output: MSVC format strings with arguments on the guest stack
int rt_format(Cpu *c, char *out, uint32_t size, const char *f, uint32_t ap)
{
    uint32_t n = 0;
#define PUT(ch) do { if (n < size) out[n] = (ch); n++; } while (0)
    while (*f) {
        if (*f != '%') { PUT(*f++); continue; }
        char spec[32] = "%", tmp[1100];
        int k = 1, wide = 0, big = 0, prec = -1;
        for (f++; *f && strchr("-+ #0", *f); f++) if (k < 8) spec[k++] = *f;
        for (int part = 0; part < 2; part++) {
            if (part) { if (*f != '.') break; f++; spec[k++] = '.'; prec = 0; }
            int v = 0, any = 0;
            if (*f == '*') { v = (int32_t)rd32(c->mem, ap); ap += 4; f++; any = 1; }
            else for (; isdigit((uint8_t)*f); f++) { v = v * 10 + *f - '0'; any = 1; }
            if (v > 300) v = 300;
            if (any) k += snprintf(spec + k, 8, "%d", v);
            if (part) prec = v;
        }
        for (;; f++) {
            if (*f == 'l') { wide = 1; if (f[1] == 'l') { big = 1; f++; } }
            else if (*f == 'h') wide = -1;
            else if (*f == 'w') wide = 1;
            else if (*f == 'I' && f[1] == '6' && f[2] == '4') { big = 1; f += 2; }
            else if (*f == 'I' && f[1] == '3' && f[2] == '2') f += 2;
            else if (*f != 'L') break;
        }
        char t = *f;
        if (!t) break;
        f++;
        const char *s = tmp;
        if (t == '%') strcpy(tmp, "%");
        else if (strchr("diuxXo", t)) {
            uint64_t v = big ? rd64(c->mem, ap) : rd32(c->mem, ap);
            ap += big ? 8 : 4;
            if (!big && (t == 'd' || t == 'i')) v = wide < 0 ? (int64_t)(int16_t)v : (int64_t)(int32_t)v;
            else if (!big && wide < 0) v = (uint16_t)v;
            spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = t; spec[k] = 0;
            snprintf(tmp, sizeof tmp, spec, (unsigned long long)v);
        } else if (strchr("eEfgG", t)) {
            spec[k] = 0;
            fp_text(tmp, spec, rdf64(c->mem, ap), t);
            ap += 8;
        } else if (t == 'p') { snprintf(tmp, sizeof tmp, "%08X", rd32(c->mem, ap)); ap += 4; }
        else if (t == 'c' || t == 'C') { tmp[0] = rd32(c->mem, ap); tmp[1] = 0; ap += 4; }
        else if (t == 's' || t == 'S') {
            uint32_t p = rd32(c->mem, ap);
            ap += 4;
            int width = atoi(spec + 1 + strspn(spec + 1, "-+ #0")), left = strchr(spec, '-') != 0;
            int w = t == 'S' ? wide >= 0 : wide > 0;
            uint32_t len = 0;
            if (!p) { s = "(null)"; len = 6; w = 0; }
            else if (w) while ((prec < 0 || len < (uint32_t)prec) && rd16(c->mem, p + 2 * len)) len++;
            else { s = PTR(p); while ((prec < 0 || len < (uint32_t)prec) && s[len]) len++; }
            for (int i = len; !left && i < width; i++) PUT(' ');
            for (uint32_t i = 0; i < len; i++) PUT(w ? (char)rd16(c->mem, p + 2 * i) : s[i]);
            for (int i = len; left && i < width; i++) PUT(' ');
            continue;
        } else { logf_("STOP: format %%%c not supported", t); host_exit(8); }
        while (*s) PUT(*s++);
    }
    if (n < size) out[n] = 0;
    return n;
}
N(sprintf) { CDECL_RET(rt_format(c, S(0), 0x7fffffff, S(1), c->esp + 12)); }
N(vsprintf) { CDECL_RET(rt_format(c, S(0), 0x7fffffff, S(1), ARG(2))); }
N(_snprintf) { uint32_t r = rt_format(c, S(0), ARG(1), S(2), c->esp + 16); CDECL_RET(r > ARG(1) ? -1 : r); }
N(_vsnprintf) { uint32_t r = rt_format(c, S(0), ARG(1), S(2), ARG(3)); CDECL_RET(r > ARG(1) ? -1 : r); }
N(wsprintfA) { CDECL_RET(rt_format(c, S(0), 1024, S(1), c->esp + 12)); }
N(printf) { char b[1000]; int r = rt_format(c, b, sizeof b - 1, S(0), c->esp + 8); b[sizeof b - 1] = 0; logf_("printf: %s", b); CDECL_RET(r); }

// ---- mathematics; the _CI functions take their arguments on the x87 stack
N(_CIcos) { ST(0) = cos(ST(0)); c->esp += 4; }
N(_CIsin) { ST(0) = sin(ST(0)); c->esp += 4; }
N(_CIsqrt) { ST(0) = sqrt(ST(0)); c->esp += 4; }
N(_CIasin) { ST(0) = asin(ST(0)); c->esp += 4; }
N(_CIacos) { ST(0) = acos(ST(0)); c->esp += 4; }
N(_CIlog) { ST(0) = log(ST(0)); c->esp += 4; }
N(_CIpow) { ST(1) = pow(ST(1), ST(0)); FPOP(); c->esp += 4; }
N(_CIfmod) { ST(1) = fmod(ST(1), ST(0)); FPOP(); c->esp += 4; }
N(floor) { FP_RET(floor(ARGD(0))); }
N(ceil) { FP_RET(ceil(ARGD(0))); }
N(ldexp) { FP_RET(ldexp(ARGD(0), (int32_t)ARG(2))); }
N(modf) { double i, f = modf(ARGD(0), &i); wrf64(c->mem, ARG(2), i); FP_RET(f); }
N(_isnan) { CDECL_RET(isnan(ARGD(0)) != 0); }
N(_finite) { CDECL_RET(isfinite(ARGD(0)) != 0); }


// ---- wide strings
static uint32_t wlen(const W *s) { uint32_t n = 0; while (s[n]) n++; return n; }
N(wcsstr) { W *a = WS(0), *b = WS(1); uint32_t n = wlen(b); for (;; a++) { if (!wcmp(a, b, n, 0) || !n) CDECL_RET(G(a)); if (!*a) CDECL_RET(0); } }
N(wcscspn) { W *a = WS(0), *b = WS(1); uint32_t i = 0; for (; a[i]; i++) for (W *p = b; *p; p++) if (*p == a[i]) CDECL_RET(i); CDECL_RET(i); }
N(wcsncat) { W *d = WS(0), *s = WS(1); uint32_t n = ARG(2), k = wlen(d); while (n-- && *s) d[k++] = *s++; d[k] = 0; CDECL_RET(ARG(0)); }
N(_wcslwr) { for (W *p = WS(0); *p; p++) *p = wlow(*p); CDECL_RET(ARG(0)); }
static int narrow(const W *s, char *b, int size) { int n = 0; while (s[n] && n < size - 1) { b[n] = s[n] < 128 ? s[n] : '?'; n++; } b[n] = 0; return n; }
N(wcstol) { char b[128], *e; narrow(WS(0), b, sizeof b); int64_t v = strtoll(b, &e, ARG(2)); ENDPTR(1, WS(0) + (e - b)); CDECL_RET(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v); }
N(wcstoul) { char b[128], *e; narrow(WS(0), b, sizeof b); uint32_t v = to_ulong(b, &e, ARG(2)); ENDPTR(1, WS(0) + (e - b)); CDECL_RET(v); }
N(wcstod) { char b[128], *e; narrow(WS(0), b, sizeof b); double v = strtod(b, &e); ENDPTR(1, WS(0) + (e - b)); FP_RET(v); }
N(_wtol) { char b[64]; narrow(WS(0), b, sizeof b); CDECL_RET(strtol(b, 0, 10)); }
N(iswctype)
{
    uint32_t x = ARG(0) & 0xffff, m = 0;
    if (x >= 'A' && x <= 'Z') m = 0x101; else if (x >= 'a' && x <= 'z') m = 0x102;
    else if (x >= '0' && x <= '9') m = 0x84; else if (x == ' ') m = 0x48; else if (x >= 9 && x <= 13) m = 0x28;
    else if (x < 32 || x == 127) m = 0x20; else if (x < 127) m = 0x10; else if (x >= 0xc0 && x != 0xd7 && x != 0xf7) m = 0x100;
    if (m & 3 && ((x | 32) <= 'f')) m |= 0x80;
    CDECL_RET(m & ARG(1));
}

// ---- numbers to text
static uint32_t digits(uint32_t v, uint32_t radix, int neg, char *out)
{
    char t[40];
    int n = 0, k = 0;
    do t[n++] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % radix]; while (v /= radix);
    if (neg) out[k++] = '-';
    while (n) out[k++] = t[--n];
    out[k] = 0;
    return k;
}
static void to_text(Cpu *c, int sign, int wide)
{
    char b[48];
    uint32_t v = ARG(0), r = ARG(2);
    int neg = sign && r == 10 && (int32_t)v < 0;
    uint32_t n = digits(neg ? -v : v, r, neg, b);
    for (uint32_t i = 0; i <= n; i++) if (wide) wr16(c->mem, ARG(1) + 2 * i, b[i]); else wr8(c->mem, ARG(1) + i, b[i]);
    CDECL_RET(ARG(1));
}
N(_ltoa) { to_text(c, 1, 0); }
N(_ultoa) { to_text(c, 0, 0); }
N(_ltow) { to_text(c, 1, 1); }
N(_ultow) { to_text(c, 0, 1); }
static uint32_t cvt_buffer;
static void cvt(Cpu *c, int fixed)                    // digits only; *dec is the position of the decimal point
{
    double v = ARGD(0);
    int count = ARG(2), dec = 0, n = 0;
    char t[24], out[400];
    if (count > 60) count = 60;
    if (count < 0) count = 0;
    if (!cvt_buffer) cvt_buffer = rt_static(NULL, 400);
    if (!isfinite(v)) { strcpy(out, isnan(v) ? "1#QNAN" : "1#INF"); n = strlen(out); dec = 1; }
    else {
        if (fixed && v != 0) dec = fp_digits(v, 0x7fff, t);
        int want = fixed ? dec + count : count;
        dec = fp_digits(v, want, t);
        if (fixed) want = dec + count;
        for (; n < want && n < 390; n++) out[n] = digit(t, n);
    }
    out[n] = 0;
    memcpy(PTR(cvt_buffer), out, n + 1);
    wr32(c->mem, ARG(3), dec);
    wr32(c->mem, ARG(4), signbit(v) != 0);
    CDECL_RET(cvt_buffer);
}
N(_ecvt) { cvt(c, 0); }
N(_fcvt) { cvt(c, 1); }

// ---- formatted input. Wide text is narrowed first; widths of 16-bit results follow the format letters.
static int scan(Cpu *c, const char *s, const char *f, uint32_t ap, int wide)
{
    const char *start = s;
    int done = 0;
#define NEXT_ARG() (ap += 4, rd32(c->mem, ap - 4))
    for (; *f; f++) {
        if (isspace((uint8_t)*f)) { while (isspace((uint8_t)*s)) s++; continue; }
        if (*f != '%') { if (*s != *f) return *s || done ? done : -1; s++; continue; }
        int skip = 0, width = 0, size = 4;
        f++;
        if (*f == '*') { skip = 1; f++; }
        for (; isdigit((uint8_t)*f); f++) width = width * 10 + *f - '0';
        for (;; f++) {
            if (*f == 'l') size = size == 8 ? 8 : f[1] == 'l' ? 8 : 5;      // 5: "l", a double for %lf
            else if (*f == 'h') size = 2;
            else if (*f == 'I' && f[1] == '6') { size = 8; f += 2; }
            else if (*f != 'L') break;
        }
        char t = *f;
        if (!t) break;
        if (t == '%') { if (*s != '%') return done; s++; continue; }
        if (t == 'n') { wr32(c->mem, NEXT_ARG(), s - start); continue; }
        if (t != 'c' && t != '[') while (isspace((uint8_t)*s)) s++;
        if (!*s) return done ? done : -1;
        if (strchr("diuxXo", t)) {
            char b[72], *e;
            snprintf(b, sizeof b, "%.*s", width && width < 70 ? width : 70, s);
            uint64_t v = t == 'd' || t == 'i' ? (uint64_t)strtoll(b, &e, t == 'd' ? 10 : 0) : strtoull(b, &e, t == 'u' ? 10 : t == 'o' ? 8 : 16);
            if (e == b) return done;
            s += e - b;
            if (skip) continue;
            uint32_t p = NEXT_ARG();
            if (size == 8) wr64(c->mem, p, v); else if (size == 2) wr16(c->mem, p, v); else wr32(c->mem, p, v);
        } else if (strchr("eEfgG", t)) {
            char b[128], *e;
            snprintf(b, sizeof b, "%.*s", width && width < 127 ? width : 127, s);
            double v = strtod(b, &e);
            if (e == b) return done;
            s += e - b;
            if (skip) continue;
            uint32_t p = NEXT_ARG();
            if (size == 5) wrf64(c->mem, p, v); else { float x = v; memcpy(PTR(p), &x, 4); }
        } else if (t == 's' || t == 'S' || t == 'c' || t == '[') {
            char set[256];
            int n = 0, not = 0;
            if (t == '[') {
                memset(set, 0, 256);
                f++;
                if (*f == '^') { not = 1; f++; }
                for (int first = 1; *f && (first || *f != ']'); f++, first = 0) {
                    if (f[1] == '-' && f[2] && f[2] != ']') { for (int k = (uint8_t)*f; k <= (uint8_t)f[2]; k++) set[k] = 1; f += 2; }
                    else set[(uint8_t)*f] = 1;
                }
            }
            int limit = width ? width : t == 'c' ? 1 : 0x7fffffff;
            while (n < limit && s[n] && (t == 'c' || (t == '[' ? set[(uint8_t)s[n]] != not : !isspace((uint8_t)s[n])))) n++;
            if (!n) return done;
            int w = size == 2 ? 0 : size == 5 ? 1 : t == 'S' ? !wide : wide;
            if (!skip) {
                uint32_t p = NEXT_ARG();
                for (int i = 0; i < n; i++) if (w) wr16(c->mem, p + 2 * i, (uint8_t)s[i]); else wr8(c->mem, p + i, s[i]);
                if (t != 'c') { if (w) wr16(c->mem, p + 2 * n, 0); else wr8(c->mem, p + n, 0); }
            }
            s += n;
            if (skip) continue;
        } else rt_stop(c, "scan format %%%c not supported", t);
        done++;
    }
    return done;
}
N(sscanf) { CDECL_RET(scan(c, S(0), S(1), c->esp + 12, 0)); }
N(swscanf)
{
    uint32_t n = wlen(WS(0)) + 1, m = wlen(WS(1)) + 1;
    char *a = malloc(n + m);
    narrow(WS(0), a, n);
    narrow(WS(1), a + n, m);
    int r = scan(c, a, a + n, c->esp + 12, 1);
    free(a);
    CDECL_RET(r);
}
N(wsprintfW)
{
    char f[512], b[1024];
    narrow(WS(1), f, sizeof f);
    for (char *p = f; (p = strchr(p, '%')); p++) if (p[1] == '%') p++; else if (p[strcspn(p, "sS")] && strcspn(p, "sS") < strcspn(p + 1, "%diuxXcp ") + 1) rt_stop(c, "wsprintfW with a string");
    int n = rt_format(c, b, sizeof b, f, c->esp + 12);
    for (int i = 0; i <= n; i++) wr16(c->mem, ARG(0) + 2 * i, (uint8_t)b[i]);
    CDECL_RET(n);
}

// ---- sorting: in place, as the comparison may look at addresses
static int cmp(Cpu *c, uint32_t f, uint32_t a, uint32_t b) { return (int32_t)rt_callback(c, f, 2, a, b); }
static void swap(Cpu *c, uint32_t a, uint32_t b, uint32_t n) { uint8_t *x = PTR(a), *y = PTR(b); while (n--) { uint8_t t = *x; *x++ = *y; *y++ = t; } }
static void sift(Cpu *c, uint32_t base, uint32_t i, uint32_t n, uint32_t w, uint32_t f)
{
    for (uint32_t k; (k = 2 * i + 1) < n; i = k) {
        if (k + 1 < n && cmp(c, f, base + k * w, base + (k + 1) * w) < 0) k++;
        if (cmp(c, f, base + i * w, base + k * w) >= 0) return;
        swap(c, base + i * w, base + k * w, w);
    }
}
N(qsort)
{
    uint32_t base = ARG(0), n = ARG(1), w = ARG(2), f = ARG(3);
    if (n <= 16) { for (uint32_t i = 1; i < n; i++) for (uint32_t k = i; k && cmp(c, f, base + (k - 1) * w, base + k * w) > 0; k--) swap(c, base + (k - 1) * w, base + k * w, w); }
    else {
        for (uint32_t i = n / 2; i--;) sift(c, base, i, n, w, f);
        for (uint32_t i = n - 1; i; i--) { swap(c, base, base + i * w, w); sift(c, base, 0, i, w, f); }
    }
    CDECL_RET(0);
}

N(setlocale) { static uint32_t s; if (!s) s = rt_static("C", 2); CDECL_RET(!ARG(1) || !*S(1) || !strcmp(S(1), "C") || strstr(S(1), "nglish") ? s : 0); }

// ---- errors. setjmp only saves; a longjmp would have to unwind translated frames
N(_setjmp3) { CDECL_RET(0); }
N(longjmp) { rt_stop(c, "longjmp"); }
N(_CxxThrowException)
{
    uint32_t info = ARG(1), n = info ? rd32(c->mem, rd32(c->mem, info + 12) + 4) : 0;
    rt_stop(c, "C++ exception %s", n ? (char *)PTR(rd32(c->mem, n + 4) + 8) : "(rethrown)");
}

const Native natives_crt[] = {
    E(malloc), E(free), E(realloc), E(_aligned_malloc), E(_aligned_free), E(_aligned_realloc), E(memset), E(memcpy),
    {"memmove", n_memcpy}, E(memchr), E(__p__fmode), E(__p__commode), E(_errno), E(__getmainargs), E(_initterm), E(_initterm_e), E(_exit),
    {"exit", n__exit}, E(abort), E(_purecall), {"?terminate@@YAXXZ", n_abort}, {"_amsg_exit", n__exit},
    E(_controlfp_s), E(_controlfp), {"_control87", n__controlfp}, E(_ismbblead), E(_time32), E(_time64), E(rand), E(getenv),
    {"__set_app_type", n_ret0}, {"__setusermatherr", n_ret0}, {"_configthreadlocale", n_ret0}, {"_lock", n_ret0}, {"_unlock", n_ret0},
    {"_cexit", n_ret0}, {"_crt_debugger_hook", n_ret0}, {"_setmbcp", n_ret0}, {"signal", n_ret0},
    {"_encode_pointer", n_first}, {"_decode_pointer", n_first}, {"_onexit", n_first}, {"__dllonexit", n_first},
    E(strcmp), E(strncmp), E(_stricmp), E(_strnicmp), E(strncpy), E(strncat), E(strchr), E(strrchr), E(strstr), E(strpbrk), E(strspn),
    E(strcspn), E(_strlwr), E(atoi), {"atol", n_atoi}, E(atof), E(strtol), E(strtoul), E(_strtoui64), E(strtod), E(isupper), E(isprint), E(isdigit),
    E(isspace), E(isalnum), E(isalpha), E(isxdigit), E(tolower), E(toupper), E(_wcsicmp), E(_wcsnicmp), E(wcsncmp), E(wcschr), E(wcsrchr),
    E(wcsncpy), E(towlower), E(towupper), E(sprintf), E(vsprintf), E(_snprintf), E(_vsnprintf), E(printf), E(wsprintfA),
    E(_CIcos), E(_CIsin), E(_CIsqrt), E(_CIasin), E(_CIacos), E(_CIlog), E(_CIpow), E(_CIfmod), E(floor), E(ceil), E(ldexp), E(modf),
    E(_isnan), E(_finite), 
    E(wcsstr), E(wcscspn), E(wcsncat), E(_wcslwr), E(wcstol), E(wcstoul), E(wcstod), E(_wtol), E(iswctype), E(_ltoa), E(_ultoa), E(_ltow), E(_ultow), E(_ecvt), E(_fcvt), E(sscanf), E(swscanf), E(wsprintfW), E(qsort), E(setlocale), E(_setjmp3), E(longjmp), E(_CxxThrowException), {0, 0}};
