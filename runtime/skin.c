// The game paints the skins of creatures in small steps, spread over many pictures, on three render targets. It remembers the
// texture behind each target (+0x60) once, when it makes them. The render-target manager may put another texture there later; the
// game's own code asks it again before drawing to a target, but not before reading from one. On the console the remembered
// texture was seen to be gone after the way from the cell to the creature stage (a crash in SetTexture). So ask before every step.
#include "runtime.h"

void __real_f_005171b0(Cpu *c);
void __wrap_f_005171b0(Cpu *c)                      // a step of a painting job; this in ecx, 4 arguments
{
    static int told;
    uint32_t painter = rd32(c->mem, 0x15d1c20), manager = rd32(c->mem, 0x15fe8cc), targets = painter ? rd32(c->mem, painter + 0xc) : 0;
    if (targets && manager) {
        uint32_t ecx = c->ecx, edx = c->edx, esp = c->esp, texture = rd32(c->mem, rd32(c->mem, manager) + 0x18);
        for (int i = 0; i < 3; i++) {
            uint32_t t = rd32(c->mem, targets + 0x10 + 4 * i);
            if (!t) continue;
            uint32_t page = rd32(c->mem, t + 0x50), old = rd32(c->mem, t + 0x60);
            c->ecx = manager;
            uint32_t now = rt_callback(c, texture, 2, page, rd32(c->mem, t + 0x54));
            if (now == old) continue;
            wr32(c->mem, t + 0x60, now);
            if (told++ < 20) logf_("skin: target %d, page %x: texture %x is now %x", i, page, old, now);
        }
        c->ecx = ecx; c->edx = edx; c->esp = esp;
    }
    __real_f_005171b0(c);
}
