// Entry points of the OpenGL functions: an svc in the PC emulator, a jump through a loaded pointer on the Switch and the PC.
#include "gl.h"
#include <stddef.h>

#ifdef EMU
#define X(name, sig) __asm__(".pushsection .text\n.global " #name "\n.type " #name ", %function\n" #name ":\n mov x8, #100\n adr x9, 1f\n svc #0\n ret\n1: .asciz \"" #name " " sig "\"\n.balign 4\n.popsection\n");
GL_FUNCTIONS(X)
#elif defined(_WIN32)
#define X(name, sig) __asm__(".text\n.globl " #name "\n" #name ":\n jmp *gl_table_" #name "(%rip)\n"); void *gl_table_##name;
GL_FUNCTIONS(X)
#undef X
#define X(name, sig) if (!(gl_table_##name = get(#name))) return #name;
const char *gl_load(void *(*get)(const char *)) { GL_FUNCTIONS(X) return NULL; }
#else
#include <EGL/egl.h>
#define X(name, sig) __asm__(".pushsection .text\n.global " #name "\n.type " #name ", %function\n" #name ":\n adrp x16, gl_table_" #name "\n ldr x16, [x16, :lo12:gl_table_" #name "]\n br x16\n.popsection\n"); void *gl_table_##name;
GL_FUNCTIONS(X)
#undef X
#define X(name, sig) if (!(gl_table_##name = (void *)eglGetProcAddress(#name))) return #name;
const char *gl_load(void) { GL_FUNCTIONS(X) return NULL; }
#endif
