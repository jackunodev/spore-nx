// Turns a controller and a touch screen into the mouse and keyboard input the game knows, with a layout for each stage.
// The keys are those of the game's own TriggerConfig files. The README lists the controls.
#include "input.h"
#include "runtime.h"
#include <stdio.h>

enum { W = 1280, H = 720 };
enum { POINTER, CELL, CREATURE, ADVENTURE, STRATEGY, SPACE, LAYOUTS };
static const char *const names[LAYOUTS] = {"POINTER", "CELL", "CREATURE", "ADVENTURE", "STRATEGY", "SPACE"};
// what a button does: a virtual key, or one of these
enum { LEFT = 1, RIGHT = 2, SWAP = 0x100, IN, OUT };                // SWAP: while held, the right stick changes between camera and pointer
enum { STICK_NONE, STICK_POINTER, STICK_CAMERA, STICK_KEYS, STICK_STEER };       // KEYS: W A S D. STEER: hold the left button around the middle
static const struct { uint8_t left, right; uint16_t button[15]; } layouts[LAYOUTS] = {
    //             left stick     right stick       A     B      X    Y    L     R    ZL   ZR  plus up   down left right right stick pressed
    [POINTER]   = {STICK_POINTER, STICK_CAMERA,  {LEFT, RIGHT, 32,  13,  16,   17,  OUT, IN, 27,  0,   0,   0,   0,   9}},
    [CELL]      = {STICK_STEER,   STICK_POINTER, {LEFT, RIGHT, 32,  9,   SWAP, 16,  OUT, IN, 27,  '1', '3', '4', '2', 0}},
    [CREATURE]  = {STICK_KEYS,    STICK_CAMERA,  {LEFT, 32,    'F', 9,   SWAP, 16,  OUT, IN, 27,  '1', '3', '4', '2', 191}},
    [ADVENTURE] = {STICK_KEYS,    STICK_CAMERA,  {LEFT, 32,    9,   'F', SWAP, 16,  OUT, IN, 27,  '1', '3', '4', '2', 191}},
    [STRATEGY]  = {STICK_POINTER, STICK_KEYS,    {LEFT, RIGHT, 32,  9,   188,  190, OUT, IN, 27,  '1', '3', '4', '2', 0}},
    [SPACE]     = {STICK_KEYS,    STICK_POINTER, {LEFT, RIGHT, 36,  35,  SWAP, 16,  OUT, IN, 27,  '1', '3', '4', '2', 'L'}},
};
static const uint16_t pads[14] = {PAD_A, PAD_B, PAD_X, PAD_Y, PAD_L, PAD_R, PAD_ZL, PAD_ZR, PAD_PLUS, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_RSTICK};

static uint32_t game_mode(void)                     // App::cGameModeManager: the list of modes and the number of the active one
{
    uint32_t m = g_mem ? rd32(g_mem, 0x15fe8a8) : 0;
    if (!m || m > g_mem_size - 0x40) return 0;
    uint32_t list = rd32(g_mem, m + 0x14), end = rd32(g_mem, m + 0x18), i = rd32(g_mem, m + 0x28);
    if (!list || end > g_mem_size || end < list || i >= (end - list) / 24) return 0;
    return rd32(g_mem, list + 24 * i + 4);
}
static int game_paused(void)                        // dialogs, menus and conversations stop the game
{
    uint32_t time = g_mem ? rd32(g_mem, 0x167fae4) : 0, app = g_mem ? rd32(g_mem, 0x15fe8a4) : 0;
    return (time && time < g_mem_size - 0x80 && rd32(g_mem, time + 0x48) & 1)       // Simulator::cGameTimeManager
        || (app && app < g_mem_size - 0x180 && rd32(g_mem, app) == 0x14145c0 && (int32_t)rd32(g_mem, app + 0x160) > 0);     // App::cAppSystem, for the cell stage
}
static int layout_for(uint32_t mode)
{
    switch (mode) {
    case 0x1654c00: return CELL;
    case 0x1654c01: return CREATURE;
    case 0x1654c10: return ADVENTURE;
    case 0x1654c02: case 0x1654c04: return STRATEGY;
    case 0x1654c05: return SPACE;
    }
    return POINTER;                                 // menus, editors, films
}

static char note[64];
static uint64_t note_until;
static int fps_shown = 1, hidden;
int in_note(char out[64], uint64_t now) { if (now >= __atomic_load_n(&note_until, __ATOMIC_ACQUIRE)) return 0; memcpy(out, note, 64); return 1; }
int in_fps(void) { return fps_shown; }
void in_fps_option(int on) { fps_shown = on; }
int in_stage(void) { return layout_for(game_mode()); }
int in_steering(void) { return hidden; }
static void tell(const char *s, uint64_t now) { __atomic_store_n(&note_until, 0, __ATOMIC_RELEASE); snprintf(note, sizeof note, "%s", s); __atomic_store_n(&note_until, now + 2500000000ull, __ATOMIC_RELEASE); }

static float stick(float *x, float *y)      // direction, and as the result how far it is pushed: 0 to 1, nothing near the centre
{
    float n = sqrtf(*x * *x + *y * *y);
    if (n < 0.15f) { *x = *y = 0; return 0; }
    *x /= n; *y /= n;
    return n > 1 ? 1 : (n - 0.15f) / 0.85f;
}

// ---- text fields: UTFWin's window manager knows which window has the keyboard, and WinTextEdit is the only class that takes text
static uint32_t text_field(void)
{
    uint32_t manager = g_mem ? rd32(g_mem, 0x15fdc44) : 0;
    if (!manager || manager > g_mem_size - 0x700) return 0;
    uint32_t f = rd32(g_mem, manager + 0x68c);
    if (!f || f > g_mem_size - 0x700 || rd32(g_mem, f) != 0x14464b8 || rd32(g_mem, f + 0x214) & 1) return 0;       // 1: read only
    return f;
}
static float field_f(uint32_t f, int at) { float v; memcpy(&v, g_mem + f + at, 4); return v; }
static int inside(uint32_t f, int x, int y)
{
    float l = field_f(f, 0x17c), t = field_f(f, 0x180);
    return x >= l - 4 && y >= t - 4 && x < l + field_f(f, 0x90) - field_f(f, 0x88) + 4 && y < t + field_f(f, 0x94) - field_f(f, 0x8c) + 4;
}
static int field_length(uint32_t f, uint32_t *text)
{
    uint32_t a = rd32(g_mem, f + 0xb0), b = rd32(g_mem, f + 0xb4);
    *text = a;
    return a && b >= a && b < g_mem_size && b - a < 8192 ? (b - a) / 2 : 0;
}
static uint32_t wanted;                             // the field that was clicked
int in_wants_text(char *text, int size, int *longest)
{
    uint32_t f = __atomic_exchange_n(&wanted, 0, __ATOMIC_ACQ_REL), from;
    if (!f || f != text_field()) return 0;
    int n = field_length(f, &from), most = rd32(g_mem, f + 0x264);
    text[to_utf8(g_mem, from, n, text, size - 1)] = 0;
    *longest = most > 0 && most < 250 ? most : 250; // more would not fit into the message queue
    return 1;
}
void in_text(const char *s)
{
    uint32_t f = text_field(), from;
    if (!f) return;
    int n = field_length(f, &from), at = rd32(g_mem, f + 0x268);
    if (at < 0 || at > n) at = n;
    for (int i = 0; i < n && i < 350; i++) { int vk = i < at ? 8 : 46; in_key(vk, 1); in_key(vk, 0); }     // backspace, then delete
    for (const uint8_t *p = (const uint8_t *)s; *p;) {
        int more = *p < 0xc0 ? 0 : *p < 0xe0 ? 1 : *p < 0xf0 ? 2 : 3;
        uint32_t u = more ? *p & (0x3f >> more) : *p;
        for (p++; more && *p; more--) u = u << 6 | (*p++ & 63);
        if (u < 0x10000) in_char(u);
        else { in_char(0xd7c0 + (u >> 10)); in_char(0xdc00 | (u & 0x3ff)); }
    }
}

// ---- choosing with the directional buttons
static struct { int step, x, y, back_x, back_y; } click;        // a click somewhere else, after which the pointer returns
static void click_at(int x, int y, int back_x, int back_y) { click.step = 1; click.x = x; click.y = y; click.back_x = back_x; click.back_y = back_y; }
static Target targets[512];
static int scroll;                                  // steps of the wheel to do, for a list that goes on
static int go(int dx, int dy, int *px, int *py)     // moves the pointer to the next thing in this direction
{
    int n = menu_targets(targets, 512), x, y;
    for (int i = 0; i < n; i++) {
        const Target *t = &targets[i];
        if (t->kind == TARGET_SLIDER && *px >= t->l && *px < t->r && *py >= t->t && *py < t->b) {
            int moved = menu_slide(t, dx, dy, &x, &y);
            if (moved > 0) click_at(x, y, x, y);
            if (moved >= 0) return 0;               // also at the end of the slider: only the other axis leaves it
        }
    }
    for (int k = 0; k < n && dy; k++) {             // up and down stay in the same list, and scroll it at its edge if it goes on
        static Target same[512];
        const Target *t = &targets[k];
        if (*px < t->l || *px >= t->r || *py < t->t || *py >= t->b) continue;
        uint32_t list = menu_list(t, 0);
        int m = 0;
        for (int i = 0; list && i < n; i++) if (menu_list(&targets[i], 0) == list) same[m++] = targets[i];
        int i = menu_next(same, m, *px, *py, dx, dy);
        if (i >= 0) { *px = same[i].x; *py = same[i].y; return 1; }
        if (list && menu_list(t, dy)) { scroll = -dy; return 0; }
        break;
    }
    int i = menu_next(targets, n, *px, *py, dx, dy);
    if (i < 0) return 0;
    *px = targets[i].x; *py = targets[i].y;
    return 1;
}
static int go_back(int px, int py)                  // presses the arrow back or the red cross, if there is one
{
    static const int order[3] = {TARGET_PREVIOUS, TARGET_BACK, TARGET_RETURN};
    int n = menu_targets(targets, 512);
    for (int k = 0; k < 3; k++) for (int i = 0; i < n; i++) if (targets[i].kind == order[k]) { click_at(targets[i].x, targets[i].y, px, py); return 1; }
    return 0;
}
static uint32_t up(uint32_t window) { return window && window < g_mem_size - 0x300 ? rd32(g_mem, window + 0x38) : 0; }
static uint32_t number(uint32_t window) { return window && window < g_mem_size - 0x300 ? rd32(g_mem, window + 0x80) : 0; }
static int menu_open(void)      // every button within reach is in the layer of menus, so a menu covers the stage; for the cell stage's Options nothing else tells
{
    uint32_t manager = g_mem ? rd32(g_mem, 0x15fdc44) : 0, root = manager && manager < g_mem_size - 0x700 ? rd32(g_mem, manager + 4) : 0;
    int n = root ? menu_targets(targets, 512) : 0, way_out = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = targets[i].window;
        for (int k = 0; k < 40 && w && up(w) != root; k++) w = up(w);
        if (number(w) != 0x5f1bfc10) return 0;
        way_out |= targets[i].kind == TARGET_BACK || targets[i].kind == TARGET_ACCEPT || targets[i].kind == TARGET_SAFE;
    }
    return way_out;
}
static int new_menu(int by_buttons, int messages_only, int *px, int *py)
{   // A message with a green check and little else: the pointer goes to the check. Another menu with a red cross: to its first entry,
    // unless the player points with the stick. A question that can also be refused might delete something, so there the pointer goes
    // to the refusal, and pressing A once too often does no harm; only saving and playing (TARGET_SAFE) are chosen for the player.
    static uint32_t seen, answered;
    static int x, y, had;
    int n = menu_targets(targets, 512), at = -1, cross = -1, safe = -1;
    for (int i = 0; i < n; i++) {
        if (targets[i].kind == TARGET_ACCEPT && at < 0) at = i;
        if (targets[i].kind == TARGET_BACK && cross < 0) cross = i;
        if (targets[i].kind == TARGET_SAFE && safe < 0) safe = i;
    }
    int message = -1, refusal = -1;                 // the game's own message window, also with the buttons of a stage around it
    for (int i = 0; i < n; i++) if (number(targets[i].window) == 0xfffffff1) { message = i; break; }
    for (int i = 0; i < n && message >= 0; i++) if (targets[i].kind == TARGET_BACK && up(targets[i].window) == up(targets[message].window)) refusal = i;
    int question = message >= 0 || (n <= 3 && (at >= 0 || safe >= 0));
    if (message >= 0) { at = message; cross = refusal; if (targets[message].kind != TARGET_SAFE) safe = -1; }
    if (question) at = safe >= 0 ? safe : cross >= 0 ? cross : at;
    else at = cross;
    if (at < 0 || (messages_only && message < 0)) { seen = answered = 0; return 0; }
    const Target *t = &targets[at];
    int still = seen == t->window && x == t->x && y == t->y && (had == n || message >= 0);        // it has stopped moving
    seen = t->window; x = t->x; y = t->y; had = n;
    if (!still || answered == seen) return 0;
    answered = seen;
    if (!question) {
        const Target *first = NULL;
        uint32_t menu = up(seen);
        if (!by_buttons) return 0;
        for (int level = 0; level < 3 && menu && !first; level++, menu = up(menu)) for (int i = 0; i < n; i++) {
            uint32_t w = targets[i].window;
            int entry = targets[i].r - targets[i].l > 3 * (targets[i].b - targets[i].t);        // "Resume Game" counts as a way back too
            if (w == seen || targets[i].kind == TARGET_DELETE || (targets[i].kind != TARGET_OTHER && !entry)) continue;
            for (int k = 0; k < 12 && w && w != menu; k++) w = up(w);
            if (w && w == menu && (!first || targets[i].y < first->y - 8 || (targets[i].y < first->y + 8 && targets[i].x < first->x))) first = &targets[i];
        }
        if (!first) return 0;
        t = first;
    }
    *px = t->x; *py = t->y;
    return 1;
}

static uint8_t held[256];                           // keys this file holds down
static void key(int vk, int on) { if (vk && held[vk] != on) { held[vk] = on; in_key(vk, on); } }

void in_poll(const InPad *p, uint64_t now)
{
    static uint64_t clicked_at, both_since, last, full_since, repeat_at, wheel_at, asked_at;
    static uint64_t step_at, looked_at, nudge_at, settle_at, busy_at;
    static uint32_t was, mode = 1;
    static int leaving, jump, jump_x, jump_y, by_buttons;
    static int last_named;
    static float fx, fy;                    // movement smaller than a pixel, kept for later
    static int tap, tx, ty, open, drag, drag_x, drag_y, steer, steer_x, steer_y, click_x, click_y, repeat_vk, old_buttons, stage, layout, plain, paused;
    float dt = !last ? 0 : now - last < 50000000 ? (now - last) * 1e-9f : 0.05f;
    int px, py, buttons = 0, turn = 0, swap = 0, wheel = 0;
    uint8_t want[256] = {0};
    last = now;

    // which layout: by the stage; minus changes to the pointer layout and back
    if (now >= asked_at) {
        uint32_t m = game_mode();
        asked_at = now + 200000000;
        if (m != mode) { logf_("input: the game is in mode %x", m); mode = m; stage = layout_for(m); plain = 0; layout = -1; }
        open = stage != POINTER && menu_open();
    }
    paused = stage != POINTER && stage != STRATEGY && (open || game_paused());
    uint32_t pressed = p->buttons & ~was;
    if (pressed & PAD_MINUS && stage != POINTER) plain = !plain;
    if (pressed & PAD_LSTICK) fps_shown = !fps_shown;
    if (layout < 0 || (pressed & PAD_MINUS && stage != POINTER)) {
        char t[64];
        snprintf(t, sizeof t, "CONTROLS: %s", names[plain ? POINTER : stage]);
        if (last_named != stage || layout >= 0) tell(t, now);
        last_named = stage;
    }
    layout = plain || paused ? POINTER : stage;     // while the game stands still there is only something to click on

    // menus and dialogs: the directional buttons go from one thing to the next, B presses the red cross if there is one
    int choosing = layout == POINTER || (stage == STRATEGY && (open || game_paused()));
    if (choosing && !click.step && !p->touch) {
        static const struct { uint32_t button; int8_t x, y; } ways[4] = {{PAD_UP, 0, -1}, {PAD_DOWN, 0, 1}, {PAD_LEFT, -1, 0}, {PAD_RIGHT, 1, 0}};
        in_cursor(&jump_x, &jump_y);
        for (int i = 0; i < 4 && !jump && !click.step; i++) {
            if (!(p->buttons & ways[i].button) || (!(pressed & ways[i].button) && now < step_at)) continue;
            step_at = now + (pressed & ways[i].button ? 400000000 : 140000000);
            jump = go(ways[i].x, ways[i].y, &jump_x, &jump_y);
        }
        if (scroll) settle_at = now + 250000000;
        if (settle_at && now >= settle_at && !jump && !click.step) {        // the list has moved: to whatever is nearest now
            int i = menu_next(targets, menu_targets(targets, 512), jump_x, jump_y, 0, 0);
            if (i >= 0) { jump = 1; jump_x = targets[i].x; jump_y = targets[i].y; }
            settle_at = 0;
        }
        if (pressed & PAD_B && !click.step && go_back(jump_x, jump_y)) leaving = 1;
        if (!jump && !click.step && now >= looked_at) { looked_at = now + 200000000; jump = new_menu(by_buttons, 0, &jump_x, &jump_y); }
    }
    // in a stage only the game's messages, and not while the player is busy
    if (p->buttons || p->touch || p->lx * p->lx + p->ly * p->ly > 0.04f || p->rx * p->rx + p->ry * p->ry > 0.04f) busy_at = now;
    if (!choosing && !click.step && !jump && now - busy_at > 1000000000 && now >= looked_at) { looked_at = now + 200000000; jump = new_menu(0, 1, &jump_x, &jump_y); }
    if (!(p->buttons & PAD_B)) leaving = 0;

    // buttons
    for (int i = 0; i < 14; i++) {
        int act = layouts[layout].button[i];
        if ((leaving && pads[i] == PAD_B) || (choosing && pads[i] & (PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT))) continue;
        if (!act || !(p->buttons & pads[i])) continue;
        if (act == LEFT) buttons |= IN_LEFT;
        else if (act == RIGHT) buttons |= IN_RIGHT;
        else if (act == IN) turn++;
        else if (act == OUT) turn--;
        else if (act == SWAP) swap = 1;
        else {
            want[act] = 1;
            if (pressed & pads[i] && act != 16 && act != 17) { repeat_vk = act; repeat_at = now + 500000000; }
        }
    }
    if (layout == POINTER && p->buttons & PAD_MINUS) want[18] = 1;                      // nothing to change there, so it is the Alt key
    if (layout == STRATEGY && (p->buttons & (PAD_L | PAD_R)) == (PAD_L | PAD_R)) {      // both together: Delete, after a moment
        if (!both_since) both_since = now;
        want[188] = want[190] = 0;
        if (now - both_since > 600000000) want[46] = 1;
    } else both_since = 0;
    was = p->buttons;

    // sticks
    float move_x = 0, move_y = 0, turn_x = 0, turn_y = 0, steer_to_x = 0, steer_to_y = 0;       // direction * how far
    int pointing = 0;
    for (int i = 0; i < 2; i++) {
        float x = i ? p->rx : p->lx, y = i ? p->ry : p->ly, m = stick(&x, &y);
        int act = i ? layouts[layout].right : layouts[layout].left;
        if (i && swap) act = act == STICK_POINTER ? STICK_CAMERA : STICK_POINTER;
        if (!m) continue;
        if (act == STICK_POINTER) {                 // fine control near the centre, and faster still when the stick stays at its limit
            pointing = 1;
            if (m < 0.95f || !full_since) full_since = now;
            float limit = (now - full_since) * 1e-9f, speed = m * m * (700 + 1100 * (limit > 0.7f ? 1 : limit / 0.7f));
            move_x = x * speed; move_y = y * speed;
        } else if (act == STICK_CAMERA) { turn_x = x * m; turn_y = y * m; }
        else if (act == STICK_STEER) { steer_to_x = x * (90 + 230 * m); steer_to_y = y * (90 + 230 * m); }
        else if (act == STICK_KEYS) {
            if (y > 0.38f) want['W'] = 1;
            if (y < -0.38f) want['S'] = 1;
            if (x < -0.38f) want['A'] = 1;
            if (x > 0.38f) want['D'] = 1;
        }
    }
    if (!pointing) full_since = 0;
    if (pointing || p->touch) by_buttons = 0;
    else if (pressed & (PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT | PAD_PLUS)) by_buttons = 1;
    if (layout != CELL || pointing || p->touch || buttons) hidden = 0;
    if (steer_to_x || steer_to_y) hidden = 1;
    for (int vk = 3; vk < 256; vk++) key(vk, want[vk]);
    if (repeat_vk && !want[repeat_vk]) repeat_vk = 0;
    if (repeat_vk && now >= repeat_at) { in_key(repeat_vk, 1); repeat_at = now + 50000000; }

    // pointer
    in_cursor(&px, &py);                    // read every time, because the game moves the cursor too
    fx += move_x * dt; fy -= move_y * dt;

    // camera: hold the middle button and pull; at the edge of the screen let go, return to the middle and pull again
    if (turn_x || turn_y) {
        int edge = px <= 0 || py <= 0 || px >= W - 1 || py >= H - 1;
        if (!drag) { drag = 1; drag_x = px; drag_y = py; }
        if (edge) in_mouse(px = W / 2, py = H / 2, old_buttons & ~IN_MIDDLE, 0);
        in_mouse(px, py, (old_buttons & ~IN_MIDDLE) | IN_MIDDLE, 0);        // the button goes down before the pointer moves
        buttons |= IN_MIDDLE;
        fx += turn_x * 600 * dt; fy -= turn_y * 600 * dt;
    } else if (drag) { drag = 0; in_mouse(px, py, old_buttons & ~IN_MIDDLE, 0); px = drag_x; py = drag_y; }

    // steering: the creature follows the pointer while the left button is down
    if ((steer_to_x || steer_to_y) && !drag) {
        if (!steer) { steer = 1; steer_x = px; steer_y = py; }
        px = W / 2 + steer_to_x; py = H / 2 - steer_to_y;
        fx = fy = 0;
        if (steer++ > 1) buttons |= IN_LEFT;        // again one step later, so that the press lands on the right place
    } else if (steer) { steer = 0; in_mouse(px, py, old_buttons & ~IN_LEFT, 0); px = steer_x; py = steer_y; }

    // finger: the pointer arrives one step before the button goes down, so the game sees what is under it first
    if (p->touch && !tap) { px = p->tx; py = p->ty; fx = fy = 0; tap = 1; }
    else if (p->touch) { fx += p->tx - tx; fy += p->ty - ty; }
    tx = p->tx; ty = p->ty;
    if (tap == 3 && !p->touch) tap = 0;
    else if (tap && tap < 3) tap++;
    if (tap == 3) buttons |= IN_LEFT;

    // the main menu misses a star when the pointer goes straight there from another one, until it moves again
    if (nudge_at && now >= nudge_at) { nudge_at = 0; fx += 1; }
    if (jump) { jump = 0; hidden = 0; nudge_at = now + 100000000; px = jump_x; py = jump_y; fx = fy = 0; }
    if (click.step) {                               // there, down, up, back; two steps each, so that the game sees every one
        int s = click.step++;
        px = s < 7 ? click.x : click.back_x; py = s < 7 ? click.y : click.back_y;
        fx = fy = 0;
        buttons = s >= 3 && s < 5 ? IN_LEFT : 0;
        if (s >= 8) click.step = 0;
    }

    int dx = fx, dy = fy, cx, cy;
    fx -= dx; fy -= dy;
    if (!turn) wheel_at = 0;
    else if (now >= wheel_at) { wheel = turn > 0 ? 1 : -1; wheel_at = now + 80000000; }
    if (scroll) { wheel = scroll; scroll = 0; }
    in_cursor(&cx, &cy);
    if (px + dx != cx || py + dy != cy || buttons != old_buttons || wheel) in_mouse(px + dx, py + dy, buttons, wheel);
    // letting go of a text field asks for the on-screen keyboard, once the game has had time to give it the keyboard
    if (old_buttons & ~buttons & IN_LEFT && !steer) { clicked_at = now; click_x = px + dx; click_y = py + dy; }
    if (clicked_at && now - clicked_at > 200000000) {
        uint32_t f = text_field();
        clicked_at = 0;
        if (f && inside(f, click_x, click_y)) __atomic_store_n(&wanted, f, __ATOMIC_RELEASE);
    }
    old_buttons = buttons;
}
