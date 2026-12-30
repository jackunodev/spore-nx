// What can be chosen on the screen now: reads the window tree of UTFWin, the game's interface library, for input.c.
// The game thread changes the tree meanwhile, so every address is checked and a wrong answer only lasts until the next look.
#include "input.h"
#include "runtime.h"
#include <stdlib.h>
#include <string.h>

// a window: next +8, parent +0x38, children +0x3c, control number +0x80, rectangle in the parent +0x88, flags +0x2c
enum { VISIBLE = 1, ENABLED = 2, UNTOUCHABLE = 0x10, MOST = 4096 };
typedef struct { uint32_t window, class, id, in, flags; float l, t, r, b, top, bottom; } Node;     // in: the parent's control number; top, bottom: what a list's frame leaves visible
static Node nodes[MOST];                            // the frontmost first
static int count, visits;

static int bad(uint32_t p) { return p < 0x10000 || p > g_mem_size - 0x300 || p & 3; }
static void walk(uint32_t p, uint32_t in, float x, float y, float top, float bottom, int depth)
{
    float a[4];
    uint32_t flags;
    if (bad(p) || depth > 40 || !((flags = rd32(g_mem, p + 0x2c)) & VISIBLE)) return;
    memcpy(a, g_mem + p + 0x88, 16);
    if (rd32(g_mem, p + 0x80) == 0x4ab5e50) { if (y + a[1] > top) top = y + a[1]; if (y + a[3] < bottom) bottom = y + a[3]; }     // frame of a list
    uint32_t end = p + 0x3c, n = rd32(g_mem, end);
    while (n != end && !bad(n) && visits++ < 4 * MOST) { walk(n - 8, rd32(g_mem, p + 0x80), x + a[0], y + a[1], top, bottom, depth + 1); n = rd32(g_mem, n); }
    if (count < MOST) nodes[count++] = (Node){p, rd32(g_mem, p), rd32(g_mem, p + 0x80), in, flags, x + a[0], y + a[1], x + a[2], y + a[3], top, bottom};
}
static int says(uint32_t w, const char *s)          // the text on a button
{
    uint32_t a = rd32(g_mem, w + 0xb0), b = rd32(g_mem, w + 0xb4), n = strlen(s);
    if (bad(a & ~3) || b - a != 2 * n) return 0;
    for (uint32_t i = 0; i < n; i++) if (g_mem[a + 2 * i] != (uint8_t)s[i] || g_mem[a + 2 * i + 1]) return 0;
    return 1;
}
static int kind_of(const Node *n)
{
    // red crosses and green checks of all the game's layouts, except the cross that leaves an editor (0x90439d7c)
    static const uint32_t back[] = {0x43c8fd8, 0x44dcbc8, 0x47e8350, 0x49ce668, 0x4acfcaf, 0x5419878, 0x595e0a8, 0x62d88e9, 0x6709a13, 0x695e0a8, 0x743bc38, 0x7a27050, 0x7bfb76e, 0x74174c59, 0xfffffff0, 0xfffffff2};
    static const uint32_t accept[] = {0xad0e52, 0x43b7a18, 0x445c99d, 0x446e560, 0x44782a8, 0x47e8330, 0x49ce660, 0x58a3350, 0x5937900, 0x5d011f8, 0x61c282e, 0x6383360, 0x674c4d0, 0x7d4de46, 0x1036a039, 0xbbbb1001, 0xfffffff1};
    if (!(n->flags & ENABLED)) return 0;
    if (n->id - 0x67a0a6d <= 10) return TARGET_OTHER;                   // rows of the Control Settings page
    switch (n->class) {
    case 0x1441da0:                                                     // WinButton
        if (n->in == 0x643e520) return 0;                               // strip "..." below the card under the pointer: it would be in the way
        if (n->id == 0x5933fe1) return TARGET_PREVIOUS;                 // yellow arrow in the steps before a game starts
        if (n->id == 0x3c4925e) return TARGET_DELETE;                   // dustbin of a saved game
        if (n->id == 0x375408c || says(n->window, "Save")) return TARGET_SAFE;     // its "play"
        if (n->id == 0x7bfcff8) return TARGET_RETURN;                   // blue arrow in the wheels
        for (unsigned i = 0; i < sizeof back / 4; i++) if (n->id == back[i]) return TARGET_BACK;
        for (unsigned i = 0; i < sizeof accept / 4; i++) if (n->id == accept[i]) return TARGET_ACCEPT;
        for (int i = 0; i < 4; i++) if (says(n->window, (const char *[]){"Cancel", "No", "Back", "Close"}[i])) return TARGET_BACK;
        for (int i = 0; i < 4; i++) if (says(n->window, (const char *[]){"OK", "Ok", "Yes", "Continue"}[i])) return TARGET_ACCEPT;
        return TARGET_OTHER;
    case 0x14464b8: case 0x141a1a8: return TARGET_OTHER;                // text field, list to open
    case 0x14416a4:                                                     // pictures that take clicks
        if (n->flags & UNTOUCHABLE) return 0;
        if (n->id == 0x674aa70) return TARGET_OTHER;                    // card in the Sporepedia
        if (n->in == 0x12df7465 && n->id == 0) return TARGET_OTHER;     // part in an editor
        if (n->in == 0xf3c839e5) return TARGET_OTHER;                   // row at the left of the Sporepedia
        return 0;
    case 0x1445b08: return TARGET_SPINNER;
    case 0x1445610: return TARGET_SLIDER;
    }
    return 0;
}
static int on_top(int node, float x, float y)       // nothing in front of it takes the click
{
    for (int i = 0; i < node; i++) if (!(nodes[i].flags & UNTOUCHABLE) && x >= nodes[i].l && x < nodes[i].r && y >= nodes[i].t && y < nodes[i].b && y >= nodes[i].top && y < nodes[i].bottom) return 0;
    return y >= nodes[node].top && y < nodes[node].bottom && x >= 2 && y >= 2 && x < 1278 && y < 718;
}
// The main menu's stars are part of the picture. Each, saved games included, has a window (0x2e5a4a8) at its place, but after a visit
// to a saved game these are wrong, because the view was still moving. The view is always the same, so they are right when the six
// stars of new games are where they belong; the last right ones are kept.
static int stars[64][2] = {{416, 251}, {797, 185}, {883, 193}, {273, 357}, {995, 343}, {623, 503}}, star_count = 6;
static void look_at_stars(void)
{
    static const int known[6][2] = {{416, 251}, {797, 185}, {883, 193}, {273, 357}, {995, 343}, {623, 503}};
    int found[64][2], n = 0, right = 0;
    for (int i = 0; i < count && n < 64; i++) {
        int x = (nodes[i].l + nodes[i].r) / 2, y = (nodes[i].t + nodes[i].b) / 2;
        if (nodes[i].id != 0x2e5a4a8 || (nodes[i].l == 0 && nodes[i].t == 0)) continue;            // at 0, 0: not in use
        if (x < 2 || y < 2 || x >= 1278 || y >= 718) return;
        for (int k = 0; k < 6; k++) right += abs(x - known[k][0]) < 5 && abs(y - known[k][1]) < 5;
        found[n][0] = x; found[n++][1] = y;
    }
    if (right < 6) return;
    memcpy(stars, found, sizeof found);
    star_count = n;
}
int menu_targets(Target *out, int most)
{
    uint32_t manager = g_mem ? rd32(g_mem, 0x15fdc44) : 0;
    int n = 0;
    count = visits = 0;
    if (bad(manager)) return 0;
    walk(rd32(g_mem, manager + 4), 0, 0, 0, 0, 720, 0);
    for (int i = 0; i < count && n < most; i++) {
        const Node *w = &nodes[i];
        int kind = kind_of(w);
        float width = w->r - w->l, height = w->b - w->t;
        if (!kind || !(width >= 4 && height >= 4 && width < 1280 && height < 720)) continue;
        if (kind == TARGET_SPINNER) {               // an arrow in each half
            for (int k = 0; k < 2 && n < most; k++) {
                float y = w->t + height * (k ? 0.75f : 0.25f), x = (w->l + w->r) / 2;
                if (on_top(i, x, y)) out[n++] = (Target){TARGET_OTHER, w->window, x, y, w->l, w->t + k * height / 2, w->r, w->t + (k + 1) * height / 2};
            }
            continue;
        }
        static const float at[5][2] = {{0.5f, 0.5f}, {0.25f, 0.5f}, {0.1f, 0.5f}, {0.75f, 0.5f}, {0.5f, 0.75f}};
        for (int k = 0; k < 5; k++) {
            float x = w->l + width * at[k][0], y = w->t + height * at[k][1];
            if (!on_top(i, x, y)) continue;
            out[n++] = (Target){kind, w->window, x, y, w->l, w->t, w->r, w->b};
            break;
        }
    }
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) {           // a small arrow inside a heading does the same as the heading
        const Target *a = &out[i], *b = &out[j];
        if (i == j || a->kind != TARGET_OTHER || b->kind != TARGET_OTHER || a->l < b->l - 2 || a->t < b->t - 2 || a->r > b->r + 2 || a->b > b->b + 2) continue;
        if ((a->r - a->l) * (a->b - a->t) * 4 > (b->r - b->l) * (b->b - b->t)) continue;
        memmove(&out[i], &out[i + 1], (--n - i) * sizeof *out);
        i--;
        break;
    }
    look_at_stars();                                // they count while the main menu's "Play" is chosen
    for (int i = 0; i < count; i++) {
        const Node *w = &nodes[i];
        if (w->id != 0x61dd69b || w->class != 0x1441da0 || !(rd32(g_mem, w->window + 0xac) & 4) || !on_top(i, w->l + 40, (w->t + w->b) / 2)) continue;
        for (int k = 0; k < star_count && n < most; k++) {
            float x = stars[k][0], y = stars[k][1];
            out[n++] = (Target){TARGET_OTHER, 0, x, y, x - 20, y - 20, x + 20, y + 20};
        }
        break;
    }
    return n;
}
int menu_next(const Target *t, int n, int x, int y, int dx, int dy)     // the nearest one in a direction, or -1
{
    float l = x, r = x, u = y, d = y, best = 1e9f;
    int found = -1, from = -1;
    for (int i = 0; i < n; i++) if (x >= t[i].l && x < t[i].r && y >= t[i].t && y < t[i].b) { from = i; l = t[i].l; r = t[i].r; u = t[i].t; d = t[i].b; break; }
    for (int i = 0; i < n; i++) {
        const Target *k = &t[i];
        if (i == from) continue;
        float ahead = dx ? dx * ((k->l + k->r) - (l + r)) / 2 : dy * ((k->t + k->b) - (u + d)) / 2;             // between the middles
        float gap = dx > 0 ? k->l - r : dx < 0 ? l - k->r : dy > 0 ? k->t - d : u - k->b;
        float beside = dx ? (k->t > d ? k->t - d : u > k->b ? u - k->b : 0) : (k->l > r ? k->l - r : l > k->r ? l - k->r : 0);
        float off = dx ? (k->t + k->b) - (u + d) : (k->l + k->r) - (l + r);
        if (ahead < 4 || (gap < 0 && beside > 0)) continue;
        if (gap < 0) gap = 0;
        float cost = gap + ahead * 0.1f + beside * 3 + (dy && beside > 0 ? 40 : 0) + (off < 0 ? -off : off) * (dx ? 0.3f : 0.05f);
        if (cost < best) { best = cost; found = i; }
    }
    if (found < 0 && from < 0) {                    // lost: to the nearest one, whatever the direction
        for (int i = 0; i < n; i++) {
            float w = t[i].x - x, h = t[i].y - y, far = w * w + h * h;
            if (far < best) { best = far; found = i; }
        }
    }
    return found;
}
uint32_t menu_list(const Target *t, int dy)         // the scrolling list it is in, if that can move further up (-1) or down (1); any list for 0
{
    uint32_t w = t->window;
    for (int i = 0; i < 16 && !bad(w); i++, w = rd32(g_mem, w + 0x38)) {
        uint32_t frame = rd32(g_mem, w + 0x38);
        float a[4], b[4];
        if (rd32(g_mem, w + 0x80) != 0x580a910 || bad(frame)) continue;
        memcpy(a, g_mem + w + 0x88, 16);
        memcpy(b, g_mem + frame + 0x88, 16);
        return !dy || (dy < 0 ? a[1] < -1 : a[3] > b[3] - b[1] + 1) ? w : 0;
    }
    return 0;
}
int menu_slide(const Target *t, int dx, int dy, int *x, int *y)         // where to click to move a slider by a quarter; 0 at its end, -1 for the other axis
{
    int32_t value = rd32(g_mem, t->window + 0x214), low = rd32(g_mem, t->window + 0x218), high = rd32(g_mem, t->window + 0x21c), upright = rd32(g_mem, t->window + 0x220) == 2;
    int way = upright ? -dy : dx;
    float knob;
    memcpy(&knob, g_mem + t->window + (upright ? 0x244 : 0x240), 4);
    float room = (upright ? t->b - t->t : t->r - t->l) - knob;
    if (!way || high <= low || !(knob > 0) || room < 8) return -1;
    float was = (float)(value - low) / (high - low);
    if (way > 0 ? was > 0.99f : was < 0.01f) return 0;
    for (int i = 0; i <= 4; i++) {
        float to = way > 0 ? i / 4.f : 1 - i / 4.f, by = (to - was) * way;
        if (by <= 0.01f || (by * room <= knob / 2 + 1 && i < 4)) continue;      // a click on the knob itself moves nothing
        *x = upright ? (t->l + t->r) / 2 : t->l + knob / 2 + to * room;
        *y = upright ? t->t + knob / 2 + (1 - to) * room : (t->t + t->b) / 2;
        return 1;
    }
    return 0;
}
