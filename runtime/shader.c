// Direct3D 9 shader bytecode (models 1.1 to 3.0) to GLSL 4.30.
#include "shader.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *p; int n, cap; } Text;
static void put(Text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(Text *t, const char *fmt, ...)
{
    va_list v;
    if (t->cap - t->n < 1024) t->p = realloc(t->p, t->cap = t->cap * 2 + 4096);
    va_start(v, fmt);
    t->n += vsnprintf(t->p + t->n, t->cap - t->n, fmt, v);
    va_end(v);
}

enum { R_TEMP, R_INPUT, R_CONST, R_ADDR, R_RASTOUT, R_ATTROUT, R_OUTPUT, R_CONSTINT, R_COLOROUT, R_DEPTHOUT, R_SAMPLER, R_CONST2, R_CONST3,
       R_CONST4, R_CONSTBOOL, R_LOOP, R_TEMP16, R_MISC, R_LABEL, R_PREDICATE };
enum { MOV = 1, ADD, SUB, MAD, MUL, RCP, RSQ, DP3, DP4, MIN, MAX, SLT, SGE, EXP, LOG, LIT, DST, LRP, FRC, M4x4, M4x3, M3x4, M3x3, M3x2, CALL, CALLNZ,
       LOOP, RET, ENDLOOP, LABEL, DCL, POW, CRS, SGN, ABS, NRM, SINCOS, REP, ENDREP, IF, IFC, ELSE, ENDIF, BREAK, BREAKC, MOVA, DEFB, DEFI,
       TEXCOORD = 64, TEXKILL, TEX, TEXBEM, TEXBEML, TEXREG2AR, TEXREG2GB, TEXM3x2PAD, TEXM3x2TEX, TEXM3x3PAD, TEXM3x3TEX, TEXM3x3SPEC = 76,
       TEXM3x3VSPEC, EXPP, LOGP, CND, DEF, TEXREG2RGB, TEXDP3TEX, TEXM3x2DEPTH, TEXDP3, TEXM3x3, TEXDEPTH, CMP, BEM, DP2ADD, DSX, DSY, TEXLDD, SETP,
       TEXLDL, BREAKP };

typedef struct {
    Shader *s;
    Text b, defs;
    const uint32_t *t, *end;
    const uint8_t *ps1_types;
    uint32_t temps, consts_defined[8], addr_used;
    uint8_t out_sem[16];            // vertex shader 3: varying slot of each output register, 0xfe position, 0xfd point size
    uint8_t in_sem[16];             // pixel shader 3: varying slot of each input register
    int depth, loops, calls, closed, rel_const, rel_in, rel_out, pos, loop_stack[32];
} Tr;

static void fail(Tr *x, const char *why, int v) { if (!x->s->error[0]) snprintf(x->s->error, sizeof x->s->error, "%s %d at token %d", why, v, (int)(x->t - x->end + x->pos)); }
static int slot_of(int usage, int index)
{
    static const uint8_t other[14] = {0xff, 9, 10, 0, 0xff, 0xff, 2, 4, 6, 7, 0xff, 0xff, 8, 11};     // by D3DDECLUSAGE
    if (usage == 5) return index & 15;
    if (usage == 10) return SEM_COLOR0 + (index & 1);
    if (usage == 11) return SEM_FOG;
    if (usage == 0) return SEM_OTHER + 12;          // a second position passed on to the pixel shader
    if (usage < 14 && other[usage] != 0xff) return SEM_OTHER + (other[usage] + index) % 12;
    return SEM_OTHER + 12;
}

static int reg_type(uint32_t t) { return (t >> 28 & 7) | (t >> 8 & 0x18); }
static int reg_num(uint32_t t) { return t & 0x7ff; }

// name of a register, without swizzle
static void reg_name(Tr *x, uint32_t t, const uint32_t *rel, char *o, int size)
{
    Shader *s = x->s;
    int type = reg_type(t), n = reg_num(t);
    char index[64] = "";
    if (rel) {
        if (s->major >= 2 && reg_type(*rel) == R_LOOP) snprintf(index, sizeof index, "aL");
        else snprintf(index, sizeof index, "a0.%c", s->major >= 2 ? "xyzw"[*rel >> 16 & 3] : 'x');
    }
    switch (type) {
    case R_TEMP: case R_TEMP16: x->temps |= 1u << (n & 31); snprintf(o, size, "r%d", n); return;
    case R_INPUT:
        if (rel) { x->rel_in = 1; snprintf(o, size, "v_[clamp(%d + %s, 0, 15)]", n, index); return; }
        if (!s->pixel) s->inputs |= 1u << n;
        else if (s->major < 3) s->inputs |= 1u << (SEM_COLOR0 + n);
        if (s->pixel && s->major < 3) snprintf(o, size, "V%d", SEM_COLOR0 + n);
        else if (s->pixel) snprintf(o, size, "%s%d", "V", x->in_sem[n]);
        else snprintf(o, size, "v%d", n);
        return;
    case R_CONST2: n += 2048; goto constant;
    case R_CONST3: n += 4096; goto constant;
    case R_CONST4: n += 6144; goto constant;
    case R_CONST:
    constant:
        if (rel) { s->consts = 256; x->rel_const = 1; snprintf(o, size, "far_(%d + %s)", n, index); return; }
        if (n < 256 && x->consts_defined[n / 32] >> n % 32 & 1) { snprintf(o, size, "C%d", n); return; }
        if (n >= s->consts) s->consts = n + 1;
        snprintf(o, size, s->pixel && s->major < 2 ? "clamp(c[%d], -1.0, 1.0)" : "c[%d]", n);
        return;
    case R_ADDR:
        if (s->pixel) {                             // t registers: varyings, and temporaries in model 1
            if (s->major < 2 && s->minor < 4) { snprintf(o, size, "t%d", n); return; }
            s->inputs |= 1u << n;
            snprintf(o, size, "V%d", n);
        } else snprintf(o, size, "a0");
        return;
    case R_RASTOUT: snprintf(o, size, n == 0 ? "oPos" : n == 1 ? "oFogV" : "oPts"); if (n == 1) s->outputs |= 1u << SEM_FOG; if (n == 2) s->writes_size = 1; return;
    case R_ATTROUT: s->outputs |= 1u << (SEM_COLOR0 + n); snprintf(o, size, "O%d", SEM_COLOR0 + n); return;
    case R_OUTPUT:
        if (s->major < 3) { s->outputs |= 1u << n; snprintf(o, size, "O%d", n); return; }
        if (rel) { x->rel_out = 1; snprintf(o, size, "o_[clamp(%d + %s, 0, 15)]", n, index); return; }
        snprintf(o, size, "o%d", n);
        return;
    case R_CONSTINT: s->uses_int = 1; snprintf(o, size, "I%d", n); return;
    case R_COLOROUT: s->outputs |= 1u << n; snprintf(o, size, "oC%d", n); return;
    case R_DEPTHOUT: s->writes_depth = 1; snprintf(o, size, "oDepth"); return;
    case R_SAMPLER: snprintf(o, size, "s%d", n); return;
    case R_CONSTBOOL: s->uses_int = 1; snprintf(o, size, "B%d", n); return;
    case R_LOOP: snprintf(o, size, "vec4(aL)"); return;
    case R_MISC: snprintf(o, size, n ? "vFace" : "vPos"); return;
    case R_PREDICATE: snprintf(o, size, "p0"); return;
    }
    fail(x, "register type", type);
    snprintf(o, size, "vec4(0)");
}

// reads one source parameter as a vec4 expression
static void src(Tr *x, char *o, int size)
{
    uint32_t t = *x->t++, rel_token = 0;
    int rel = t >> 13 & 1;
    if (rel && x->s->major >= 2) rel_token = *x->t++;
    char r[80], sw[8] = "";
    reg_name(x, t, rel ? &rel_token : NULL, r, sizeof r);
    int z = t >> 16 & 0xff, type = reg_type(t);
    if (type == R_CONSTBOOL) { snprintf(o, size, (t >> 24 & 15) == 13 ? "!%s" : "%s", r); return; }
    if (z != 0xe4) {
        sw[0] = '.';
        for (int i = 0; i < 4; i++) sw[i + 1] = "xyzw"[z >> 2 * i & 3];
    }
    char e[96];
    snprintf(e, sizeof e, "%s%s", r, sw);
    switch (t >> 24 & 15) {
    case 0: snprintf(o, size, "%s", e); break;
    case 1: snprintf(o, size, "(-%s)", e); break;
    case 2: snprintf(o, size, "(%s - 0.5)", e); break;
    case 3: snprintf(o, size, "(0.5 - %s)", e); break;
    case 4: snprintf(o, size, "(2.0 * %s - 1.0)", e); break;
    case 5: snprintf(o, size, "(1.0 - 2.0 * %s)", e); break;
    case 6: snprintf(o, size, "(1.0 - %s)", e); break;
    case 7: snprintf(o, size, "(2.0 * %s)", e); break;
    case 8: snprintf(o, size, "(-2.0 * %s)", e); break;
    case 9: snprintf(o, size, "(%s / %s.z)", e, r); break;
    case 10: snprintf(o, size, "(%s / %s.w)", e, r); break;
    case 11: snprintf(o, size, "abs(%s)", e); break;
    case 12: snprintf(o, size, "(-abs(%s))", e); break;
    case 13: snprintf(o, size, type == R_PREDICATE ? "not(%s)" : "(1.0 - %s)", e); break;
    default: fail(x, "source modifier", t >> 24 & 15);
    }
}

typedef struct { char reg[80], mask[6]; uint32_t t; } Dst;
static Dst dst(Tr *x)
{
    Dst d;
    uint32_t rel = 0;
    d.t = *x->t++;
    if (d.t >> 13 & 1 && x->s->major >= 2) rel = *x->t++;
    reg_name(x, d.t, d.t >> 13 & 1 ? &rel : NULL, d.reg, sizeof d.reg);
    int m = d.t >> 16 & 15, n = 0;
    d.mask[n++] = '.';
    for (int i = 0; i < 4; i++) if (m >> i & 1) d.mask[n++] = "xyzw"[i];
    d.mask[n] = 0;
    return d;
}
// `e` is a vec4 expression
static void store(Tr *x, const Dst *d, const char *e, const char *pred)
{
    int type = reg_type(d->t), shift = d->t >> 24 & 15, m = d->t >> 16 & 15;
    char v[1800];
    if (!m) return;
    snprintf(v, sizeof v, "%s", e);
    if (shift) { char t[1800]; snprintf(t, sizeof t, "(%s) * %s", v, shift == 1 ? "2.0" : shift == 2 ? "4.0" : shift == 3 ? "8.0" : shift == 15 ? "0.5" : shift == 14 ? "0.25" : "0.125"); strcpy(v, t); }
    if (d->t >> 20 & 1) { char t[1800]; snprintf(t, sizeof t, "clamp(%s, 0.0, 1.0)", v); strcpy(v, t); }
    put(&x->b, "%*s", 4 * (x->depth + 1), "");
    int scalar = type == R_DEPTHOUT || (type == R_RASTOUT && reg_num(d->t) > 0);
    if (scalar) put(&x->b, "%s = (%s)%c%c;\n", d->reg, v, '.', d->mask[1]);
    else if (type == R_ADDR && !x->s->pixel) put(&x->b, "%s%s = ivec4(%s)%s;\n", d->reg, d->mask, v, d->mask);
    else if (*pred) {
        char pm[8];
        snprintf(pm, sizeof pm, "%s", d->mask);
        if (strlen(d->mask) > 2) put(&x->b, "{ vec4 u_ = %s; ", v);
        if (strlen(d->mask) == 2) put(&x->b, "if (%s%s) %s%s = (%s)%s;\n", pred, pm, d->reg, d->mask, v, d->mask);
        else {
            char one[48];
            for (int i = 0; i < 4; i++) if (m >> i & 1) { snprintf(one, sizeof one, "%s.%c", pred, "xyzw"[i]); put(&x->b, "if (%s) %s.%c = u_.%c; ", one, d->reg, "xyzw"[i], "xyzw"[i]); }
            put(&x->b, "}\n");
        }
    } else put(&x->b, "%s%s = (%s)%s;\n", d->reg, d->mask, v, d->mask);
}

static int legacy_length(int op, int ps, int minor)      // parameter tokens in shader model 1
{
    switch (op) {
    case 0: case RET: case 0xfffd: return 0;
    case MOV: case RCP: case RSQ: case EXP: case LOG: case LIT: case FRC: case EXPP: case LOGP: case MOVA: case ABS: case NRM: return 2;
    case MAD: case LRP: case CND: case CMP: return 4;
    case DCL: return 2;
    case DEF: return 5;
    case TEXKILL: return 1;
    case TEX: return ps && minor == 4 ? 2 : 1;
    case TEXCOORD: return ps && minor == 4 ? 2 : 1;
    case TEXBEM: case TEXBEML: case TEXREG2AR: case TEXREG2GB: case TEXM3x2PAD: case TEXM3x2TEX: case TEXM3x3PAD: case TEXM3x3TEX: case TEXM3x3VSPEC:
    case TEXREG2RGB: case TEXDP3TEX: case TEXDP3: case TEXM3x3: case TEXM3x2DEPTH: return 2;
    case TEXDEPTH: return 1;
    default: return 3;
    }
}

static void sample(Tr *x, char *o, int size, int unit, const char *coord, int mode, const char *dx, const char *dy)
{                                                   // mode: 0 plain, 1 projected, 2 bias, 3 explicit level, 4 gradients
    Shader *s = x->s;
    if (unit > 15) { fail(x, "sampler", unit); unit = 0; }
    if (s->major < 2) s->sampler_type[unit] = x->ps1_types ? x->ps1_types[unit] : 2;
    if (!s->sampler_type[unit]) s->sampler_type[unit] = 2;
    s->samplers |= 1u << unit;
    const char *sw = s->sampler_type[unit] == 2 ? ".xy" : ".xyz";
    if (!s->pixel && mode < 3) mode = mode == 0 ? 5 : 3;
    switch (mode) {
    case 0: snprintf(o, size, "texture(s%d, (%s)%s)", unit, coord, sw); break;
    case 1: snprintf(o, size, "texture(s%d, (%s)%s / (%s).w)", unit, coord, sw, coord); break;
    case 2: snprintf(o, size, "texture(s%d, (%s)%s, (%s).w)", unit, coord, sw, coord); break;
    case 3: snprintf(o, size, "textureLod(s%d, (%s)%s, (%s).w)", unit, coord, sw, coord); break;
    case 5: snprintf(o, size, "textureLod(s%d, (%s)%s, 0.0)", unit, coord, sw); break;
    default: snprintf(o, size, "textureGrad(s%d, (%s)%s, (%s)%s, (%s)%s)", unit, coord, sw, dx, sw, dy, sw);
    }
}

static const char *const CMPOP[8] = {"", ">", "==", ">=", "<", "!=", "<=", ""}, *const CMPFN[8] = {"", "greaterThan", "equal", "greaterThanEqual", "lessThan", "notEqual", "lessThanEqual", ""};
#define E_(...) snprintf(e, sizeof e, __VA_ARGS__)
#define LINE(...) do { put(&x->b, "%*s", 4 * (x->depth + 1), ""); put(&x->b, __VA_ARGS__); } while (0)

static void instruction(Tr *x, int op, int ctl, const uint32_t *next, int predicated)
{
    Shader *s = x->s;
    char a[4][200], e[1500], pred[40] = "";
    Dst d;
    int n = 0;
    memset(a, 0, sizeof a);
    // instructions without a destination
    switch (op) {
    case 0: case 0xfffd: return;                    // nop, phase
    case CALL: x->calls = 1; LINE("l%d();\n", reg_num(*x->t++)); return;
    case CALLNZ: { int l = reg_num(*x->t++), p = reg_type(*x->t) == R_PREDICATE; src(x, a[0], 200); x->calls = 1; LINE("if ((%s)%s) l%d();\n", a[0], p ? ".x" : "", l); return; }
    case RET: if (x->depth) LINE("return;\n"); else if (!x->closed) { put(&x->b, "}\n"); x->closed = 1; } return;
    case LABEL: x->calls = 1; x->closed = 0; put(&x->b, "void l%d()\n{\n", reg_num(*x->t++)); return;
    case LOOP: {
        x->t++;
        src(x, a[0], 200);
        int k = x->loops++;
        LINE("{ int aL_%d = aL; aL = %s.y;\n", k, a[0]);
        LINE("for (int i%d = 0; i%d < %s.x; i%d++, aL += %s.z) {\n", k, k, a[0], k, a[0]);
        x->loop_stack[x->depth++ & 31] = k;
        return;
    }
    case ENDLOOP: x->depth--; LINE("} aL = aL_%d; }\n", x->loop_stack[x->depth & 31]); return;     // back to the counter of the loop outside
    case REP: { src(x, a[0], 200); int k = x->loops++; LINE("for (int i%d = 0; i%d < %s.x; i%d++) {\n", k, k, a[0], k); x->depth++; return; }
    case ENDREP: x->depth--; LINE("}\n"); return;
    case IF: { int p = reg_type(*x->t) == R_PREDICATE, c = "xyzw"[*x->t >> 16 & 3]; src(x, a[0], 200); if (p) LINE("if ((%s).%c) {\n", a[0], 'x'); else LINE("if (%s) {\n", a[0]); (void)c; x->depth++; return; }
    case IFC: src(x, a[0], 200); src(x, a[1], 200); LINE("if ((%s).x %s (%s).x) {\n", a[0], CMPOP[ctl & 7], a[1]); x->depth++; return;
    case ELSE: x->depth--; LINE("} else {\n"); x->depth++; return;
    case ENDIF: x->depth--; LINE("}\n"); return;
    case BREAK: LINE("break;\n"); return;
    case BREAKC: src(x, a[0], 200); src(x, a[1], 200); LINE("if ((%s).x %s (%s).x) break;\n", a[0], CMPOP[ctl & 7], a[1]); return;
    case BREAKP: src(x, a[0], 200); LINE("if ((%s).x) break;\n", a[0]); return;
    }
    d = dst(x);
    if (op == TEXKILL) {
        if (s->major < 2 && s->minor < 4) { s->inputs |= 1u << reg_num(d.t); snprintf(d.reg, sizeof d.reg, "V%d", reg_num(d.t)); }
        // tests every component written, w included; model 1 only knows three
        char sw[5] = "xyzz";
        if (s->major > 1) for (int i = 0, last = 0; i < 4; i++) { if (d.t >> (16 + i) & 1) last = i; else if (!i) last = __builtin_ctz(d.t >> 16 | 8); sw[i] = "xyzw"[last]; }
        LINE("if (any(lessThan(%s.%s, vec4(0.0)))) discard;\n", d.reg, sw);
        return;
    }
    if (predicated) {
        uint32_t t = *x->t++;
        char sw[6] = ".";
        for (int i = 0; i < 4; i++) sw[i + 1] = "xyzw"[t >> 16 >> 2 * i & 3];
        sw[5] = 0;
        snprintf(pred, sizeof pred, (t >> 24 & 15) == 13 ? "not(p0%s)" : "p0%s", sw);
    }
    int unit = -1;
    while (x->t < next && n < 4) {
        if (reg_type(*x->t) == R_SAMPLER) unit = reg_num(*x->t);
        src(x, a[n++], 200);
    }
#define A a[0]
#define B a[1]
#define C a[2]
    switch (op) {
    case MOV: E_("%s", A); if (reg_type(d.t) == R_ADDR && !s->pixel) E_("floor(%s)", A); break;
    case MOVA: E_("roundEven(%s)", A); break;
    case ADD: E_("%s + %s", A, B); break;
    case SUB: E_("%s - %s", A, B); break;
    case MAD: E_("%s * %s + %s", A, B, C); break;
    case MUL: E_("%s * %s", A, B); break;
    case RCP: E_("vec4(rcp_((%s).w))", A); break;
    case RSQ: E_("vec4(rsq_((%s).w))", A); break;
    case DP3: E_("vec4(dot((%s).xyz, (%s).xyz))", A, B); break;
    case DP4: E_("vec4(dot(%s, %s))", A, B); break;
    case MIN: E_("min(%s, %s)", A, B); break;
    case MAX: E_("max(%s, %s)", A, B); break;
    case SLT: E_("vec4(lessThan(%s, %s))", A, B); break;
    case SGE: E_("vec4(greaterThanEqual(%s, %s))", A, B); break;
    case EXP: E_("vec4(exp_((%s).w))", A); break;
    case EXPP: if (s->major < 2) E_("vec4(exp2(floor((%s).w)), fract((%s).w), exp2((%s).w), 1.0)", A, A, A); else E_("vec4(exp_((%s).w))", A); break;
    case LOGP: if (s->major < 2) { E_("logp_((%s).w)", A); break; } // fall through
    case LOG: E_("vec4(log_((%s).w))", A); break;
    case LIT: E_("lit_(%s)", A); break;
    case DST: E_("vec4(1.0, (%s).y * (%s).y, (%s).z, (%s).w)", A, B, A, B); break;
    case LRP: E_("mix(%s, %s, %s)", C, B, A); break;
    case FRC: E_("fract(%s)", A); break;
    case POW: E_("vec4(pow_((%s).w, (%s).w))", A, B); break;
    case CRS: E_("vec4(cross((%s).xyz, (%s).xyz), 0.0)", A, B); break;
    case SGN: E_("sign(%s)", A); break;
    case ABS: E_("abs(%s)", A); break;
    case NRM: E_("%s * rsq_(dot((%s).xyz, (%s).xyz))", A, A, A); break;
    case SINCOS: E_("vec4(cos((%s).w), sin((%s).w), 0.0, 0.0)", A, A); break;
    case CMP: E_("pick_(greaterThanEqual(%s, vec4(0.0)), %s, %s)", A, B, C); break;
    case CND: E_("pick_(greaterThan(%s, vec4(0.5)), %s, %s)", A, B, C); break;
    case DP2ADD: E_("vec4(dot((%s).xy, (%s).xy) + (%s).x)", A, B, C); break;
    case DSX: E_("DDX(%s)", A); break;
    case DSY: E_("DDY(%s)", A); break;
    case SETP: LINE("p0%s = %s(%s, %s)%s;\n", d.mask, CMPFN[ctl & 7], A, B, d.mask); return;
    case M4x4: case M4x3: case M3x4: case M3x3: case M3x2: {
        // the matrix is in consecutive registers: read the later rows by stepping the register number
        int rows = op == M4x4 || op == M3x4 ? 4 : op == M3x2 ? 2 : 3, wide = op == M4x4 || op == M4x3;
        uint32_t t = next[-1], rel = 0;
        const uint32_t *save = x->t;
        if (t >> 31 && next - x->t > 0) (void)save;
        uint32_t param = t;
        if (next[-2] >> 13 & 1 && s->major >= 2) { param = next[-2]; rel = next[-1]; }
        char row[4][80] = {"vec4(0)", "vec4(0)", "vec4(0)", "vec4(0)"};
        for (int i = 0; i < rows; i++) reg_name(x, param + i, param >> 13 & 1 ? &rel : NULL, row[i], 80);
        if (wide) E_("vec4(dot(%s, %s), dot(%s, %s), dot(%s, %s), dot(%s, %s))", A, row[0], A, row[1], A, row[2], A, row[3]);
        else E_("vec4(dot((%s).xyz, %s.xyz), dot((%s).xyz, %s.xyz), dot((%s).xyz, %s.xyz), dot((%s).xyz, %s.xyz))", A, row[0], A, row[1], A, row[2], A, row[3]);
        break;
    }
    case TEXCOORD:
        if (s->minor == 4) E_("%s", A);
        else { s->inputs |= 1u << reg_num(d.t); E_("vec4(clamp(V%d.xyz, 0.0, 1.0), 1.0)", reg_num(d.t)); }
        break;
    case TEX:
        if (s->major < 2 && s->minor < 4) { int u = reg_num(d.t); char co[16]; s->inputs |= 1u << u; snprintf(co, sizeof co, "V%d", u); sample(x, e, sizeof e, u, co, 0, 0, 0); }
        else if (s->major < 2) sample(x, e, sizeof e, reg_num(d.t), A, 0, 0, 0);
        else {
            sample(x, e, sizeof e, unit, A, ctl & 3, 0, 0);
            uint32_t z = next[-1] >> 16 & 0xff;     // swizzle on the sampler reorders the result
            if (z != 0xe4) { char sw[6] = {'.', "xyzw"[z & 3], "xyzw"[z >> 2 & 3], "xyzw"[z >> 4 & 3], "xyzw"[z >> 6 & 3], 0}; strcat(e, sw); }
        }
        break;
    // Shader model 1: the coordinate set and the sampler have the number of the destination.
#define U reg_num(d.t)
#define COORD(k) (s->inputs |= 1u << (k), k)
#define SAMPLE(co) do { char co_[200]; snprintf(co_, sizeof co_, "%s", co); sample(x, e, sizeof e, U, co_, 0, 0, 0); } while (0)
    case TEXBEM: case TEXBEML: {
        int k = COORD(U);
        char co[300];
        snprintf(co, sizeof co, "vec4(V%d.xy + (%s).x * bump[%d].xy + (%s).y * bump[%d].zw, 0.0, 1.0)", k, A, k & 7, A, k & 7);
        sample(x, e, sizeof e, k, co, 0, 0, 0);
        if (op == TEXBEML) { char t[1500]; snprintf(t, sizeof t, "%s * ((%s).z * bump_l[%d].x + bump_l[%d].y)", e, A, k & 7, k & 7); strcpy(e, t); }
        break;
    }
    case BEM: E_("%s + vec4((%s).x * bump[%d].xy + (%s).y * bump[%d].zw, 0.0, 0.0)", A, B, U & 7, B, U & 7); break;
    case TEXREG2AR: { char co[250]; snprintf(co, sizeof co, "(%s).wxxx", A); sample(x, e, sizeof e, U, co, 0, 0, 0); break; }
    case TEXREG2GB: { char co[250]; snprintf(co, sizeof co, "(%s).yzzz", A); sample(x, e, sizeof e, U, co, 0, 0, 0); break; }
    case TEXREG2RGB: { char co[250]; snprintf(co, sizeof co, "(%s)", A); sample(x, e, sizeof e, U, co, 0, 0, 0); break; }
    case TEXDP3: E_("vec4(dot(V%d.xyz, (%s).xyz))", COORD(U), A); break;
    case TEXDP3TEX: { char co[300]; snprintf(co, sizeof co, "vec4(dot(V%d.xyz, (%s).xyz), 0.0, 0.0, 0.0)", COORD(U), A); sample(x, e, sizeof e, U, co, 0, 0, 0); break; }
    case TEXM3x2PAD: case TEXM3x3PAD: LINE("row_[%d] = dot(V%d.xyz, (%s).xyz);\n", U, COORD(U), A); return;
    case TEXM3x2TEX: LINE("row_[%d] = dot(V%d.xyz, (%s).xyz);\n", U, COORD(U), A); { char co[80]; snprintf(co, sizeof co, "vec4(row_[%d], row_[%d], 0.0, 0.0)", U - 1, U); sample(x, e, sizeof e, U, co, 0, 0, 0); } break;
    case TEXM3x2DEPTH: LINE("row_[%d] = dot(V%d.xyz, (%s).xyz);\n", U, COORD(U), A); LINE("oDepth = row_[%d] == 0.0 ? 1.0 : row_[%d] / row_[%d];\n", U, U - 1, U); s->writes_depth = 1; return;
    case TEXDEPTH: LINE("oDepth = %s.y == 0.0 ? 1.0 : %s.x / min(%s.y, 1.0);\n", d.reg, d.reg, d.reg); s->writes_depth = 1; return;
    case TEXM3x3: case TEXM3x3TEX: case TEXM3x3SPEC: case TEXM3x3VSPEC: {
        LINE("row_[%d] = dot(V%d.xyz, (%s).xyz);\n", U, COORD(U), A);
        char co[300];
        snprintf(co, sizeof co, "vec4(row_[%d], row_[%d], row_[%d], 1.0)", U - 2, U - 1, U);
        if (op == TEXM3x3) { E_("%s", co); break; }
        if (op == TEXM3x3SPEC) snprintf(e, sizeof e, "vec4(reflect_(%s.xyz, (%s).xyz), 1.0)", co, B);
        else if (op == TEXM3x3VSPEC) snprintf(e, sizeof e, "vec4(reflect_(%s.xyz, vec3(V%d.w, V%d.w, V%d.w)), 1.0)", co, U - 2, U - 1, U);
        if (op != TEXM3x3TEX) snprintf(co, sizeof co, "%.290s", e);
        sample(x, e, sizeof e, U, co, 0, 0, 0);
        break;
    }
    case TEXLDL: sample(x, e, sizeof e, unit, A, 3, 0, 0); break;
    case TEXLDD: sample(x, e, sizeof e, unit, A, 4, a[2], a[3]); break;
    default: fail(x, "instruction", op); return;
    }
    store(x, &d, e, pred);
}

void sh_translate(const uint32_t *code, uint32_t max, const uint8_t *types, Shader *s)
{
    Tr t = {.s = s, .t = code + 1, .end = code + max, .ps1_types = types}, *x = &t;
    x->pos = max;
    memset(s, 0, sizeof *s);
    s->pixel = code[0] >> 16 == 0xffff;
    s->major = code[0] >> 8 & 255;
    s->minor = code[0] & 255;
    memset(x->out_sem, 0xff, 16);
    memset(x->in_sem, 0xff, 16);
    if (code[0] >> 17 != 0x7fff || s->major < 1 || s->major > 3) { fail(x, "not a shader: version", code[0]); return; }
    // constants defined inside the shader apply everywhere, so collect them first
    for (int pass = 0; pass < 2; pass++) {
        x->t = code + 1;
        if (pass) x->b.n = 0;
        while (x->t < x->end && !s->error[0]) {
            uint32_t w = *x->t;
            int op = w & 0xffff;
            if (op == 0xffff) { x->t++; break; }
            if (op == 0xfffe) { x->t += 1 + (w >> 16 & 0x7fff); continue; }
            int len = s->major >= 2 ? w >> 24 & 15 : legacy_length(op, s->pixel, s->minor);
            const uint32_t *p = ++x->t, *next = p + len;
            if (next > x->end) { fail(x, "truncated", op); break; }
            if (op == DEF || op == DEFI || op == DEFB) {
                if (!pass) {
                    int n = reg_num(p[0]);
                    float f[4];
                    if (op == DEF) {
                        memcpy(f, p + 1, 16);
                        if (n < 256) x->consts_defined[n / 32] |= 1u << n % 32;
                        put(&x->defs, "const vec4 C%d = vec4(", n);
                        for (int i = 0; i < 4; i++) {
                            if (f[i] != f[i] || f[i] - f[i] != 0) put(&x->defs, "uintBitsToFloat(0x%xu)", p[1 + i]);
                            else put(&x->defs, "%.9e", f[i]);
                            put(&x->defs, i < 3 ? ", " : ");\n");
                        }
                    } else if (op == DEFI) put(&x->defs, "#define I%d ivec4(%d, %d, %d, %d)\n", n, (int)p[1], (int)p[2], (int)p[3], (int)p[4]);
                    else put(&x->defs, "#define B%d %s\n", n, p[1] ? "true" : "false");
                }
            } else if (op == DCL) {
                int usage = p[0] & 31, index = p[0] >> 16 & 15, type = reg_type(p[1]), n = reg_num(p[1]);
                if (type == R_SAMPLER) { if (n < 16) s->sampler_type[n] = p[0] >> 27 & 15; }
                else if (type == R_INPUT && !s->pixel) { if (n < 16) { s->in_usage[n] = usage; s->in_index[n] = index; } }
                else if (type == R_INPUT && s->major == 3 && n < 16) { x->in_sem[n] = slot_of(usage, index); if (pass) s->inputs |= 1u << x->in_sem[n]; }
                else if (type == R_OUTPUT && s->major == 3 && n < 16 && pass) {
                    // one register can carry several semantics in different components
                    int slot = usage == 0 && index == 0 ? 0xfe : usage == 4 ? 0xfd : slot_of(usage, index), m = p[1] >> 16 & 15;
                    char c[6] = ".";
                    int k = 1;
                    for (int i = 0; i < 4; i++) if (m >> i & 1) c[k++] = "xyzw"[i];
                    c[k] = 0;
                    if (slot == 0xfe) put(&x->defs, "#define END_POS oPos%s = o%d%s;\n", c, n, c);
                    else if (slot == 0xfd) s->writes_size = 1, put(&x->defs, "#define END_PTS oPts = o%d%.2s;\n", n, c);
                    else { s->outputs |= 1u << slot; put(&x->defs, "#define END_%d O%d%s = o%d%s;\n", slot, slot, c, n, c); }
                    x->out_sem[n] = 1;
                }
            } else if (pass) instruction(x, op, w >> 16 & 0xff, next, s->major >= 2 && w >> 28 & 1);
            x->t = next;
        }
    }
    s->tokens = x->t - code;
    Text o = {0};
    put(&o, "%s", "");
    for (int i = 0; i < 32; i++) if (x->temps >> i & 1) put(&o, "vec4 r%d = vec4(0.0);\n", i);
    if (x->rel_out) put(&o, "vec4 o_[16];\n");
    for (int i = 0; i < 16; i++) if (x->out_sem[i] == 1) put(&o, x->rel_out ? "#define o%d o_[%d]\n" : "vec4 o%d = vec4(0.0);\n", i, i);
    if (x->calls) for (int i = 0; i < 16; i++) { char f[12]; snprintf(f, sizeof f, "void l%d()", i); if (x->b.p && strstr(x->b.p, f)) put(&o, "%s;\n", f); }
    if (x->rel_in && s->pixel) { s->relative_in = 1; for (int i = 0; i < 16; i++) if (x->in_sem[i] != 0xff) s->inputs |= 1u << x->in_sem[i]; }
    memcpy(s->input_slot, x->in_sem, 16);
    if (x->rel_in && !s->pixel) fail(x, "relative input", 0);
    if (x->rel_const) {                             // indexed constants: outside there are zeros, and those the shader defines count too
        put(&x->defs, "vec4 far_(int i)\n{\n");
        for (int i = 0; i < 256; i++) if (x->consts_defined[i / 32] >> i % 32 & 1) put(&x->defs, "    if (i == %d) return C%d;\n", i, i);
        put(&x->defs, "    return uint(i) < 256u ? c[i] : vec4(0.0);\n}\n");
    }
    int need = o.n + x->defs.n + x->b.n + 200;
    o.p = realloc(o.p, need);
    o.cap = need;
    if (x->defs.n) { memcpy(o.p + o.n, x->defs.p, x->defs.n); o.n += x->defs.n; }
    o.n += sprintf(o.p + o.n, "void main_()\n{\n");
    if (x->b.n) { memcpy(o.p + o.n, x->b.p, x->b.n); o.n += x->b.n; }
    // a shader with subroutines closes main_ with its own ret
    o.n += sprintf(o.p + o.n, x->closed ? "" : "}\n");
    o.p[o.n] = 0;
    s->body = o.p;
    s->ok = !s->error[0];
    free(x->b.p);
    free(x->defs.p);
}

// ---------------------------------------------------------------- fixed-function processing as shaders
static void add_input(Shader *s, int r, int usage, int index) { s->inputs |= 1u << r; s->in_usage[r] = usage; s->in_index[r] = index; }
static void finish(Shader *s, Text *t, int pixel)
{
    s->body = t->p; s->pixel = pixel; s->major = 2; s->ok = 1;
}
void sh_fixed_vertex(const FixedVertex *k, Shader *s)
{
    static const char *const fill[5] = {"vec4(0.0, 0.0, 0.0, 1.0)", "vec4(v%d.x, 1.0, 0.0, 0.0)", "vec4(v%d.xy, 1.0, 0.0)", "vec4(v%d.xyz, 1.0)", "v%d"};
    Text b = {0}, *t = &b;
    memset(s, 0, sizeof *s);
    memset(s->input_slot, 0xff, 16);
    s->consts = FV_COUNT;
    add_input(s, 0, k->transformed ? 9 : 0, 0);
    if (k->normal) add_input(s, 1, 3, 0);
    if (k->size) add_input(s, 2, 4, 0);
    for (int i = 0; i < 2; i++) if (k->color[i]) add_input(s, 3 + i, 10, i);
    for (int i = 0; i < 8; i++) if (k->tex_size[i]) add_input(s, 5 + i, 5, i);
    s->outputs = 0xffu | 3u << SEM_COLOR0;
    put(t, "void main_()\n{\n");
    if (k->transformed) put(t, "    float w = v0.w == 0.0 ? 1.0 : 1.0 / v0.w;\n    oPos = vec4((v0.xy * c[%d].xy + c[%d].zw) * w, v0.z * w, w);\n    vec3 e = vec3(0.0, 0.0, v0.z);\n", FV_SCREEN, FV_SCREEN);
    else put(t, "    vec4 p = vec4(v0.xyz, 1.0);\n    oPos = vec4(dot(p, c[0]), dot(p, c[1]), dot(p, c[2]), dot(p, c[3]));\n    vec3 e = vec3(dot(p, c[4]), dot(p, c[5]), dot(p, c[6]));\n");
    int need_normal = k->lighting;
    for (int i = 0; i < 8; i++) if (k->gen[i] && k->gen[i] != 2) need_normal = 1;
    if (need_normal) {
        if (k->normal) put(t, "    vec3 n = vec3(dot(v1.xyz, c[%d].xyz), dot(v1.xyz, c[%d].xyz), dot(v1.xyz, c[%d].xyz));\n", FV_NORMAL, FV_NORMAL + 1, FV_NORMAL + 2);
        else put(t, "    vec3 n = vec3(0.0);\n");
        if (k->normalize) put(t, "    n *= rsq_(dot(n, n));\n");
    }
    put(t, "    vec4 a = %s, b = %s;\n", k->color[0] ? "v3" : "vec4(1.0)", k->color[1] ? "v4" : "vec4(0.0)");
    if (k->lighting) {
        static const char *const from[3] = {"c[%d]", "v3", "v4"};
        put(t, "    vec4 m[4];\n");
        for (int i = 0; i < 4; i++) { int f = k->source[i]; if (f && !k->color[f - 1]) f = 0; put(t, "    m[%d] = ", i); put(t, from[f], FV_MATERIAL + i); put(t, ";\n"); }
        put(t, "    vec3 amb = c[%d].rgb, dif = vec3(0.0), spe = vec3(0.0);\n", FV_AMBIENT);
        for (int i = 0; i < 8; i++) {
            int l = FV_LIGHT + 7 * i;
            if (!k->light[i]) continue;
            put(t, "    {\n");
            if (k->light[i] == 3) put(t, "        vec3 l = -c[%d].xyz;\n        float f = 1.0;\n", l + 4);
            else {
                put(t, "        vec3 l = c[%d].xyz - e;\n        float d = length(l), f = d > c[%d].x ? 0.0 : rcp_(c[%d].z + d * (c[%d].w + d * c[%d].x));\n        l *= rcp_(d);\n", l + 3, l + 5, l + 5, l + 5, l + 6);
                if (k->light[i] == 2) put(t, "        float r = dot(-c[%d].xyz, l);\n        f *= r > c[%d].y ? 1.0 : r <= c[%d].z ? 0.0 : pow_((r - c[%d].z) * rcp_(c[%d].y - c[%d].z), c[%d].y);\n", l + 4, l + 6, l + 6, l + 6, l + 6, l + 6, l + 5);
            }
            put(t, "        float q = dot(n, l);\n        amb += f * c[%d].rgb;\n        dif += f * max(q, 0.0) * c[%d].rgb;\n", l + 2, l);
            if (k->specular) {
                put(t, "        vec3 h = l + %s;\n        h *= rsq_(dot(h, h));\n        q = q > 0.0 ? max(dot(n, h), 0.0) : 0.0;\n", k->local_viewer ? "(-e * rsq_(dot(e, e)))" : "vec3(0.0, 0.0, -1.0)");
                put(t, "        if (q > 0.0) spe += f * pow_(q, c[%d].x) * c[%d].rgb;\n", FV_MATERIAL + 4, l + 1);
            }
            put(t, "    }\n");
        }
        put(t, "    a = vec4(m[3].rgb + m[1].rgb * amb + m[0].rgb * dif, m[0].a);\n    b = vec4(m[2].rgb * spe, %s);\n", k->color[1] ? "v4.a" : "0.0");
    }
    put(t, "    O%d = a;\n    O%d = b;\n", SEM_COLOR0, SEM_COLOR0 + 1);
    for (int i = 0; i < 8; i++) {
        int set = k->coord[i] & 7, n = k->tex_size[set];
        put(t, "    {\n        vec4 x = ");
        if (k->transformed) put(t, n ? (n == 4 ? "v%d" : n == 3 ? "vec4(v%d.xyz, 1.0)" : n == 2 ? "vec4(v%d.xy, 0.0, 1.0)" : "vec4(v%d.x, 0.0, 0.0, 1.0)") : "vec4(0.0)", 5 + set);
        else if (k->gen[i] == 1) put(t, "vec4(n, 1.0)");
        else if (k->gen[i] == 2) put(t, "vec4(e, 1.0)");
        else if (k->gen[i] == 3) put(t, "vec4(reflect(e * rsq_(dot(e, e)), n), 1.0)");
        else if (k->gen[i] == 4) put(t, "vec4(0.0);\n        vec3 r = reflect(e * rsq_(dot(e, e)), n);\n        x = vec4(r.xy * 0.5 * rsq_(r.x * r.x + r.y * r.y + (r.z - 1.0) * (r.z - 1.0)) + 0.5, 0.0, 1.0)");
        else if (k->matrix[i] || !n) put(t, fill[n], 5 + set);
        else put(t, n == 4 ? "v%d" : n == 3 ? "vec4(v%d.xyz, 0.0)" : n == 2 ? "vec4(v%d.xy, 0.0, 0.0)" : "vec4(v%d.x, 0.0, 0.0, 0.0)", 5 + set);
        put(t, ";\n");
        int m = FV_TEX + 4 * i;
        if (k->matrix[i] && !k->transformed) put(t, "        x = vec4(dot(x, c[%d]), dot(x, c[%d]), dot(x, c[%d]), dot(x, c[%d]));\n", m, m + 1, m + 2, m + 3);
        static const char *const kept[5] = {"x", "vec4(x.x, 0.0, 0.0, 0.0)", "vec4(x.xy, 0.0, 0.0)", "vec4(x.xyz, 0.0)", "x"};
        put(t, "        O%d = %s;\n    }\n", i, kept[k->transformed || k->matrix[i] > 4 ? 0 : k->matrix[i]]);
    }
    if (k->fog) {
        s->outputs |= 1u << SEM_FOG;
        if (k->fog == 1) put(t, "    oFogV = b.a;\n");
        else {
            put(t, "    float d = %s;\n", k->range_fog ? "length(e)" : "abs(e.z)");
            put(t, k->fog == 4 ? "    oFogV = (c[%d].y - d) * rcp_(c[%d].y - c[%d].x);\n" : k->fog == 2 ? "    oFogV = exp(-d * c[%d].z);\n" : "    oFogV = exp(-d * d * c[%d].z * c[%d].z);\n", FV_FOG, FV_FOG, FV_FOG);
        }
    }
    if (k->size || k->scale_points) {
        s->writes_size = 1;
        put(t, "    oPts = %s;\n", k->size ? "v2.x" : "alpha_ref.y");
        if (k->scale_points && !k->transformed) put(t, "    { float d = length(e); oPts *= c[%d].w * rsq_(c[%d].x + d * (c[%d].y + d * c[%d].z)); }\n", FV_POINT, FV_POINT, FV_POINT, FV_POINT);
    }
    put(t, "}\n");
    finish(s, t, 0);
}

void sh_fixed_pixel(const FixedPixel *k, Shader *s)
{
    Text b = {0}, *t = &b;
    memset(s, 0, sizeof *s);
    memset(s->input_slot, 0xff, 16);
    s->inputs = 3u << SEM_COLOR0;
    s->outputs = 1;
    s->consts = FP_COUNT;
    put(t, "void main_()\n{\n    vec4 cur = V%d, tmp = vec4(0.0), a, b, d, x, r;\n    vec2 shift = vec2(0.0);\n    float lum = 1.0;\n", SEM_COLOR0);
    for (int i = 0; i < 8 && k->stage[i].op[0] > 1; i++) {
        int kind = k->stage[i].tex;
        if (kind) {
            const char *sw = kind == 2 ? ".xy" : ".xyz";
            s->inputs |= 1u << i;
            s->samplers |= 1u << i;
            s->sampler_type[i] = kind;
            put(t, "    x = V%d;\n", i);
            if (k->stage[i].project) put(t, "    x /= x.%c;\n", "?xyzw"[k->stage[i].project]);
            put(t, "    x.xy += shift;\n    x = texture(s%d, x%s);\n    x.rgb *= lum;\n", i, sw);
        } else put(t, "    x = vec4(0.0, 0.0, 0.0, 1.0);\n");
        put(t, "    shift = vec2(0.0); lum = 1.0;\n");
        for (int part = 0; part < 2; part++) {
            int op = k->stage[i].op[part];
            if (part && op == 1) { put(t, "    r.a = cur.a;\n"); continue; }
            for (int n = 0; n < 3; n++) {
                static const char *const from[8] = {"V16", "cur", "x", "c[0]", "V17", "tmp", "c[%d]", "cur"};
                int arg = k->stage[i].arg[part][n];
                char e[40];
                snprintf(e, sizeof e, from[arg & 7], FP_CONSTANT + i);
                put(t, "    %c = %s%s%s;\n", "abd"[n], arg & 0x10 ? "1.0 - " : "", e, arg & 0x20 ? ".aaaa" : "");
            }
            put(t, "    r%s = (", part ? ".a" : "");
            switch (op) {
            case 3: put(t, "b"); break;
            case 4: put(t, "a * b"); break;
            case 5: put(t, "a * b * 2.0"); break;
            case 6: put(t, "a * b * 4.0"); break;
            case 7: put(t, "a + b"); break;
            case 8: put(t, "a + b - 0.5"); break;
            case 9: put(t, "(a + b - 0.5) * 2.0"); break;
            case 10: put(t, "a - b"); break;
            case 11: put(t, "a + b - a * b"); break;
            case 12: put(t, "mix(b, a, V16.a)"); break;
            case 13: put(t, "mix(b, a, x.a)"); break;
            case 14: put(t, "mix(b, a, c[0].a)"); break;
            case 15: put(t, "a + b * (1.0 - x.a)"); break;
            case 16: put(t, "mix(b, a, cur.a)"); break;
            case 18: put(t, "a + a.a * b"); break;
            case 19: put(t, "a * b + a.a"); break;
            case 20: put(t, "a + (1.0 - a.a) * b"); break;
            case 21: put(t, "(1.0 - a) * b + a.a"); break;
            case 22: case 23: put(t, "cur"); break;
            case 24: put(t, "vec4(4.0 * dot(a.rgb - 0.5, b.rgb - 0.5))"); break;
            case 25: put(t, "d + a * b"); break;
            case 26: put(t, "mix(b, a, d)"); break;
            default: put(t, "a");
            }
            put(t, ")%s;\n", part ? ".a" : "");
            if (!part && (op == 22 || op == 23)) put(t, "    shift = x.x * bump[%d].xy + x.y * bump[%d].zw;\n", i, i);
            if (!part && op == 23) put(t, "    lum = clamp(x.z * bump_l[%d].x + bump_l[%d].y, 0.0, 1.0);\n", i, i);
            if (!part && op == 24) break;           // the dot product also replaces alpha
        }
        put(t, "    %s = clamp(r, 0.0, 1.0);\n", k->stage[i].temp ? "tmp" : "cur");
    }
    if (k->specular) put(t, "    cur.rgb = min(cur.rgb + V%d.rgb, 1.0);\n", SEM_COLOR0 + 1);
    put(t, "    oC0 = cur;\n}\n");
    finish(s, t, 1);
}

// ---------------------------------------------------------------- the whole source text
char *sh_source(const Shader *s, uint32_t link, int variant)
{
    static const char *const kind[5] = {"", "", "sampler2D", "samplerCube", "sampler3D"};
    int alpha = variant & V_ALPHA, fog = (variant & V_FOG_MASK) / V_FOG;
    const char *stage = s->pixel ? "p" : "v";
    Text t = {0};
    put(&t, "#version 430 core\n");
    // Direct3D gives the four pixels of a square the same derivatives
    if (strstr(s->body, "DDX(") || strstr(s->body, "DDY(")) put(&t, "#extension GL_ARB_derivative_control : enable\n#ifdef GL_ARB_derivative_control\n#define DDX dFdxCoarse\n#define DDY dFdyCoarse\n#else\n#define DDX dFdx\n#define DDY dFdy\n#endif\n");
    // GLSL shares global names between the stages of one program, so each stage gets its own.
    put(&t, "#define c %sc_\n", stage);
    put(&t, "layout(std140, binding = %d) uniform Block%d { ivec4 %si_[16]; ivec4 %sb_[4]; vec4 c[256]; };\n", s->pixel, s->pixel, stage, stage);
    put(&t, "layout(std140, binding = 2) uniform Fixed { vec4 pos_fix; vec4 fog_color; vec4 fog_range; vec4 alpha_ref; vec4 clip_plane[6]; vec4 bump[8]; vec4 bump_l[8]; };\n");
    if (s->uses_int) for (int i = 0; i < 16; i++) {
        char f[16];
        snprintf(f, sizeof f, "#define I%d ", i); if (!strstr(s->body, f)) put(&t, "#define I%d %si_[%d]\n", i, stage, i);
        snprintf(f, sizeof f, "#define B%d ", i); if (!strstr(s->body, f)) put(&t, "#define B%d (%sb_[%d][%d] != 0)\n", i, stage, i / 4, i % 4);
    }
    // the largest finite number instead of infinity: Direct3D 9 hardware gives 0 for 0 * infinity, OpenGL does not
    put(&t, "float rcp_(float x) { return x == 0.0 ? 3.4e38 : 1.0 / x; }\n"
            "float rsq_(float x) { return x == 0.0 ? 3.4e38 : inversesqrt(abs(x)); }\n"
            "float log_(float x) { return x == 0.0 ? -3.4e38 : log2(abs(x)); }\n"
            "float exp_(float x) { return min(exp2(x), 3.4e38); }\n"
            "float pow_(float x, float y) { return y == 0.0 ? 1.0 : pow(abs(x), y); }\n");
    if (strstr(s->body, "logp_(")) put(&t, "vec4 logp_(float x) { float l = log_(x), e = floor(l); return x == 0.0 ? vec4(-3.4e38, 1.0, -3.4e38, 1.0) : vec4(e, abs(x) * exp2(-e), l, 1.0); }\n");
    // written out because NVIDIA's compiler gets mix(a, b, bvec4) wrong in some of the game's shaders
    if (strstr(s->body, "pick_(")) put(&t, "vec4 pick_(bvec4 b, vec4 x, vec4 y) { return vec4(b.x ? x.x : y.x, b.y ? x.y : y.y, b.z ? x.z : y.z, b.w ? x.w : y.w); }\n");
    put(&t, "vec4 lit_(vec4 v) { return vec4(1.0, max(v.x, 0.0), v.x > 0.0 && v.y > 0.0 ? pow(v.y, clamp(v.w, -127.9961, 127.9961)) : 0.0, 1.0); }\n");
    for (int i = 0; i < 16; i++) if (s->samplers >> i & 1) put(&t, "layout(binding = %d) uniform %s s%d;\n", i + (s->pixel ? 0 : 16), kind[s->sampler_type[i]], i);
    put(&t, "int aL = 0;\nbvec4 p0 = bvec4(false);\n");
    if (!s->pixel) {
        for (int i = 0; i < 16; i++) if (s->inputs >> i & 1) put(&t, "layout(location = %d) in vec4 v%d;\n", i, i);
        for (int i = 0; i < SEM_COUNT; i++) {
            if (link >> i & 1) put(&t, "%sout vec4 V%d;\n", variant & V_FLAT && (i == 16 || i == 17) ? "flat " : "", i);
            if (s->outputs >> i & 1) put(&t, "vec4 O%d = vec4(%s);\n", i, i == SEM_COLOR0 ? "1.0" : i == SEM_COLOR0 + 1 && s->major < 3 ? "0.0, 0.0, 0.0, 1.0" : "0.0");
        }
        // Not `invariant`: with it NVIDIA's driver stops dividing the other outputs by w after a draw whose w are all 1.
        put(&t, "out gl_PerVertex { vec4 gl_Position; float gl_PointSize;%s };\n", variant & V_CLIP ? " float gl_ClipDistance[6];" : "");
        if (variant & V_SPRITE) put(&t, "flat out vec3 sprite_;\n");
        put(&t, "ivec4 a0 = ivec4(0);\nvec4 oPos = vec4(0.0);\nfloat oFogV = 1.0, oPts = 1.0;\n");
    } else {
        uint32_t in = s->inputs | (fog ? 1u << SEM_FOG : 0);
        if (variant & V_SPRITE) put(&t, "flat in vec3 sprite_;\n");      // centre and size; drivers disagree on the direction of gl_PointCoord
        for (int i = 0; i < SEM_COUNT; i++) {
            if (!(in >> i & 1)) continue;
            if (variant & V_SPRITE && i < 8) put(&t, "vec4 V%d = vec4((gl_FragCoord.xy - sprite_.xy) / sprite_.z + 0.5, 0.0, 1.0);\n", i);
            else put(&t, "%sin vec4 V%d;\n", variant & V_FLAT && (i == 16 || i == 17) ? "flat " : "", i);
        }
        for (int i = 0; i < 4; i++) if (s->major < 2 ? i == 0 : s->outputs >> i & 1) put(&t, "layout(location = %d) out vec4 oC%d_;\nvec4 oC%d = vec4(0.0);\n", i, i, i);
        put(&t, "float oDepth = 0.0;\n#define vPos vec4(gl_FragCoord.xy - 0.5, 0.0, 0.0)\n#define vFace vec4(gl_FrontFacing ? 1.0 : -1.0)\n");
        if (s->relative_in) put(&t, "vec4 v_[16];\n");
        if (s->major < 2) {
            put(&t, "float row_[8];\nvec3 reflect_(vec3 n, vec3 e) { return 2.0 * dot(n, e) * rcp_(dot(n, n)) * n - e; }\n");
            for (int i = 0; i < 6; i++) {
                char f[8];
                snprintf(f, sizeof f, "t%d", i);
                if (strstr(s->body, f)) put(&t, "vec4 t%d = vec4(0.0);\n", i);
            }
        }
    }
    int need = t.n + strlen(s->body) + 8192;
    t.p = realloc(t.p, t.cap = need);
    t.n += sprintf(t.p + t.n, "%s", s->body);
    if (!s->pixel) {
        put(&t, "void main()\n{\n    main_();\n");
        if (s->major == 3) {
            put(&t, "#ifdef END_POS\n    END_POS\n#endif\n#ifdef END_PTS\n    END_PTS\n#endif\n");
            for (int i = 0; i < SEM_COUNT; i++) if (s->outputs >> i & 1) put(&t, "    END_%d\n", i);
        }
        for (int i = 0; i < SEM_COUNT; i++) if (link >> i & 1) {
            if (i == SEM_FOG && fog > 1) put(&t, "    V%d = vec4(oPos.%c);\n", i, variant & V_FOG_W ? 'w' : 'z');
            else if (i == SEM_FOG && s->major < 3) put(&t, "    V%d = vec4(oFogV);\n", i);
            else if (s->outputs >> i & 1) put(&t, s->major < 3 && (i == 16 || i == 17) ? "    V%d = clamp(O%d, 0.0, 1.0);\n" : "    V%d = O%d;\n", i, i);
            else put(&t, "    V%d = vec4(%s);\n", i, i == SEM_COLOR0 ? "1.0" : i == SEM_FOG || (i == SEM_COLOR0 + 1 && s->major < 3) ? "0.0, 0.0, 0.0, 1.0" : "0.0");
        }
        // Direct3D to OpenGL: pixel centres, depth 0..1, and rows stored top first
        if (variant & V_CLIP) put(&t, "    for (int i = 0; i < 6; i++) gl_ClipDistance[i] = dot(oPos, clip_plane[i]);\n");
        put(&t, "    gl_PointSize = clamp(%s, alpha_ref.z, alpha_ref.w);\n    oPos.xy += pos_fix.xy * oPos.w;\n    gl_Position = vec4(oPos.x, -oPos.y, 2.0 * oPos.z - oPos.w, oPos.w);\n", s->writes_size ? "oPts" : "alpha_ref.y");
        if (variant & V_SPRITE) put(&t, "    sprite_ = vec3((gl_Position.xy / gl_Position.w * 0.5 + 0.5) / vec2(pos_fix.x, -pos_fix.y) + pos_fix.zw, gl_PointSize);\n");
        put(&t, "}\n");
    } else {
        static const char *const test[9] = {"", "false", "a < r", "a == r", "a <= r", "a > r", "a != r", "a >= r", "true"};
        put(&t, "void main()\n{\n");
        if (s->relative_in) for (int i = 0; i < 16; i++) if (s->input_slot[i] != 0xff) put(&t, "    v_[%d] = V%d;\n", i, s->input_slot[i]);
        put(&t, s->major < 2 ? "    main_();\n    oC0 = r0;\n" : "    main_();\n");
        if (alpha < 8) put(&t, "    { float a = oC0.a, r = alpha_ref.x; if (!(%s)) discard; }\n", test[alpha]);
        if (fog > 1) {
            put(&t, "    float d = V%d.x;\n", SEM_FOG);
            put(&t, "    float f = %s;\n", fog == 4 ? "(fog_range.y - d) * rcp_(fog_range.y - fog_range.x)" : fog == 2 ? "exp(-d * fog_range.z)" : "exp(-d * d * fog_range.z * fog_range.z)");
        } else if (fog) put(&t, "    float f = V%d.x;\n", SEM_FOG);
        if (fog) put(&t, "    oC0.rgb = mix(fog_color.rgb, oC0.rgb, clamp(f, 0.0, 1.0));\n");
        for (int i = 0; i < 4; i++) if (s->major < 2 ? i == 0 : s->outputs >> i & 1) put(&t, "    oC%d_ = oC%d;\n", i, i);
        if (s->writes_depth) put(&t, "    gl_FragDepth = oDepth;\n");
        put(&t, "}\n");
    }
    return t.p;
}
