// Files on the Switch (files_nx.c), what host_nx.c needs of them.
#pragma once
#include <stdint.h>
typedef struct { uint32_t requests; uint64_t read, written; } NxFileCounts;     // sent to the card
extern NxFileCounts nx_files;
void nx_files_flush(int all);       // writes what has been collected for half a second, or everything; call it now and then
