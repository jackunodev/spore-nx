// Controller and touch screen as the mouse and keyboard the game expects. The platform reports what is pressed,
// input.c passes it on through in_mouse and in_key (user.c). Nothing here depends on the machine.
#pragma once
#include <stdint.h>

enum { PAD_A = 1, PAD_B = 2, PAD_X = 4, PAD_Y = 8, PAD_L = 16, PAD_R = 32, PAD_ZL = 64, PAD_ZR = 128, PAD_PLUS = 256, PAD_MINUS = 512,
       PAD_UP = 1024, PAD_DOWN = 2048, PAD_LEFT = 4096, PAD_RIGHT = 8192, PAD_LSTICK = 16384, PAD_RSTICK = 32768 };
typedef struct {
    uint32_t buttons;
    float lx, ly, rx, ry;           // sticks, -1 to 1, up is positive
    int touch, tx, ty;              // finger on the screen, 1280x720
} InPad;
void in_poll(const InPad *p, uint64_t now_ns);      // about 60 times a second, always from the same thread
int in_note(char out[64], uint64_t now_ns);         // text to show for a moment, 0 without one
int in_fps(void);                                   // whether to show the number of pictures per second
void in_fps_option(int on);                         // the setting in the game's menu; pressing the left stick changes it until then
enum { IN_POINTER, IN_CELL, IN_CREATURE, IN_ADVENTURE, IN_STRATEGY, IN_SPACE };
int in_stage(void);                                 // which of these layouts belongs to the game's stage
int in_steering(void);                              // the pointer is only a means to swim now, so it is not shown
// Things on the screen to choose with the directional buttons (menu.c): the place to click and the rectangle.
enum { TARGET_OTHER = 1, TARGET_BACK, TARGET_ACCEPT, TARGET_SLIDER, TARGET_SPINNER, TARGET_PREVIOUS, TARGET_RETURN, TARGET_SAFE, TARGET_DELETE };
typedef struct { int kind; uint32_t window; int x, y; float l, t, r, b; } Target;
int menu_targets(Target *out, int most);
int menu_next(const Target *t, int n, int x, int y, int dx, int dy);
int menu_slide(const Target *t, int dx, int dy, int *x, int *y);
uint32_t menu_list(const Target *t, int dy);
// A text field was clicked. Returns 1 once, with the text in it (UTF-8) and how many characters fit; in_text puts a new text there.
int in_wants_text(char *text, int size, int *longest);
void in_text(const char *utf8);
