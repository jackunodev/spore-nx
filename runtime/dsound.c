// DirectSound: mixes all playing buffers to 48 kHz 16-bit stereo.
// Spore creates one looping half-second buffer (44.1 kHz, 16-bit, stereo) and refills it in blocks of 256 frames, about 45 ms ahead of
// the write cursor. It polls the cursors every 20 ms and uses no notifications, no 3D and no volume of DirectSound's.
// Guest objects are two words {method table, index}. The host's lock guards the state, so methods must not call the runtime with it held.
#include "runtime.h"
#include "sound.h"
#include <math.h>
#include <stdlib.h>

enum { OK = 0, NOINTERFACE = 0x80004002, OUTOFMEMORY = 0x8007000e, INVALIDPARAM = 0x80070057, UNSUPPORTED = 0x80004001,
       CONTROLUNAVAIL = 0x8878001e, INVALIDCALL = 0x88780032, PRIOLEVELNEEDED = 0x88780046, BADFORMAT = 0x88780064, NODRIVER = 0x88780078 };
enum { CAPS_PRIMARY = 1, CAPS_STATIC = 2, CAPS_FREQUENCY = 0x20, CAPS_PAN = 0x40, CAPS_VOLUME = 0x80 };
enum { MAX_OBJECTS = 256, BLOCK = 1024, SILENT_BLOCK = 256, MIN_RATE = 100, MAX_RATE = 200000,
       TAPS = 32, PHASES = 64 };                // resampling filter: length in frames, positions between two frames

typedef struct {
    uint32_t addr, index; int refs, is_buffer;
    uint32_t flags, mem, frames;                // mem: guest memory of the samples; 0 for the primary buffer
    uint16_t tag, channels, bits, align; uint32_t rate, mask;       // tag: 1 integer, 3 float
    uint32_t freq; int32_t volume, pan; float left, right;
    int playing, loop, fresh, stream;           // fresh: not mixed yet since it was started; stream: written while it plays
    uint32_t pos, frac;                         // next frame to mix, and 2^-32 parts of a frame
    uint64_t played, unwritten;                 // frames mixed since the start, and since the game last wrote
} Sound;
static Sound *objects[MAX_OBJECTS], *primary;
static struct {
    int started, silent, latency;               // silent: no device, the clock moves the cursors
    uint64_t last, zero, done;                  // time of the last block; silent: start time and frames done since then
    int block, heard;                           // size of the last block; heard: something other than silence was written
} S;
extern const Native vt_sound[], vt_soundbuffer[];
uint32_t rt_native_at(const Native *n);
// optional, so that a build without a sound driver still links
int host_audio_start(int rate, int channels, void (*fill)(int16_t *, int)) __attribute__((weak));

// ---------------------------------------------------------------- mixing; the lock is held
static float source[2 * (BLOCK * (MAX_RATE / SOUND_RATE + 1) + TAPS + 8)], sum[2 * BLOCK], kernel[PHASES + 1][TAPS];

// Windowed sinc: flat to 0.8 of the highest frequency of the source. Sounds above 48 kHz are not band-limited first.
static void make_kernel(void)
{
    if (kernel[0][TAPS / 2 - 1]) return;
    for (int p = 0; p <= PHASES; p++) {
        double k[TAPS], total = 0;
        for (int i = 0; i < TAPS; i++) {
            double x = i - (TAPS / 2 - 1) - (double)p / PHASES, a = M_PI * .92 * x, w = 2 * M_PI * (x / TAPS + .5);
            total += k[i] = (fabs(a) < 1e-9 ? 1 : sin(a) / a) * (.35875 - .48829 * cos(w) + .14128 * cos(2 * w) - .01168 * cos(3 * w));    // Blackman-Harris
        }
        for (int i = 0; i < TAPS; i++) kernel[p][i] = k[i] / total;
    }
}

static float sample(const uint8_t *p, int tag, int bits)
{
    if (tag == 3) { float f; memcpy(&f, p, 4); return f * 32768; }
    switch (bits) {
    case 8: return (p[0] - 128) * 256;
    case 16: return (int16_t)(p[0] | p[1] << 8);
    case 24: return (int32_t)((uint32_t)p[0] << 8 | p[1] << 16 | (uint32_t)p[2] << 24) / 65536.f;
    default: { int32_t v; memcpy(&v, p, 4); return v / 65536.f; }
    }
}

// n frames from position at on, as stereo floats in the range of 16-bit samples; silence outside a buffer that does not loop
static void fetch(const Sound *b, int64_t from, int n, float *o)
{
    if (from < 0) {
        if (b->loop) from = b->frames - 1 - (-from - 1) % b->frames;
        else { int k = -from < n ? -from : n; memset(o, 0, 8 * k); o += 2 * k; n -= k; from = 0; }
    }
    uint32_t at = from;
    const uint8_t *m = g_mem + b->mem;
    int ch = b->channels, w = b->bits / 8;
    for (int i = 0; i < n; ) {
        if (at >= b->frames) {
            if (!b->loop) { memset(o + 2 * i, 0, 8 * (n - i)); return; }
            at %= b->frames;
        }
        int run = b->frames - at < (uint32_t)(n - i) ? (int)(b->frames - at) : n - i;
        const uint8_t *p = m + (size_t)at * b->align;
        float *q = o + 2 * i;
        if (ch == 2 && b->tag == 1 && b->bits == 16) {
            const int16_t *s = (const int16_t *)p;
            for (int k = 0; k < 2 * run; k++) q[k] = s[k];
        } else for (int k = 0; k < run; k++, p += b->align, q += 2) {
            float l = sample(p, b->tag, b->bits), r = ch > 1 ? sample(p + w, b->tag, b->bits) : l;
            if (ch >= 3 && ch != 4) { float c = .7071f * sample(p + 2 * w, b->tag, b->bits); l += c; r += c; }     // centre; the fourth is the bass effect channel
            for (int j = ch == 4 ? 2 : 4; j + 1 < ch; j += 2) { l += .7071f * sample(p + j * w, b->tag, b->bits); r += .7071f * sample(p + (j + 1) * w, b->tag, b->bits); }
            q[0] = l; q[1] = r;
        }
        i += run; at += run;
    }
}

static void mix_buffer(Sound *b, int n, int audible)
{
    uint64_t step = ((uint64_t)b->freq << 32) / SOUND_RATE, end = b->frac + step * n;
    uint32_t moved = end >> 32;
    if (b->stream && b->unwritten >= b->frames) audible = 0;     // the game stopped refilling: do not repeat old sound for ever
    if (audible) {
        uint64_t f = b->frac;
        float l = b->left, r = b->right;
        if (step == 1ull << 32 && !f) {
            fetch(b, b->pos, n, source);
            for (int i = 0; i < n; i++) { sum[2 * i] += l * source[2 * i]; sum[2 * i + 1] += r * source[2 * i + 1]; }
        } else {
            fetch(b, (int64_t)b->pos - (TAPS / 2 - 1), (int)((f + step * (n - 1)) >> 32) + TAPS, source);
            for (int i = 0; i < n; i++, f += step) {
                const float *s = source + 2 * (f >> 32), *k = kernel[(uint32_t)f / (1u << 26)], *k1 = k + TAPS;
                float t = ((uint32_t)f & ((1u << 26) - 1)) * 0x1p-26f, x = 0, y = 0;
                for (int j = 0; j < TAPS; j++) { float w = k[j] + t * (k1[j] - k[j]); x += w * s[2 * j]; y += w * s[2 * j + 1]; }
                sum[2 * i] += l * x;
                sum[2 * i + 1] += r * y;
            }
        }
    }
    uint64_t pos = (uint64_t)b->pos + moved;
    b->frac = (uint32_t)end;
    b->fresh = 0;
    b->played += moved;
    b->unwritten += moved;
    if (pos >= b->frames && !b->loop) { b->playing = 0; b->pos = b->frac = 0; }
    else b->pos = pos % b->frames;
}

static void mix(int16_t *out, int n)            // out NULL: only move on
{
    if (out) memset(sum, 0, 8 * n);
    for (int i = 1; i < MAX_OBJECTS; i++) if (objects[i] && objects[i]->playing && objects[i]->mem) mix_buffer(objects[i], n, out != NULL);
    if (!out) return;
    float l = primary ? primary->left : 1, r = primary ? primary->right : 1;
    for (int i = 0; i < 2 * n; i++) {
        float v = sum[i] * (i & 1 ? r : l);
        out[i] = v >= 32767 ? 32767 : v <= -32768 ? -32768 : lrintf(v);
    }
}

static void fill(int16_t *out, int n)           // called by the device's thread
{
    host_lock();
    for (int k; n > 0; n -= k, out += 2 * k) {
        k = n < BLOCK ? n : BLOCK;
        mix(out, k);
        S.block = k;
    }
    S.last = host_ticks_ns();
    host_unlock();
}

static uint64_t frames_in(uint64_t ns) { return ns / 1000000000 * SOUND_RATE + ns % 1000000000 * SOUND_RATE / 1000000000; }
static void run_clock(void)                     // without a device: do what is due by now
{
    if (!S.silent) return;
    uint64_t due = frames_in(host_ticks_ns() - S.zero);
#ifdef EMU
    static int16_t out[2 * SILENT_BLOCK];
    if (emu_audio_recording()) for (; due - S.done >= SILENT_BLOCK; S.done += SILENT_BLOCK) { mix(out, SILENT_BLOCK); emu_audio_write(out, SILENT_BLOCK); }
#endif
    for (; due - S.done >= SILENT_BLOCK; S.done += SILENT_BLOCK) mix(NULL, SILENT_BLOCK);
    S.block = SILENT_BLOCK;
    S.last = S.zero + S.done / SOUND_RATE * 1000000000 + S.done % SOUND_RATE * 1000000000 / SOUND_RATE;
}

// Cursors in bytes. Everything before the write cursor has been mixed or may be at any moment; it moves smoothly between blocks.
// The play cursor is what is heard now.
static void cursors(const Sound *b, uint32_t *play, uint32_t *write)
{
    uint64_t now = host_ticks_ns(), t = now > S.last ? frames_in(now - S.last) : 0, ahead;
    if (t > (uint64_t)S.block) t = S.block;
    t = b->playing && !b->fresh ? t * b->freq / SOUND_RATE : 0;
    ahead = b->playing ? (uint64_t)S.latency * b->freq / SOUND_RATE : 0;
    if (ahead > b->played + t) ahead = b->played + t;
    if (ahead > b->frames / 2) ahead = b->frames / 2;
    *write = (b->pos + t) % b->frames * b->align;
    *play = (b->pos + t + b->frames - ahead) % b->frames * b->align;
}

// ---------------------------------------------------------------- objects
static uint32_t vtable(const Native *t, uint32_t *made)
{
    if (!*made) {
        uint32_t v[32], n = 0;
        for (; t[n].name; n++) v[n] = rt_native_at(&t[n]);
        *made = rt_static(v, 4 * n);
    }
    return *made;
}
static Sound *new_object(int is_buffer)
{
    static uint32_t vt[2];
    uint32_t table = is_buffer ? vtable(vt_soundbuffer, &vt[1]) : vtable(vt_sound, &vt[0]), a = gm_alloc(16), k = 1;
    Sound *o = calloc(1, sizeof *o);
    if (!a || !o) { gm_free(a); free(o); return NULL; }
    *o = (Sound){.addr = a, .refs = 1, .is_buffer = is_buffer, .left = 1, .right = 1};
    host_lock();
    while (k < MAX_OBJECTS && objects[k]) k++;
    if (k < MAX_OBJECTS) objects[o->index = k] = o;
    host_unlock();
    if (k == MAX_OBJECTS) { gm_free(a); free(o); return NULL; }
    wr32(g_mem, a, table);
    wr32(g_mem, a + 4, k);
    return o;
}
static Sound *this(Cpu *c)
{
    uint32_t a = ARG(0), k = a ? rd32(c->mem, a + 4) : 0;
    if (!k || k >= MAX_OBJECTS || !objects[k] || objects[k]->addr != a) rt_stop(c, "DirectSound call on a bad object %x", a);
    return objects[k];
}
static float gain(int32_t hundredths) { return hundredths <= -10000 ? 0 : powf(10, hundredths / 2000.f); }
static void set_gain(Sound *b)
{
    b->left = gain(b->volume - (b->pan > 0 ? b->pan : 0));
    b->right = gain(b->volume + (b->pan < 0 ? b->pan : 0));
}

N(s_QueryInterface)
{
    static const uint32_t own[3][4] = {{0, 0, 0xc0, 0x46000000}, {0x279afa83, 0x11ce4981, 0x200021a5, 0x60e50baf}, {0x279afa85, 0x11ce4981, 0x200021a5, 0x60e50baf}};
    Sound *o = this(c);
    const uint32_t *id = PTR(ARG(1));
    if (!memcmp(id, own[0], 16) || !memcmp(id, own[1 + o->is_buffer], 16)) { host_lock(); o->refs++; host_unlock(); wr32(c->mem, ARG(2), o->addr); STD_RET(3, OK); }
    logf_("sound: interface %08x-%04x-%04x is not available", id[0], id[1] & 0xffff, id[1] >> 16);
    wr32(c->mem, ARG(2), 0);
    STD_RET(3, NOINTERFACE);
}
N(s_AddRef) { Sound *o = this(c); host_lock(); int r = ++o->refs; host_unlock(); STD_RET(1, r); }
N(s_Release)
{
    Sound *o = this(c);
    host_lock();
    int r = --o->refs;
    if (!r) { objects[o->index] = NULL; if (o == primary) primary = NULL; }
    host_unlock();
    if (!r) { wr32(c->mem, o->addr + 4, 0); gm_free(o->mem); gm_free(o->addr); free(o); }
    STD_RET(1, r);
}

// ---------------------------------------------------------------- IDirectSound
static uint32_t read_format(Cpu *c, uint32_t p, Sound *b)       // WAVEFORMATEX or WAVEFORMATEXTENSIBLE
{
    uint32_t tag = rd16(c->mem, p), ch = rd16(c->mem, p + 2), rate = rd32(c->mem, p + 4), align = rd16(c->mem, p + 12), bits = rd16(c->mem, p + 14), mask = 0;
    if (tag == 0xfffe) { if (rd16(c->mem, p + 16) < 22) return INVALIDPARAM; mask = rd32(c->mem, p + 20); tag = rd32(c->mem, p + 24); }
    if ((tag != 1 && tag != 3) || !ch || ch > 8 || (tag == 3 ? bits != 32 : bits != 8 && bits != 16 && bits != 24 && bits != 32)) return BADFORMAT;
    if (align != ch * bits / 8 || rate < MIN_RATE || rate > MAX_RATE) return BADFORMAT;
    b->tag = tag; b->channels = ch; b->rate = b->freq = rate; b->align = align; b->bits = bits; b->mask = mask;
    return OK;
}
N(s_CreateSoundBuffer)
{
    this(c);
    uint32_t d = ARG(1), out = ARG(2);
    if (!d || !out || rd32(c->mem, d) < 20) STD_RET(4, INVALIDPARAM);
    uint32_t flags = rd32(c->mem, d + 4), bytes = rd32(c->mem, d + 8), format = rd32(c->mem, d + 16), r;
    wr32(c->mem, out, 0);
    if (flags & CAPS_PRIMARY) {
        if (format || bytes) STD_RET(4, INVALIDPARAM);
        host_lock();
        Sound *p = primary;
        if (p) p->refs++;
        host_unlock();
        if (!p) {
            if (!(p = new_object(1))) STD_RET(4, OUTOFMEMORY);
            p->flags = flags; p->tag = 1; p->channels = 2; p->bits = 16; p->align = 4; p->rate = p->freq = SOUND_RATE;
            primary = p;
        }
        wr32(c->mem, out, p->addr);
        STD_RET(4, OK);
    }
    if (!format) STD_RET(4, INVALIDPARAM);
    Sound f = {0}, *b;
    if ((r = read_format(c, format, &f))) STD_RET(4, r);
    if (bytes < f.align || bytes > 0x0fffffff) STD_RET(4, INVALIDPARAM);
    bytes -= bytes % f.align;
    uint32_t mem = gm_alloc(bytes);
    if (!mem || !(b = new_object(1))) { gm_free(mem); STD_RET(4, OUTOFMEMORY); }
    memset(PTR(mem), f.bits == 8 ? 128 : 0, bytes);
    b->flags = flags; b->mem = mem; b->frames = bytes / f.align;
    b->tag = f.tag; b->channels = f.channels; b->bits = f.bits; b->align = f.align; b->rate = b->freq = f.rate; b->mask = f.mask;
    wr32(c->mem, out, b->addr);
    STD_RET(4, OK);
}
N(s_GetCaps)
{
    this(c);
    uint32_t p = ARG(1);
    if (!p || rd32(c->mem, p) < 96) STD_RET(2, INVALIDPARAM);
    memset(PTR(p + 4), 0, 92);
    wr32(c->mem, p + 4, 0xf1f);                 // mono, stereo, 8 and 16 bit, any rate
    wr32(c->mem, p + 8, MIN_RATE);
    wr32(c->mem, p + 12, MAX_RATE);
    wr32(c->mem, p + 16, 1);
    STD_RET(2, OK);
}
N(s_SetCooperativeLevel) { this(c); STD_RET(3, OK); }
N(s_Compact) { this(c); STD_RET(1, OK); }
N(s_GetSpeakerConfig) { this(c); wr32(c->mem, ARG(1), 0x140004); STD_RET(2, OK); }     // stereo, wide angle
N(s_SetSpeakerConfig) { this(c); STD_RET(2, OK); }
N(s_Initialize) { this(c); STD_RET(2, OK); }

// ---------------------------------------------------------------- IDirectSoundBuffer
N(b_GetCaps)
{
    Sound *b = this(c);
    uint32_t p = ARG(1);
    if (!p || rd32(c->mem, p) < 20) STD_RET(2, INVALIDPARAM);
    wr32(c->mem, p + 4, b->flags); wr32(c->mem, p + 8, b->frames * b->align); wr32(c->mem, p + 12, 0); wr32(c->mem, p + 16, 0);
    STD_RET(2, OK);
}
N(b_GetCurrentPosition)
{
    Sound *b = this(c);
    uint32_t play = 0, write = 0;
    host_lock();
    run_clock();
    if (b->frames) cursors(b, &play, &write);
    host_unlock();
    if (ARG(1)) wr32(c->mem, ARG(1), play);
    if (ARG(2)) wr32(c->mem, ARG(2), write);
    STD_RET(3, OK);
}
N(b_GetFormat)
{
    Sound *b = this(c);
    uint8_t f[40] = {0};
    uint32_t n = b->mask || b->channels > 2 ? 40 : 18, size = ARG(2);
    wr16(f, 0, n == 40 ? 0xfffe : b->tag); wr16(f, 2, b->channels); wr32(f, 4, b->rate); wr32(f, 8, b->rate * b->align); wr16(f, 12, b->align); wr16(f, 14, b->bits);
    if (n == 40) {
        wr16(f, 16, 22); wr16(f, 18, b->bits); wr32(f, 20, b->mask); wr32(f, 24, b->tag);
        wr32(f, 28, 0x00100000); wr32(f, 32, 0xaa000080); wr32(f, 36, 0x719b3800);
    }
    if (ARG(1)) memcpy(PTR(ARG(1)), f, size < n ? size : n);
    if (ARG(3)) wr32(c->mem, ARG(3), n);
    STD_RET(4, OK);
}
N(b_GetVolume) { Sound *b = this(c); if (!(b->flags & CAPS_VOLUME)) STD_RET(2, CONTROLUNAVAIL); wr32(c->mem, ARG(1), b->volume); STD_RET(2, OK); }
N(b_GetPan) { Sound *b = this(c); if (!(b->flags & CAPS_PAN)) STD_RET(2, CONTROLUNAVAIL); wr32(c->mem, ARG(1), b->pan); STD_RET(2, OK); }
N(b_GetFrequency) { Sound *b = this(c); if (!(b->flags & CAPS_FREQUENCY)) STD_RET(2, CONTROLUNAVAIL); wr32(c->mem, ARG(1), b->freq); STD_RET(2, OK); }
N(b_GetStatus)
{
    Sound *b = this(c);
    host_lock();
    run_clock();
    uint32_t s = b->playing ? b->loop ? 5 : 1 : 0;
    host_unlock();
    wr32(c->mem, ARG(1), s);
    STD_RET(2, OK);
}
N(b_Lock)
{
    Sound *b = this(c);
    uint32_t at = ARG(1), n = ARG(2), size = b->frames * b->align, flags = ARG(7), play;
    if (!b->mem) STD_RET(8, PRIOLEVELNEEDED);
    if (flags & 1) { host_lock(); run_clock(); cursors(b, &play, &at); host_unlock(); }     // from the write cursor
    if (flags & 2) n = size;                                                                // the entire buffer
    if (at >= size || !n || n > size || !ARG(3) || !ARG(4)) STD_RET(8, INVALIDPARAM);
    uint32_t first = n < size - at ? n : size - at;
    wr32(c->mem, ARG(3), b->mem + at);
    wr32(c->mem, ARG(4), first);
    if (ARG(5)) wr32(c->mem, ARG(5), n > first ? b->mem : 0);
    if (ARG(6)) wr32(c->mem, ARG(6), n - first);
    STD_RET(8, OK);
}
N(b_Unlock)
{
    Sound *b = this(c);
    host_lock();
    b->unwritten = 0;
    if (b->playing) b->stream = 1;
    host_unlock();
    if (!S.heard && ARG(1)) {
        uint32_t i = 0, n = ARG(2);
        const uint8_t *p = PTR(ARG(1));
        while (i < n && p[i] == (b->bits == 8 ? 128 : 0)) i++;
        if (i < n) { S.heard = 1; logf_("sound: the game writes the first sound that is not silence"); }
    }
    STD_RET(5, OK);
}
N(b_Play)
{
    Sound *b = this(c);
    uint32_t flags = ARG(3);
    host_lock();
    int start = b->mem && !S.started;
    if (start) { S.started = 1; make_kernel(); }
    host_unlock();
    if (start) {                                // the device asks for its first blocks before this returns
        int latency = host_audio_start ? host_audio_start(SOUND_RATE, 2, fill) : 0;
        logf_("sound: %s, first buffer %u Hz, %u bits, %u channels, %u frames", latency ? "device open" : "no device", b->rate, b->bits, b->channels, b->frames);
        host_lock();
        S.latency = latency ? latency : BLOCK;
        S.zero = S.last = host_ticks_ns();
        S.silent = !latency;
        host_unlock();
    }
    host_lock();
    run_clock();
    b->loop = flags & 1;
    if (!b->playing) { b->playing = b->fresh = 1; b->played = b->unwritten = 0; b->stream = 0; }
    host_unlock();
    STD_RET(4, OK);
}
N(b_Stop)
{
    Sound *b = this(c);
    host_lock();
    run_clock();
    b->playing = 0;
    host_unlock();
    STD_RET(1, OK);
}
N(b_SetCurrentPosition)
{
    Sound *b = this(c);
    if (!b->mem) STD_RET(2, INVALIDCALL);
    if (ARG(1) >= b->frames * b->align) STD_RET(2, INVALIDPARAM);
    host_lock();
    run_clock();
    b->pos = ARG(1) / b->align;
    b->frac = 0;
    b->played = 0;
    b->fresh = 1;
    host_unlock();
    STD_RET(2, OK);
}
N(b_SetFormat)                                  // primary buffer only
{
    Sound *b = this(c), f = {0};
    if (b->mem) STD_RET(2, INVALIDCALL);
    uint32_t r = ARG(1) ? read_format(c, ARG(1), &f) : INVALIDPARAM;
    if (!r && f.channels > 2) r = BADFORMAT;    // a stereo device: the game then never mixes for surround loudspeakers
    if (!r) { b->tag = f.tag; b->channels = f.channels; b->bits = f.bits; b->align = f.align; b->rate = b->freq = f.rate; b->mask = f.mask; }
    STD_RET(2, r);
}
N(b_SetVolume)
{
    Sound *b = this(c);
    int32_t v = ARG(1);
    if (!(b->flags & CAPS_VOLUME)) STD_RET(2, CONTROLUNAVAIL);
    if (v > 0 || v < -10000) STD_RET(2, INVALIDPARAM);
    host_lock(); run_clock(); b->volume = v; set_gain(b); host_unlock();
    STD_RET(2, OK);
}
N(b_SetPan)
{
    Sound *b = this(c);
    int32_t v = ARG(1);
    if (!(b->flags & CAPS_PAN)) STD_RET(2, CONTROLUNAVAIL);
    if (v > 10000 || v < -10000) STD_RET(2, INVALIDPARAM);
    host_lock(); run_clock(); b->pan = v; set_gain(b); host_unlock();
    STD_RET(2, OK);
}
N(b_SetFrequency)
{
    Sound *b = this(c);
    uint32_t v = ARG(1) ? ARG(1) : b->rate;
    if (!(b->flags & CAPS_FREQUENCY)) STD_RET(2, CONTROLUNAVAIL);
    if (v < MIN_RATE || v > MAX_RATE) STD_RET(2, INVALIDPARAM);
    host_lock(); run_clock(); b->freq = v; host_unlock();
    STD_RET(2, OK);
}
N(b_Restore) { this(c); STD_RET(1, OK); }

// Method tables; entries without a function stop the game with their name.
#define M(p, name) {#name, n_##p##_##name}
#define NO(name) {name, 0}
const Native vt_sound[] = {
    M(s, QueryInterface), M(s, AddRef), M(s, Release), M(s, CreateSoundBuffer), M(s, GetCaps), NO("IDirectSound::DuplicateSoundBuffer"),
    M(s, SetCooperativeLevel), M(s, Compact), M(s, GetSpeakerConfig), M(s, SetSpeakerConfig), M(s, Initialize), NO("IDirectSound8::VerifyCertification"), {0, 0}};
const Native vt_soundbuffer[] = {
    M(s, QueryInterface), M(s, AddRef), M(s, Release), M(b, GetCaps), M(b, GetCurrentPosition), M(b, GetFormat), M(b, GetVolume), M(b, GetPan),
    M(b, GetFrequency), M(b, GetStatus), NO("IDirectSoundBuffer::Initialize"), M(b, Lock), M(b, Play), M(b, SetCurrentPosition), M(b, SetFormat),
    M(b, SetVolume), M(b, SetPan), M(b, SetFrequency), M(b, Stop), M(b, Unlock), M(b, Restore), NO("IDirectSoundBuffer8::SetFX"),
    NO("IDirectSoundBuffer8::AcquireResources"), NO("IDirectSoundBuffer8::GetObjectInPath"), {0, 0}};

// ---------------------------------------------------------------- DSOUND.dll
static const uint32_t device_id[4] = {0x53504f52, 0x4e58, 1, 0};     // any fixed value: the game asks every 5 s whether the default device changed
N(DirectSoundCreate)
{
    if (!ARG(1)) STD_RET(3, INVALIDPARAM);
    Sound *o = new_object(0);
    wr32(c->mem, ARG(1), o ? o->addr : 0);
    STD_RET(3, o ? OK : OUTOFMEMORY);
}
N(GetDeviceID)
{
    if (!ARG(0) || !ARG(1)) STD_RET(2, INVALIDPARAM);
    memcpy(PTR(ARG(1)), device_id, 16);
    STD_RET(2, OK);
}
const Native natives_sound[] = {{"DSOUND.dll!#1", n_DirectSoundCreate}, {"DSOUND.dll!#9", n_GetDeviceID}, {0, 0}};
