// Random file operations on files_nx.c from several threads, compared with plain arrays. See tools/filetest.sh.
#include "runtime.h"
#include "files_nx.h"
#include "switch.h"
#include <stdarg.h>
#include <stdio.h>
#include <windows.h>
#undef CreateFile
pthread_mutex_t mock_make = PTHREAD_MUTEX_INITIALIZER;
extern FsFileSystem *sd;
static int bad;
#define FAIL(...) do { printf("FAIL " __VA_ARGS__); printf("\n"); if (++bad > 20) exit(1); } while (0)
void logf_(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); printf("\n"); bad++; }
uint64_t host_ticks_ns(void) { return GetTickCount64() * 1000000ull; }

typedef struct { char path[FS_MAX_PATH]; uint8_t *data; s64 size, room; int readers, writers, used; } Node;
static Node nodes[64];
static pthread_mutex_t card = PTHREAD_MUTEX_INITIALIZER;
#define IN pthread_mutex_lock(&card)
#define OUT(r) do { Result r_ = (r); pthread_mutex_unlock(&card); return r_; } while (0)
static int node(const char *p) { for (int i = 0; i < 64; i++) if (nodes[i].used && !strcmp(nodes[i].path, p)) return i; return -1; }
static void size_to(Node *n, s64 s) { if (s > n->room) { n->data = realloc(n->data, s * 2); n->room = s * 2; } if (s > n->size) memset(n->data + n->size, 0, s - n->size); n->size = s; }
Result fsFsCreateFile(FsFileSystem *f, const char *p, s64 s, u32 o) { IN; if (node(p) >= 0) OUT(1); for (int i = 0; i < 64; i++) if (!nodes[i].used) { nodes[i].used = 1; nodes[i].size = 0; strcpy(nodes[i].path, p); OUT(0); } OUT(1); }
Result fsFsOpenFile(FsFileSystem *f, const char *p, u32 m, FsFile *o)
{
    IN; int k = node(p); if (k < 0) OUT(0x202);
    if (nodes[k].writers || (m & 2 && nodes[k].readers)) { FAIL("the system would refuse a second handle of %s", p); OUT(0xe02); }
    if (m & 2) nodes[k].writers++; else nodes[k].readers++;
    *o = (FsFile){k, m}; OUT(0);
}
void fsFileClose(FsFile *f) { IN; if (f->mode & 2) nodes[f->node].writers--; else nodes[f->node].readers--; pthread_mutex_unlock(&card); }
Result fsFsDeleteFile(FsFileSystem *f, const char *p) { IN; int k = node(p); if (k < 0) OUT(0x202); if (nodes[k].readers || nodes[k].writers) OUT(1); nodes[k].used = 0; OUT(0); }
Result fsFsRenameFile(FsFileSystem *f, const char *p, const char *q) { IN; int k = node(p); if (k < 0 || node(q) >= 0) OUT(1); strcpy(nodes[k].path, q); OUT(0); }
Result fsFsGetEntryType(FsFileSystem *f, const char *p, FsDirEntryType *t) { IN; *t = FsDirEntryType_File; OUT(node(p) < 0 ? 0x202 : 0); }
Result fsFileGetSize(FsFile *f, s64 *s) { IN; *s = nodes[f->node].size; OUT(0); }
Result fsFileSetSize(FsFile *f, s64 s) { IN; if (!(f->mode & 2)) OUT(1); size_to(&nodes[f->node], s); OUT(0); }
Result fsFileFlush(FsFile *f) { return 0; }
static int aligned(const void *p, u64 n) { return !((uintptr_t)p & 0xfff) && n <= 256 << 10; }
Result fsFileRead(FsFile *f, s64 at, void *b, u64 n, u32 o, u64 *got)
{
    IN; Node *x = &nodes[f->node]; if (!aligned(b, n)) FAIL("unaligned or large read");
    if (at > x->size) OUT(0x2ee002 & 0xffff);
    *got = (s64)n < x->size - at ? (s64)n : x->size - at; memcpy(b, x->data + at, *got); OUT(0);
}
Result fsFileWrite(FsFile *f, s64 at, const void *b, u64 n, u32 o)
{
    IN; Node *x = &nodes[f->node]; if (!aligned(b, n)) FAIL("unaligned or large write");
    if (!(f->mode & 2) || at > x->size) { FAIL("write past the end"); OUT(1); }
    if (at + (s64)n > x->size) size_to(x, at + n);
    memcpy(x->data + at, b, n); OUT(0);
}

enum { MAX = 3 << 20, BIG = 40 << 20 };
static uint8_t *big;
static uint64_t next(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s >> 8; }
static int running = 5;
static void *work(void *arg)
{
    uint64_t s = 0x9e3779b97f4a7c15ull * ((uintptr_t)arg + 1), ops = 0;
    char p[2][40];
    uint8_t *m[2], *t = malloc(MAX);
    s64 size[2] = {0};
    for (int i = 0; i < 2; i++) { sprintf(p[i], "user/t%d_%d", (int)(uintptr_t)arg, i); m[i] = calloc(1, MAX); }
    int shared = host_open("game/big", 0);
    ULONGLONG end = GetTickCount64() + 12000;
    while (GetTickCount64() < end) {
        int k = next(&s) & 1, mode = next(&s) % 5 == 0 ? HF_WRITE | HF_CREATE | HF_TRUNC : HF_WRITE | HF_CREATE;
        int f = host_open(p[k], mode), g = next(&s) % 3 ? -1 : host_open(p[k], 0);           // sometimes a second handle that reads
        if (f < 0) { FAIL("cannot open %s", p[k]); break; }
        if (mode & HF_TRUNC) size[k] = 0;
        s64 at = 0;
        for (int i = next(&s) % 400; i >= 0; i--, ops++) {
            uint64_t what = next(&s) % 100, n = next(&s) % 20 ? next(&s) % 700 : next(&s) % 400000;
            if (next(&s) % 4 == 0) at = size[k] ? next(&s) % (size[k] + (next(&s) % 10 == 0 ? 50000 : 1)) : 0;
            if (at + n > MAX) { at = 0; n = 100; }
            if (what < 45) {
                for (uint64_t j = 0; j < n; j++) t[j] = next(&s);
                if (n && at > size[k]) { memset(m[k] + size[k], 0, at - size[k]); }
                if (host_pwrite(f, t, n, at) != (int64_t)n) FAIL("write");
                memcpy(m[k] + at, t, n); if (n && at + (s64)n > size[k]) size[k] = at + n;
                at += n;
            } else if (what < 85) {
                int64_t r = host_pread(g >= 0 && what & 1 ? g : f, t, n, at), w = at >= size[k] ? 0 : (s64)n < size[k] - at ? (s64)n : size[k] - at;
                if (r != w || memcmp(t, m[k] + at, w)) FAIL("%s read %lld at %lld: got %lld, wanted %lld", p[k], (long long)n, (long long)at, (long long)r, (long long)w);
                at += w;
            } else if (what < 97) {
                s64 a = next(&s) % BIG; if (a + (s64)n > BIG) n = BIG - a;
                if (host_pread(shared, t, n, a) != (int64_t)n || memcmp(t, big + a, n)) FAIL("shared read");
            } else if (what < 98) {
                s64 z = next(&s) % (size[k] + 20000); if (z > MAX) z = MAX;
                if (host_ftruncate(f, z)) FAIL("truncate");
                if (z > size[k]) memset(m[k] + size[k], 0, z - size[k]);
                size[k] = z;
            } else { HostStat st; if (host_stat(p[k], &st) || (s64)st.size != size[k] || host_fsize(f) != size[k]) FAIL("size of %s", p[k]); }
        }
        host_close(f); if (g >= 0) host_close(g);
        IN; char b[80]; sprintf(b, "/switch/sporeport/%s", p[k]); int x = node(b);           // what is really on the card now
        if (x < 0 || nodes[x].size != size[k] || memcmp(nodes[x].data, m[k], size[k])) FAIL("%s differs on the card after closing", p[k]);
        pthread_mutex_unlock(&card);
        if (next(&s) % 6 == 0) { char q[60]; sprintf(q, "%s.new", p[k]); if (host_rename(p[k], q) || host_rename(q, p[k])) FAIL("rename"); }
        if (next(&s) % 12 == 0) { if (host_remove(p[k])) FAIL("remove"); size[k] = 0; }
    }
    host_close(shared);
    __atomic_sub_fetch(&running, 1, __ATOMIC_SEQ_CST);
    return (void *)(uintptr_t)ops;
}
int main(void)
{
    static FsFileSystem fs; sd = &fs;
    big = malloc(BIG); uint64_t s = 77; for (int i = 0; i < BIG; i += 4) *(uint32_t *)(big + i) = next(&s);
    fsFsCreateFile(sd, "/switch/sporeport/game/big", 0, 0); int n = node("/switch/sporeport/game/big"); size_to(&nodes[n], BIG); memcpy(nodes[n].data, big, BIG);
    pthread_t t[5]; uint64_t ops = 0;
    for (int i = 0; i < 5; i++) pthread_create(&t[i], 0, work, (void *)(uintptr_t)i);
    while (__atomic_load_n(&running, __ATOMIC_SEQ_CST)) { nx_files_flush(0); Sleep(100); }
    for (int i = 0; i < 5; i++) { void *r; pthread_join(t[i], &r); ops += (uintptr_t)r; }
    printf("%llu operations, %u requests to the card, %d problems\n", (unsigned long long)ops, nx_files.requests, bad);
    return bad != 0;
}
