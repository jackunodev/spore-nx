// Linked OpenGL programs kept on disk between runs. All functions but pc_flush belong to the thread that draws.
#pragma once
#include <stddef.h>
#include <stdint.h>
uint64_t pc_hash(uint64_t h, const void *p, size_t n);      // start with any number and pass the result on
unsigned pc_load(uint64_t key);                             // a linked program, or 0
void pc_save(uint64_t key, unsigned program);               // the file is written by host_background's thread if there is one
void pc_flush(void);                                        // writes what pc_save collected
void host_background(void (*fn)(void)) __attribute__((weak));       // host: call fn about twice a second and before the end
