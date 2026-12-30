// Windows, messages and the rest of the desktop: one full-screen window of fixed size.
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

enum { SCREEN_W = 1280, SCREEN_H = 720, MAX_WINDOWS = 64, DESKTOP = 0x10010, CURSOR = 0x20010, DC = 0x30010, MONITOR = 0x40010 };
typedef struct { char name[64]; uint32_t proc; int wide, extra; } Class;
typedef struct { int used, visible, dirty; Class *cls; uint32_t proc, style, ex, id, user, parent, instance, extra[16]; int x, y, w, h; } Window;
typedef struct { uint32_t hwnd, msg, wp, lp, time; } Msg;
static Class classes[64];
static Window windows[MAX_WINDOWS];                 // handle = 0x100 + 4 * index
static Msg queue[1024];
static unsigned q_head, q_tail;
static struct { uint32_t hwnd, id, ms, proc; uint64_t next; } timers[32];
static int quit_code = -1;
static uint32_t focus, active, capture, cursor;
static int cursor_x = SCREEN_W / 2, cursor_y = SCREEN_H / 2, cursor_count;

static Window *win(uint32_t h) { uint32_t k = (h - 0x100) / 4; return h >= 0x100 && h % 4 == 0 && k < MAX_WINDOWS && windows[k].used ? &windows[k] : NULL; }
static uint32_t send(Cpu *c, uint32_t h, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Window *w = win(h);
    return w && w->proc ? rt_callback(c, w->proc, 4, h, msg, wp, lp) : 0;
}
static int post(uint32_t h, uint32_t msg, uint32_t wp, uint32_t lp)
{
    host_lock();
    // repeats and wheel steps give way first, so that a release is never lost while the game is loading
    int ok = q_tail - q_head < (msg == 0x20a || (msg == 0x100 && lp >> 30 & 1) ? 512 : 1024);
    if (ok) queue[q_tail++ % 1024] = (Msg){h, msg, wp, lp, host_ticks_ns() / 1000000};
    host_wake();
    host_unlock();
    return ok;
}
static void text(Cpu *c, uint32_t p, int wide, char *out, int size)
{
    *out = 0;
    if (!p) return;
    if (p < 0x10000) snprintf(out, size, "#%u", p);
    else if (wide) to_utf8(c->mem, p, -1, out, size);
    else snprintf(out, size, "%s", (char *)PTR(p));
}

// ---- classes and windows
static uint32_t add_class(Cpu *c, uint32_t proc, uint32_t name, int wide, uint32_t extra)
{
    for (int i = 0; i < 64; i++) if (!classes[i].proc) {
        text(c, name, wide, classes[i].name, 64);
        classes[i].proc = proc; classes[i].wide = wide; classes[i].extra = extra;
        return 0xc000 + i;
    }
    return 0;
}
N(RegisterClassA) { uint32_t p = ARG(0); STD_RET(1, add_class(c, rd32(c->mem, p + 4), rd32(c->mem, p + 36), 0, rd32(c->mem, p + 12))); }
N(RegisterClassExW) { uint32_t p = ARG(0); STD_RET(1, add_class(c, rd32(c->mem, p + 8), rd32(c->mem, p + 40), 1, rd32(c->mem, p + 16))); }
N(UnregisterClassA) { char n[64]; text(c, ARG(0), 0, n, 64); for (int i = 0; i < 64; i++) if (classes[i].proc && !strcasecmp(classes[i].name, n)) classes[i].proc = 0; STD_RET(2, 1); }
static uint32_t create(Cpu *c, int wide)
{
    char name[64], title[128];
    Class *k = NULL;
    uint32_t a = ARG(1);
    text(c, a, wide, name, 64);
    text(c, ARG(2), wide, title, 128);
    for (int i = 0; i < 64; i++) if (classes[i].proc && (a == 0xc000u + i || !strcasecmp(classes[i].name, name))) k = &classes[i];
    if (!k) { logf_("CreateWindowEx: class %s not registered", name); SET_ERROR(1407); return 0; }
    int i = 0;
    while (i < MAX_WINDOWS && windows[i].used) i++;
    if (i == MAX_WINDOWS) return 0;
    Window *w = &windows[i];
    uint32_t h = 0x100 + 4 * i, style = ARG(3);
    int x = ARG(4), y = ARG(5), cx = ARG(6), cy = ARG(7);
    if (x == INT32_MIN) x = y = 0;
    if (cx == INT32_MIN) { cx = SCREEN_W; cy = SCREEN_H; }
    *w = (Window){.used = 1, .cls = k, .proc = k->proc, .style = style, .ex = ARG(0), .parent = ARG(8), .id = ARG(9), .instance = ARG(10), .x = x, .y = y, .w = cx, .h = cy};
    logf_("window %x: class %s, title \"%s\", %dx%d at %d,%d, style %x", h, name, title, cx, cy, x, y, style);
    uint32_t cs = gm_alloc(48);
    uint32_t v[12] = {ARG(11), ARG(10), ARG(9), ARG(8), cy, cx, y, x, style, ARG(2), a, ARG(0)};
    memcpy(PTR(cs), v, 48);
    uint32_t mm = gm_alloc(40);
    uint32_t mi[10] = {0, 0, SCREEN_W, SCREEN_H, 0, 0, 112, 27, SCREEN_W, SCREEN_H};
    memcpy(PTR(mm), mi, 40);
    send(c, h, 0x24, 0, mm);
    gm_free(mm);
    int ok = send(c, h, 0x81, 0, cs) != 0;
    if (ok) ok = (int32_t)send(c, h, 1, 0, cs) != -1;
    gm_free(cs);
    if (!ok) { w->used = 0; return 0; }
    if (style & 0x10000000) {
        w->visible = w->dirty = 1;
        send(c, h, 0x18, 1, 0);
        focus = active = h;
        send(c, h, 0x1c, 1, 0); send(c, h, 6, 1, 0); send(c, h, 7, 0, 0);
    }
    send(c, h, 5, 0, cy << 16 | (cx & 0xffff));
    return h;
}
N(CreateWindowExA) { STD_RET(12, create(c, 0)); }
N(CreateWindowExW) { STD_RET(12, create(c, 1)); }
N(DestroyWindow)
{
    uint32_t h = ARG(0);
    Window *w = win(h);
    if (w) { send(c, h, 2, 0, 0); send(c, h, 0x82, 0, 0); w->used = 0; if (focus == h) focus = 0; if (active == h) active = 0; }
    STD_RET(1, w != NULL);
}
N(ShowWindow)
{
    uint32_t h = ARG(0), show = ARG(1) != 0;
    Window *w = win(h);
    if (!w) STD_RET(2, 0);
    int was = w->visible;
    w->visible = show;
    if (show && !was) w->dirty = 1;
    if (show && !was) {
        w->style |= 0x10000000;
        send(c, h, 0x18, 1, 0);
        focus = active = h;
        send(c, h, 0x1c, 1, 0); send(c, h, 6, 1, 0); send(c, h, 7, 0, 0);
        send(c, h, 5, 0, w->h << 16 | (w->w & 0xffff));
    } else if (!show && was) { w->style &= ~0x10000000; send(c, h, 0x18, 0, 0); }
    STD_RET(2, was);
}
static void place(Cpu *c, uint32_t h, int x, int y, int cx, int cy)
{
    Window *w = win(h);
    if (!w) return;
    int sized = cx != w->w || cy != w->h, moved = x != w->x || y != w->y;
    w->x = x; w->y = y; w->w = cx; w->h = cy;
    if (moved) send(c, h, 3, 0, y << 16 | (x & 0xffff));
    if (sized) w->dirty = 1;
    if (sized) send(c, h, 5, 0, cy << 16 | (cx & 0xffff));
}
N(MoveWindow) { place(c, ARG(0), ARG(1), ARG(2), ARG(3), ARG(4)); STD_RET(6, 1); }
N(SetWindowPos)
{
    Window *w = win(ARG(0));
    uint32_t f = ARG(6);
    if (w) place(c, ARG(0), f & 2 ? w->x : (int)ARG(2), f & 2 ? w->y : (int)ARG(3), f & 1 ? w->w : (int)ARG(4), f & 1 ? w->h : (int)ARG(5));
    STD_RET(7, w != NULL);
}
static uint32_t *slot(Window *w, int k)
{
    static uint32_t none;
    if (k >= 0 && k < 64) return &w->extra[k / 4];
    switch (k) { case -4: return &w->proc; case -6: return &w->instance; case -8: return &w->parent; case -12: return &w->id;
                 case -16: return &w->style; case -20: return &w->ex; case -21: return &w->user; }
    return &none;
}
N(GetWindowLongA) { Window *w = win(ARG(0)); STD_RET(2, w ? *slot(w, ARG(1)) : 0); }
static uint32_t set_long(Cpu *c) { Window *w = win(ARG(0)); if (!w) return 0; uint32_t *p = slot(w, ARG(1)), old = *p; *p = ARG(2); return old; }
N(SetWindowLongA) { STD_RET(3, set_long(c)); }
N(SetWindowLongW) { STD_RET(3, set_long(c)); }
static void rect(Cpu *c, uint32_t p, int l, int t, int r, int b) { int v[4] = {l, t, r, b}; memcpy(PTR(p), v, 16); }
N(GetClientRect) { Window *w = win(ARG(0)); rect(c, ARG(1), 0, 0, w ? w->w : SCREEN_W, w ? w->h : SCREEN_H); STD_RET(2, 1); }
N(GetWindowRect) { Window *w = win(ARG(0)); rect(c, ARG(1), w ? w->x : 0, w ? w->y : 0, w ? w->x + w->w : SCREEN_W, w ? w->y + w->h : SCREEN_H); STD_RET(2, 1); }
N(AdjustWindowRectEx) { STD_RET(4, 1); }            // no frame around the client area
N(ClientToScreen) { Window *w = win(ARG(0)); uint32_t p = ARG(1); if (w) { wr32(c->mem, p, rd32(c->mem, p) + w->x); wr32(c->mem, p + 4, rd32(c->mem, p + 4) + w->y); } STD_RET(2, 1); }
N(ScreenToClient) { Window *w = win(ARG(0)); uint32_t p = ARG(1); if (w) { wr32(c->mem, p, rd32(c->mem, p) - w->x); wr32(c->mem, p + 4, rd32(c->mem, p + 4) - w->y); } STD_RET(2, 1); }
N(IsIconic) { STD_RET(1, 0); }
N(IsZoomed) { STD_RET(1, 0); }
N(IsWindowVisible) { Window *w = win(ARG(0)); STD_RET(1, w && w->visible); }
N(GetDesktopWindow) { STD_RET(0, DESKTOP); }
N(GetForegroundWindow) { STD_RET(0, active); }
N(GetActiveWindow) { STD_RET(0, active); }
N(SetActiveWindow) { uint32_t o = active; active = ARG(0); STD_RET(1, o); }
N(SetFocus) { uint32_t o = focus; focus = ARG(0); STD_RET(1, o); }
N(GetAncestor) { STD_RET(2, ARG(0)); }
N(GetMenu) { STD_RET(1, 0); }
N(GetWindowThreadProcessId) { if (ARG(1)) wr32(c->mem, ARG(1), 1000); STD_RET(2, 1); }
N(SetWindowTextW) { STD_RET(2, 1); }
// The game draws one frame per WM_PAINT: its main loop invalidates the window, then reads messages.
N(UpdateWindow) { Window *w = win(ARG(0)); if (w && w->visible && w->dirty) send(c, ARG(0), 15, 0, 0); STD_RET(1, w != NULL); }
N(InvalidateRect) { Window *w = win(ARG(0)); if (w) w->dirty = 1; STD_RET(3, w != NULL); }
N(ValidateRect) { Window *w = win(ARG(0)); if (w) w->dirty = 0; STD_RET(2, w != NULL); }
N(BeginPaint)
{
    Window *w = win(ARG(0));
    uint32_t p = ARG(1);
    memset(PTR(p), 0, 64);
    wr32(c->mem, p, DC);
    if (w) { w->dirty = 0; wr32(c->mem, p + 16, w->w); wr32(c->mem, p + 20, w->h); }
    STD_RET(2, DC);
}
N(EndPaint) { STD_RET(2, 1); }
N(FillRect) { STD_RET(3, 1); }
N(IntersectRect)
{
    int a[4], b[4];
    memcpy(a, PTR(ARG(1)), 16); memcpy(b, PTR(ARG(2)), 16);
    for (int i = 0; i < 2; i++) { if (b[i] > a[i]) a[i] = b[i]; if (b[i + 2] < a[i + 2]) a[i + 2] = b[i + 2]; }
    int ok = a[0] < a[2] && a[1] < a[3];
    if (!ok) memset(a, 0, 16);
    memcpy(PTR(ARG(0)), a, 16);
    STD_RET(3, ok);
}

// ---- messages
static uint32_t def_proc(Cpu *c)
{
    switch (ARG(1)) {
    case 0x81: return 1;                            // WM_NCCREATE
    case 0x14: return 1;                            // WM_ERASEBKGND
    case 0x0f: { Window *w = win(ARG(0)); if (w) w->dirty = 0; return 0; }
    case 0x10: post(ARG(0), 0x12, 0, 0); return 0;
    case 0x20: return 0;
    }
    return 0;
}
N(DefWindowProcA) { STD_RET(4, def_proc(c)); }
N(DefWindowProcW) { STD_RET(4, def_proc(c)); }
static uint32_t peek(Cpu *c)
{
    uint32_t out = ARG(0), lo = ARG(2), hi = ARG(3), take = ARG(4) & 1;
    uint64_t now = host_ticks_ns();
    Msg m = {0};
    int found = 0;
    host_lock();
    for (unsigned i = q_head; i != q_tail && !found; i++) {
        Msg *q = &queue[i % 1024];
        if ((ARG(1) && q->hwnd != ARG(1)) || ((lo || hi) && (q->msg < lo || q->msg > hi))) continue;
        m = *q;
        found = 1;
        if (take) { for (unsigned k = i; k != q_head; k--) queue[k % 1024] = queue[(k - 1) % 1024]; q_head++; }
    }
    if (!found && quit_code >= 0) { m.msg = 0x12; m.wp = quit_code; found = 1; if (take) quit_code = -1; }
    for (int i = 0; i < MAX_WINDOWS && !found; i++)
        if (windows[i].used && windows[i].visible && windows[i].dirty && (!ARG(1) || ARG(1) == 0x100u + 4 * i) && ((!lo && !hi) || (lo <= 15 && hi >= 15))) {
            m = (Msg){0x100 + 4 * i, 15, 0, 0, now / 1000000};     // stays until the window is painted
            found = 1;
        }
    for (int i = 0; i < 32 && !found; i++)
        if (timers[i].ms && now >= timers[i].next) {
            if (take) timers[i].next = now + timers[i].ms * 1000000ull;
            m = (Msg){timers[i].hwnd, 0x113, timers[i].id, timers[i].proc, now / 1000000};
            found = 1;
        }
    host_unlock();
    if (!found) return 0;
    if (m.msg == 0x200 && take && !capture) send(c, m.hwnd, 0x20, m.hwnd, 1 | 0x200 << 16);     // WM_SETCURSOR: the game picks the shape
    uint32_t v[7] = {m.hwnd, m.msg, m.wp, m.lp, m.time, cursor_x, cursor_y};
    memcpy(PTR(out), v, 28);
    return 1;
}
N(PeekMessageA) { STD_RET(5, peek(c)); }
N(PeekMessageW) { STD_RET(5, peek(c)); }
N(TranslateMessage) { STD_RET(1, 0); }
N(DispatchMessageW)
{
    uint32_t v[4];
    memcpy(v, PTR(ARG(0)), 16);
    if (v[1] == 0x113 && v[3]) { rt_callback(c, v[3], 4, v[0], v[1], v[2], (uint32_t)(host_ticks_ns() / 1000000)); STD_RET(1, 0); }
    uint32_t r = send(c, v[0], v[1], v[2], v[3]);
    STD_RET(1, r);
}
N(PostMessageA) { STD_RET(4, post(ARG(0), ARG(1), ARG(2), ARG(3))); }
N(SendMessageA) { uint32_t r = send(c, ARG(0), ARG(1), ARG(2), ARG(3)); STD_RET(4, r); }
N(PostQuitMessage) { quit_code = ARG(0) & 0x7fffffff; STD_RET(1, 0); }
N(SetTimer)
{
    uint32_t id = ARG(1), r = 0;
    int at = -1;
    host_lock();
    for (int i = 0; i < 32; i++) {
        if (timers[i].ms && timers[i].hwnd == ARG(0) && timers[i].id == id && id) { at = i; break; }
        if (!timers[i].ms && at < 0) at = i;
    }
    if (at >= 0) {
        r = id ? id : 0x7000u + at;
        timers[at].hwnd = ARG(0); timers[at].id = r; timers[at].ms = ARG(2) < 10 ? 10 : ARG(2); timers[at].proc = ARG(3);
        timers[at].next = host_ticks_ns() + timers[at].ms * 1000000ull;
    }
    host_unlock();
    STD_RET(4, r);
}
N(KillTimer) { int ok = 0; for (int i = 0; i < 32; i++) if (timers[i].ms && timers[i].hwnd == ARG(0) && timers[i].id == ARG(1)) { timers[i].ms = 0; ok = 1; } STD_RET(2, ok); }
N(SetWindowsHookExA) { STD_RET(4, 0x50010); }
N(UnhookWindowsHookEx) { STD_RET(1, 1); }
N(CallNextHookEx) { STD_RET(4, 0); }
static uint32_t message_box(Cpu *c, int wide)
{
    char t[1024], h[128];
    text(c, ARG(1), wide, t, sizeof t);
    text(c, ARG(2), wide, h, sizeof h);
    logf_("MESSAGE BOX \"%s\": %s", h, t);
    uint32_t kind = ARG(3) & 15;
    return kind == 0 || kind == 1 ? 1 : kind == 2 ? 3 : kind == 5 ? 2 : 6;      // OK, Abort, Cancel, Yes
}
N(MessageBoxA) { STD_RET(4, message_box(c, 0)); }
N(MessageBoxW) { STD_RET(4, message_box(c, 1)); }

// ---- mouse and keyboard
N(GetCursorPos) { wr32(c->mem, ARG(0), cursor_x); wr32(c->mem, ARG(0) + 4, cursor_y); STD_RET(1, 1); }
N(SetCursorPos) { cursor_x = ARG(0); cursor_y = ARG(1); STD_RET(2, 1); }
N(SetCursor) { uint32_t o = cursor; cursor = ARG(0); STD_RET(1, o); }
N(ShowCursor) { cursor_count += ARG(0) ? 1 : -1; STD_RET(1, cursor_count); }
N(SetCapture) { uint32_t o = capture; capture = ARG(0); STD_RET(1, o); }
N(ReleaseCapture) { capture = 0; STD_RET(0, 1); }
// Cursor pictures: 0 is the standard arrow, the others come from the .cur files the game unpacks. Handles are CURSOR + 4 * index.
static Pointer pictures[64];
static uint32_t picture_id;
static uint32_t le(const uint8_t *p, int n) { uint32_t v = 0; while (n--) v = v << 8 | p[n]; return v; }
static int read_cursor(const uint8_t *f, uint32_t n, Pointer *o)
{
    if (n > 12 && !memcmp(f, "RIFF", 4)) {          // animated: the first picture
        for (uint32_t i = 12; i + 8 < n; i++) if (!memcmp(f + i, "icon", 4)) return read_cursor(f + i + 8, n - i - 8, o);
        return 0;
    }
    if (n < 22 || le(f, 2) || le(f + 2, 2) != 2) return 0;
    const uint8_t *best = NULL;
    uint32_t best_bits = 0;
    for (uint32_t i = 0; i < le(f + 4, 2) && 22 + 16 * i <= n; i++) {       // most colours of the first size
        const uint8_t *e = f + 6 + 16 * i;
        uint32_t at = le(e + 12, 4);
        if (at > n || n - at < 40 || le(f + at, 4) != 40 || (best && (e[0] != best[0] || le(f + at + 14, 2) <= best_bits))) continue;
        best = e; best_bits = le(f + at + 14, 2);
    }
    if (!best) return 0;
    const uint8_t *d = f + le(best + 12, 4), *end = f + n;
    int w = le(d + 4, 4), h = le(d + 8, 4) / 2, bits = le(d + 14, 2), colours = le(d + 32, 4);
    if (w < 1 || h < 1 || w > 256 || h > 256) return 0;
    if (bits <= 8 && !colours) colours = 1 << bits;
    const uint8_t *palette = d + 40, *colour = palette + 4 * (bits <= 8 ? colours : 0);
    int row = (w * bits + 31) / 32 * 4, mask_row = (w + 31) / 32 * 4, any = 0;
    const uint8_t *mask = colour + row * h;
    if (mask + (bits == 32 ? 0 : mask_row * h) > end) return 0;
    uint32_t *px = malloc(w * h * 4);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint8_t *s = colour + row * (h - 1 - y);
        uint32_t v = bits == 32 ? le(s + 4 * x, 4) : bits == 24 ? le(s + 3 * x, 3) : bits <= 8 ? le(palette + 4 * (s[x * bits / 8] >> (8 - bits - x * bits % 8) & ((1 << bits) - 1)), 3) : 0;
        if (bits == 32) any |= v >> 24;
        px[y * w + x] = v;
    }
    if (!any) for (int y = 0; y < h && mask + mask_row * h <= end; y++) for (int x = 0; x < w; x++)
        px[y * w + x] = (px[y * w + x] & 0xffffff) | (mask[mask_row * (h - 1 - y) + x / 8] >> (7 - x % 8) & 1 ? 0 : 0xff000000);
    *o = (Pointer){w, h, le(best + 4, 2), le(best + 6, 2), 0, px};
    return 1;
}
static void make_arrow(void)
{
    static const char *const art[19] = {"#", "##", "#.#", "#..#", "#...#", "#....#", "#.....#", "#......#", "#.......#", "#........#", "#.....#####", "#..#..#", "#.# #..#", "##  #..#",
                                        "#    #..#", "     #..#", "      #..#", "      #..#", "       ##"};
    uint32_t *px = calloc(12 * 19, 4);
    for (int y = 0; y < 19; y++) for (int x = 0; art[y][x]; x++) if (art[y][x] != ' ') px[y * 12 + x] = art[y][x] == '#' ? 0xff000000 : 0xffffffff;
    pictures[0] = (Pointer){12, 19, 0, 0, ++picture_id, px};
}
int in_pointer(Pointer *p, int *x, int *y)
{
    uint32_t k = (cursor - CURSOR) / 4;
    if (cursor_count < 0 || cursor < CURSOR || k >= 64 || !pictures[k].pixels) return 0;
    *p = pictures[k];
    *x = cursor_x; *y = cursor_y;
    return 1;
}
N(LoadCursorA) { if (!pictures[0].pixels) make_arrow(); STD_RET(2, CURSOR); }
N(LoadIconA) { STD_RET(2, 0x60010); }
N(LoadImageW)                                       // the game only loads cursors, from files
{
    uint32_t n = 0;
    uint8_t *f = ARG(2) == 2 && ARG(5) & 0x10 ? rt_load_file(c, 1, 1, &n) : NULL;
    int k = 1;
    while (k < 64 && pictures[k].pixels) k++;
    if (!f || k == 64 || !read_cursor(f, n, &pictures[k])) { logf_("LoadImage: %s", !f ? "no file" : "not a cursor this port can read"); free(f); STD_RET(6, 0); }
    pictures[k].id = ++picture_id;
    free(f);
    STD_RET(6, CURSOR + 4 * k);
}
N(GetIconInfo)
{
    uint32_t k = (ARG(0) - CURSOR) / 4, v[5] = {0, 0, 0, 0x60020, 0x60030};
    if (k < 64) { v[1] = pictures[k].hot_x; v[2] = pictures[k].hot_y; }
    memcpy(PTR(ARG(1)), v, 20);
    STD_RET(2, 1);
}
N(DestroyCursor)
{
    uint32_t k = (ARG(0) - CURSOR) / 4;
    if (k && k < 64 && ARG(0) != cursor) { host_lock(); free((void *)pictures[k].pixels); pictures[k].pixels = NULL; host_unlock(); }
    STD_RET(1, 1);
}
static uint8_t keys[256];                           // bit 7: down, bit 0: toggled by every press
static int buttons_down;
static void set_key(int vk, int down) { if (down && !(keys[vk] & 0x80)) keys[vk] ^= 1; keys[vk] = (keys[vk] & 1) | (down ? 0x80 : 0); }
void in_cursor(int *x, int *y) { *x = cursor_x; *y = cursor_y; }
void in_mouse(int x, int y, int buttons, int wheel)
{
    static const struct { int bit, vk, down; } b[3] = {{IN_LEFT, 1, 0x201}, {IN_RIGHT, 2, 0x204}, {IN_MIDDLE, 4, 0x207}};
    static uint64_t last_time;
    static int last_down, last_x, last_y;
    uint32_t h = capture ? capture : focus;
    x = x < 0 ? 0 : x >= SCREEN_W ? SCREEN_W - 1 : x;
    y = y < 0 ? 0 : y >= SCREEN_H ? SCREEN_H - 1 : y;
    uint32_t at = y << 16 | x, mods = (keys[16] & 0x80 ? 4 : 0) | (keys[17] & 0x80 ? 8 : 0);
    if (x != cursor_x || y != cursor_y) {
        cursor_x = x; cursor_y = y;
        host_lock();                                // a move that was not read yet is replaced
        Msg *q = &queue[(q_tail - 1) % 1024];
        int merge = q_tail != q_head && q->msg == 0x200 && q->hwnd == h;
        if (merge) q->lp = at;
        host_unlock();
        if (!merge) post(h, 0x200, buttons_down | mods, at);
    }
    for (int i = 0; i < 3; i++) if ((buttons ^ buttons_down) & b[i].bit) {
        int down = (buttons & b[i].bit) != 0, msg = down ? b[i].down : b[i].down + 1;
        buttons_down ^= b[i].bit;
        set_key(b[i].vk, down);
        if (down) {
            uint64_t now = host_ticks_ns();
            if (last_down == msg && now - last_time < 500000000 && abs(x - last_x) < 4 && abs(y - last_y) < 4) { msg += 2; last_down = 0; }
            else { last_down = msg; last_time = now; last_x = x; last_y = y; }
        }
        post(h, msg, buttons_down | mods, at);
    }
    if (wheel) post(h, 0x20a, (uint32_t)(wheel * 120) << 16 | buttons_down | mods, at);
}
void in_key(int vk, int down)
{
    static const char row[4][13] = {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
    static const struct { uint8_t vk, scan, extended; } other[] = {{27, 1, 0}, {8, 14, 0}, {9, 15, 0}, {13, 28, 0}, {17, 29, 0}, {16, 42, 0}, {18, 56, 0}, {32, 57, 0},
        {37, 75, 1}, {38, 72, 1}, {39, 77, 1}, {40, 80, 1}, {33, 73, 1}, {34, 81, 1}, {35, 79, 1}, {36, 71, 1}, {45, 82, 1}, {46, 83, 1}, {187, 13, 0}, {189, 12, 0}, {188, 51, 0}, {190, 52, 0}, {191, 53, 0}};
    static const uint8_t first[4] = {2, 16, 30, 44};
    vk &= 255;
    uint32_t scan = vk >= 112 && vk < 122 ? vk - 112 + 59 : 0, was = keys[vk] >> 7;
    for (int r = 0; r < 4 && !scan; r++) for (int i = 0; row[r][i]; i++) if (row[r][i] == vk) scan = first[r] + i;
    for (unsigned i = 0; i < sizeof other / sizeof *other; i++) if (other[i].vk == vk) scan = other[i].scan | other[i].extended << 8;
    if (!down && !was) return;
    set_key(vk, down);
    int alt = vk == 18 || keys[18] & 0x80;
    post(focus, (alt ? 0x104 : 0x100) + !down, vk, 1 | scan << 16 | (alt && vk != 18) << 29 | was << 30 | (uint32_t)!down << 31);
}
void in_char(int unit) { post(focus, 0x102, unit, 1); }
static uint32_t key_state(int vk) { return keys[vk & 255] & 0x80 ? 0xffff8000 | (keys[vk & 255] & 1) : keys[vk & 255] & 1; }
N(GetAsyncKeyState) { STD_RET(1, key_state(ARG(0)) & 0xffff8000); }
N(GetKeyState) { STD_RET(1, key_state(ARG(0))); }
N(GetKeyboardState) { memcpy(PTR(ARG(0)), keys, 256); STD_RET(1, 1); }
N(GetKeyboardLayout) { STD_RET(1, 0x04090409); }
N(GetDoubleClickTime) { STD_RET(0, 500); }

// ---- screen
N(GetSystemMetrics)
{
    static const struct { int id, v; } t[] = {{0, SCREEN_W}, {1, SCREEN_H}, {16, SCREEN_W}, {17, SCREEN_H}, {13, 32}, {14, 32}, {11, 32}, {12, 32},
        {36, 4}, {37, 4}, {43, 3}, {49, 16}, {50, 16}, {61, SCREEN_W}, {62, SCREEN_H}, {68, 4}, {69, 4}, {75, 1}, {78, SCREEN_W}, {79, SCREEN_H},
        {80, 1}, {81, 1}, {19, 1}, {59, SCREEN_W}, {60, SCREEN_H}};
    int id = ARG(0), v = 0;
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (t[i].id == id) v = t[i].v;
    STD_RET(1, v);
}
N(SystemParametersInfoA)
{
    uint32_t a = ARG(0), p = ARG(2);
    if (a == 0x30) rect(c, p, 0, 0, SCREEN_W, SCREEN_H);
    else if (a == 0x68 && p) wr32(c->mem, p, 3);
    else if (p && !(a & 1) && a < 0x2000) { logf_("SystemParametersInfo(%x): not known", a); STD_RET(4, 0); }
    STD_RET(4, 1);
}
N(MonitorFromWindow) { STD_RET(2, MONITOR); }
N(GetMonitorInfoA)
{
    uint32_t p = ARG(1), n = rd32(c->mem, p);
    rect(c, p + 4, 0, 0, SCREEN_W, SCREEN_H); rect(c, p + 20, 0, 0, SCREEN_W, SCREEN_H);
    wr32(c->mem, p + 36, 1);
    if (n >= 72) memcpy(PTR(p + 40), "\\\\.\\DISPLAY1", 13);
    STD_RET(2, 1);
}
N(EnumDisplayMonitors)
{
    uint32_t p = gm_alloc(16);
    rect(c, p, 0, 0, SCREEN_W, SCREEN_H);
    uint32_t r = rt_callback(c, ARG(2), 4, MONITOR, 0, p, ARG(3));
    gm_free(p);
    STD_RET(4, r != 0);
}
N(GetDC) { STD_RET(1, DC); }
N(ReleaseDC) { STD_RET(2, 1); }
N(CreateDCA) { STD_RET(4, DC); }
N(DeleteDC) { STD_RET(1, 1); }
N(DeleteObject) { STD_RET(1, 1); }
N(CreateSolidBrush) { STD_RET(1, 0x60010); }
N(ExtEscape) { STD_RET(6, 0); }
N(GetDeviceCaps)
{
    int id = ARG(1);
    STD_RET(2, id == 8 ? SCREEN_W : id == 10 ? SCREEN_H : id == 12 ? 32 : id == 14 ? 1 : id == 88 || id == 90 ? 96 : id == 116 ? 60 : 0);
}
N(GetProcessWindowStation) { STD_RET(0, 0x70010); }
N(GetUserObjectInformationW)
{
    uint32_t need = 16;                             // "WinSta0"
    if (ARG(4)) wr32(c->mem, ARG(4), need);
    if (ARG(1) == 1 && ARG(2)) { uint32_t f[3] = {0, 0, 1}; memcpy(PTR(ARG(2)), f, ARG(3) < 12 ? ARG(3) : 12); STD_RET(5, 1); }
    if (ARG(3) < need) { SET_ERROR(122); STD_RET(5, 0); }
    from_utf8(c->mem, ARG(2), 8, "WinSta0");
    STD_RET(5, 1);
}

// ---- clipboard, drag and drop, input methods: absent
N(OpenClipboard) { STD_RET(1, 0); }
N(CloseClipboard) { STD_RET(0, 1); }
N(EmptyClipboard) { STD_RET(0, 1); }
N(GetClipboardData) { STD_RET(1, 0); }
N(SetClipboardData) { STD_RET(2, 0); }
N(SetClipboardViewer) { STD_RET(1, 0); }
N(ChangeClipboardChain) { STD_RET(2, 0); }
N(IsClipboardFormatAvailable) { STD_RET(1, 0); }
N(OleInitialize) { STD_RET(1, 0); }
N(OleUninitialize) { STD_RET(0, 0); }
N(CoLockObjectExternal) { STD_RET(3, 0); }
N(RegisterDragDrop) { STD_RET(2, 0); }
N(RevokeDragDrop) { STD_RET(1, 0); }
N(ImmDisableTextFrameService) { STD_RET(1, 1); }
N(ImmGetContext) { STD_RET(1, 0); }
N(ImmReleaseContext) { STD_RET(2, 1); }
N(ImmSimulateHotKey) { STD_RET(2, 0); }

// ---- text layout: left to right only
N(ScriptItemize)
{   // text, length, max items, control, state, items, count
    uint32_t items = ARG(5);
    if (ARG(2) < 2) STD_RET(7, 0x8007000e);
    memset(PTR(items), 0, 16);
    wr32(c->mem, items + 8, ARG(1));
    wr32(c->mem, ARG(6), 1);
    STD_RET(7, 0);
}
N(ScriptBreak)
{   // text, length, analysis, one byte per character: soft break 1, white space 2, character stop 4, word stop 8
    uint32_t t = ARG(0), n = ARG(1), o = ARG(3);
    int was = 1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t x = rd16(c->mem, t + 2 * i);
        int space = x == ' ' || (x >= 9 && x <= 13), wide = x >= 0x2e80 && x < 0xd7b0;
        wr8(c->mem, o + i, (space ? 2 : 0) | 4 | (!space && was ? 8 : 0) | (i && !space && (was || wide || rd16(c->mem, t + 2 * i - 2) == '-') ? 1 : 0));
        was = space;
    }
    STD_RET(4, 0);
}
N(ImmGetCandidateListW) { STD_RET(4, 0); }
N(ImmGetCompositionStringW) { STD_RET(4, 0); }
N(ImmGetConversionStatus) { STD_RET(3, 0); }
N(ImmGetOpenStatus) { STD_RET(1, 0); }
N(ImmNotifyIME) { STD_RET(4, 0); }
N(ImmSetCompositionStringW) { STD_RET(6, 0); }
N(ImmSetConversionStatus) { STD_RET(3, 0); }
N(ImmSetOpenStatus) { STD_RET(2, 0); }
N(DragQueryFileW) { STD_RET(4, 0); }
N(ShellExecuteW) { STD_RET(6, 31); }                // no program is associated

// ---- devices that are not there yet
N(DirectInput8Create) { STD_RET(5, 0x80004005); }   // the game asks XInput first; this only covers other controllers

// ---- network: always unreachable
#define NET_FAIL(n, v) do { SET_ERROR(10050); STD_RET(n, v); } while (0)
N(net_1) { NET_FAIL(1, -1); }
N(net_2) { NET_FAIL(2, -1); }
N(net_3) { NET_FAIL(3, -1); }
N(net_4) { NET_FAIL(4, -1); }
N(net_5) { NET_FAIL(5, -1); }
N(net_6) { NET_FAIL(6, -1); }
N(net_name) { SET_ERROR(11001); STD_RET(1, 0); }
N(net_ok) { STD_RET(0, 0); }
N(net_isset) { STD_RET(2, 0); }
N(net_error) { STD_RET(0, rd32(c->mem, LAST_ERROR)); }
N(net_set_error) { SET_ERROR(ARG(0)); STD_RET(1, 0); }
N(inet_addr) { unsigned a, b, d, e; STD_RET(1, sscanf(PTR(ARG(0)), "%u.%u.%u.%u", &a, &b, &d, &e) == 4 && (a | b | d | e) < 256 ? a | b << 8 | d << 16 | e << 24 : 0xffffffff); }
N(inet_ntoa)
{
    static uint32_t buffer;
    uint32_t v = ARG(0);
    if (!buffer) buffer = rt_static(NULL, 16);
    snprintf(PTR(buffer), 16, "%u.%u.%u.%u", v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24);
    STD_RET(1, buffer);
}
N(WSAIoctl) { NET_FAIL(9, -1); }
N(WSASocketA) { NET_FAIL(6, -1); }

const Native natives_user[] = {
    E(DirectInput8Create), E(WSAIoctl), E(WSASocketA),
    {"WS2_32.dll!#112", n_net_set_error},
    {"WSOCK32.dll!#1", n_net_3}, {"WSOCK32.dll!#2", n_net_3}, {"WSOCK32.dll!#3", n_net_1}, {"WSOCK32.dll!#4", n_net_3}, {"WSOCK32.dll!#5", n_net_3}, {"WSOCK32.dll!#6", n_net_3}, {"WSOCK32.dll!#7", n_net_5}, {"WSOCK32.dll!#10", n_inet_addr}, {"WSOCK32.dll!#11", n_inet_ntoa}, {"WSOCK32.dll!#12", n_net_3}, {"WSOCK32.dll!#13", n_net_2}, {"WSOCK32.dll!#16", n_net_4}, {"WSOCK32.dll!#17", n_net_6}, {"WSOCK32.dll!#18", n_net_5}, {"WSOCK32.dll!#19", n_net_4}, {"WSOCK32.dll!#20", n_net_6}, {"WSOCK32.dll!#21", n_net_5}, {"WSOCK32.dll!#22", n_net_2}, {"WSOCK32.dll!#23", n_net_3}, {"WSOCK32.dll!#52", n_net_name}, {"WSOCK32.dll!#111", n_net_error}, {"WSOCK32.dll!#116", n_net_ok}, {"WSOCK32.dll!#151", n_net_isset},
    E(RegisterClassA), E(RegisterClassExW), E(UnregisterClassA), E(CreateWindowExA), E(CreateWindowExW), E(DestroyWindow),
    E(ShowWindow), E(MoveWindow), E(SetWindowPos), E(GetWindowLongA), E(SetWindowLongA), E(SetWindowLongW), E(GetClientRect),
    E(GetWindowRect), E(AdjustWindowRectEx), E(ClientToScreen), E(ScreenToClient), E(IsIconic), E(IsZoomed), E(IsWindowVisible),
    E(GetDesktopWindow), E(GetForegroundWindow), E(GetActiveWindow), E(SetActiveWindow), E(SetFocus), E(GetAncestor),
    E(GetMenu), E(GetWindowThreadProcessId), E(SetWindowTextW), E(UpdateWindow), E(InvalidateRect), E(ValidateRect),
    E(BeginPaint), E(EndPaint), E(FillRect), E(IntersectRect), E(DefWindowProcA), E(DefWindowProcW), E(PeekMessageA),
    E(PeekMessageW), E(TranslateMessage), E(DispatchMessageW), E(PostMessageA), E(SendMessageA), E(PostQuitMessage),
    E(SetTimer), E(KillTimer), E(SetWindowsHookExA), E(UnhookWindowsHookEx), E(CallNextHookEx), E(MessageBoxA), E(MessageBoxW),
    E(GetCursorPos), E(SetCursorPos), E(SetCursor), E(ShowCursor), E(SetCapture), E(ReleaseCapture), E(LoadCursorA),
    E(LoadIconA), E(LoadImageW), E(GetIconInfo), E(DestroyCursor), E(GetAsyncKeyState), E(GetKeyState), E(GetKeyboardState), E(GetKeyboardLayout),
    E(GetDoubleClickTime), E(GetSystemMetrics), E(SystemParametersInfoA), E(MonitorFromWindow), E(GetMonitorInfoA),
    E(EnumDisplayMonitors), E(GetDC), E(ReleaseDC), E(CreateDCA), E(DeleteDC), E(DeleteObject), E(CreateSolidBrush),
    E(ExtEscape), E(GetDeviceCaps), E(GetProcessWindowStation), E(GetUserObjectInformationW), E(OpenClipboard), E(CloseClipboard),
    E(EmptyClipboard), E(GetClipboardData), E(SetClipboardData), E(SetClipboardViewer), E(ChangeClipboardChain), E(IsClipboardFormatAvailable),
    E(OleInitialize), E(OleUninitialize), E(CoLockObjectExternal), E(RegisterDragDrop), E(RevokeDragDrop), E(ImmDisableTextFrameService),
    E(ImmGetContext), E(ImmReleaseContext), E(ImmSimulateHotKey), 
    E(ScriptItemize), E(ScriptBreak), E(ImmGetCandidateListW), E(ImmGetCompositionStringW), E(ImmGetConversionStatus), E(ImmGetOpenStatus), E(ImmNotifyIME), E(ImmSetCompositionStringW), E(ImmSetConversionStatus), E(ImmSetOpenStatus), E(DragQueryFileW), E(ShellExecuteW), {0, 0}};
