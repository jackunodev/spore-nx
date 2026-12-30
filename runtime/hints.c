// The Control Settings page: which parts of the controller to light up for the row under the pointer, and what to write below.
// The game's own code (0x600370) chooses for a mouse and a keyboard. tools/pad_picture.py makes the picture windows this uses.
#include "input.h"
#include "runtime.h"

enum { PAD = 1, A = 1 << 4, B = 1 << 5, TRIGGERS = 1 << 6, RIGHT_STICK = 1 << 7, LEFT_STICK = 1 << 8, R = 1 << 9, TEXT = 1 << 10, L = 1 << 11 };  // bit n: window 0x67a0ab3 + n
typedef struct { uint32_t parts, text; } Row;
static Row row_for(int stage, int row)
{
    int right = stage == IN_SPACE;                  // which stick moves the pointer
    switch (row) {
    case 0: return (Row){LEFT_STICK, 0x90a50aa};                                            // move
    case 1: return (Row){TRIGGERS, 0x90a50a6};                                              // zoom, altitude
    case 2: return (Row){RIGHT_STICK, 0x90a50ab};                                           // camera of the creature
    case 3: return (Row){A, 0x90a50a2};                                                     // select
    case 4: return (Row){A | LEFT_STICK, 0x90a50b2};                                        // a rectangle
    case 5: return (Row){B, 0x90a50a4};                                                     // directions
    case 6: return (Row){RIGHT_STICK, 0x90a50ab};                                           // move the camera over the land
    case 7: return (Row){L | R, 0x90a50b0};                                                 // rotate it
    case 8: return (Row){A | (right ? RIGHT_STICK : LEFT_STICK), right ? 0x90a50b3 : 0x90a50b2};     // a tool
    case 9: return (Row){LEFT_STICK, 0x90a50aa};                                            // the spaceship
    case 10: return (Row){L | RIGHT_STICK, 0x90a50b1};                                      // its camera
    }
    return (Row){0, 0};
}
static uint32_t method(Cpu *c, uint32_t object, int offset, unsigned n, uint32_t a, uint32_t b)
{
    c->ecx = object;
    return rt_callback(c, rd32(c->mem, rd32(c->mem, object) + offset), n, a, b);
}
void __real_f_00600370(Cpu *c);
void __wrap_f_00600370(Cpu *c)                      // int handle(window, message), this in ecx
{
    uint32_t self = c->ecx, m = ARG(1), over = rd32(c->mem, m + 8) == 10 && rd32(c->mem, m + 12) == 1 ? rd32(c->mem, m + 24) : 0;
    __real_f_00600370(c);
    if (!over) return;
    uint32_t result = c->eax, esp = c->esp, row = method(c, over, 0x1c, 0, 0, 0) - 0x67a0a6d;
    if (row <= 10) {
        Row r = row_for(in_stage(), row);
        for (int i = 0; i < 12; i++) {
            c->ecx = self + 8;
            uint32_t w = rt_callback(c, 0x810600, 2, 0x67a0ab3 + i, 1);
            if (!w) continue;
            if (1 << i != TEXT) { method(c, w, 0x7c, 2, 1, (r.parts | PAD) >> i & 1); continue; }
            c->esp = esp - 64;                      // room for the game's string object
            uint32_t s = c->esp;
            c->ecx = s;
            rt_callback(c, 0x6b5700, 3, 0xad7b2086, r.text, 0);
            c->ecx = s;
            uint32_t text = rt_callback(c, 0x6b5550, 0);
            method(c, w, 0x80, 1, text, 0);
            method(c, w, 0x7c, 2, 1, 1);
            c->ecx = s;
            rt_callback(c, 0x6b51d0, 0);
            c->esp = esp;
        }
    }
    c->eax = result;
}
