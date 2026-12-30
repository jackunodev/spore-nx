// Files on the Switch. "game/..." and "user/..." live under the program's folder. Needs -D__SWITCH__ and libnx; tools/filetest.sh
// checks this file on the PC with a stand-in for the card.
//
// The system only ever sees small aligned native buffers: handing it pieces of the big guest block has frozen the console in
// another port. A request to the card costs far more than the bytes, and the game reads and writes in tiny pieces all over its
// packages. So reads go through a cache of 32 KB pages shared by all files, reading on fetches more and more at once, and writes
// that follow each other are collected (nx_files_flush sends them after a second at the latest).
// The system allows one writer and no readers beside it, so all handles of the same file share one system handle.
#ifdef __SWITCH__
#include "runtime.h"
#include "files_nx.h"
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <switch.h>

#define HOME "/switch/sporeport/"
enum { BUFFER = 256 << 10, PAGE = 32 << 10, WAYS = 8, SETS = 256, PATH_SIZE = 1100, FILES = 512 };   // FS_MAX_PATH bytes are always sent, so shorter arrays will not do
FsFileSystem *sd;
NxFileCounts nx_files;
typedef struct {
    char path[FS_MAX_PATH];
    FsFile f;
    Mutex lock;
    uint32_t id;                                    // never used again, so pages of a closed file cannot be mistaken
    int refs, writable, written;
    s64 size;                                       // with the collected writes
    s64 next; u64 ahead;                            // where reading on would continue, and how much to fetch then
    uint8_t *collected; s64 col_at, col_n; u64 col_time;
} File;
static File *files[FILES];
static Mutex files_lock;                            // taken before the lock of a file; that before the ones below
static Mutex transfer_lock, cache_lock;
static uint8_t transfer[BUFFER] __attribute__((aligned(0x1000)));

typedef struct { uint32_t file, page, n; uint32_t used; } Page;       // n: bytes that were in the file; file 0: free
static Page pages[SETS][WAYS];
static uint8_t *page_data;                          // SETS * WAYS pages
static uint32_t page_clock;
static Page *page_set(uint32_t file, uint32_t page) { return pages[(file * 0x9e3779b1u >> 16 ^ page) % SETS]; }
static uint8_t *page_bytes(const Page *p) { return page_data + (size_t)(p - pages[0]) * PAGE; }
static uint64_t cached(uint32_t file, uint64_t at, void *out, uint64_t n)       // bytes copied, up to the end of the page
{
    uint32_t page = at / PAGE, in = at % PAGE;
    uint64_t k = 0;
    mutexLock(&cache_lock);
    Page *s = page_set(file, page);
    for (int i = 0; i < WAYS; i++) if (s[i].file == file && s[i].page == page) {
        if (in < s[i].n) { k = s[i].n - in < n ? s[i].n - in : n; memcpy(out, page_bytes(&s[i]) + in, k); s[i].used = ++page_clock; }
        break;
    }
    mutexUnlock(&cache_lock);
    return k;
}
static void keep_page(uint32_t file, uint32_t page, const uint8_t *data, uint32_t n)
{
    mutexLock(&cache_lock);
    Page *s = page_set(file, page), *best = s;
    for (int i = 0; i < WAYS; i++) {
        if (s[i].file == file && s[i].page == page) { best = &s[i]; break; }
        if (best->file && (!s[i].file || (int32_t)(s[i].used - best->used) < 0)) best = &s[i];
    }
    *best = (Page){file, page, n, ++page_clock};
    memcpy(page_bytes(best), data, n);
    mutexUnlock(&cache_lock);
}
static void forget_pages(uint32_t file, uint64_t from, uint64_t to)             // bytes [from, to)
{
    if (from >= to) return;
    uint64_t a = from / PAGE, b = (to - 1) / PAGE;
    mutexLock(&cache_lock);
    if (b - a < SETS) { for (; a <= b; a++) { Page *s = page_set(file, a); for (int i = 0; i < WAYS; i++) if (s[i].file == file && s[i].page == a) s[i].file = 0; } }
    else for (Page *p = pages[0]; p < pages[0] + SETS * WAYS; p++) if (p->file == file && p->page >= a && p->page <= b) p->file = 0;
    mutexUnlock(&cache_lock);
}

// with the lock of the file held
static Result write_now(File *x, uint64_t at, const uint8_t *p, uint64_t n)
{
    Result r = 0;
    mutexLock(&transfer_lock);
    while (n && R_SUCCEEDED(r)) {
        uint64_t part = n < BUFFER ? n : BUFFER;
        memcpy(transfer, p, part);
        r = fsFileWrite(&x->f, at, transfer, part, FsWriteOption_None);
        __atomic_add_fetch(&nx_files.requests, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&nx_files.written, part, __ATOMIC_RELAXED);
        p += part; at += part; n -= part;
    }
    mutexUnlock(&transfer_lock);
    if (R_FAILED(r)) logf_("write error %x in %s at %lld", r, x->path, (long long)at);
    return r;
}
static Result send_collected(File *x)
{
    s64 n = x->col_n;
    x->col_n = 0;
    return n ? write_now(x, x->col_at, x->collected, n) : 0;
}
void nx_files_flush(int all)
{
    uint64_t now = host_ticks_ns();
    mutexLock(&files_lock);
    for (int i = 0; i < FILES; i++) {
        File *x = files[i];
        if (!x || !x->writable) continue;
        mutexLock(&x->lock);
        if (x->col_n && (all || now - x->col_time > 500000000)) send_collected(x);
        mutexUnlock(&x->lock);
    }
    mutexUnlock(&files_lock);
}

static int full(const char *p, char b[PATH_SIZE])   // 0 when the path is too long
{
    int n = snprintf(b, PATH_SIZE, HOME "%s", p);
    while (n > 1 && n < PATH_SIZE && b[n - 1] == '/') b[--n] = 0;
    return n < FS_MAX_PATH;
}
static File *opened(const char *b)
{
    for (int i = 0; i < FILES; i++) if (files[i] && !strcasecmp(files[i]->path, b)) return files[i];
    return NULL;
}
static Result open_fs(const char *b, int write, FsFile *f) { return fsFsOpenFile(sd, b, write ? FsOpenMode_Read | FsOpenMode_Write | FsOpenMode_Append : FsOpenMode_Read, f); }
int host_open(const char *p, int mode)
{
    char b[PATH_SIZE];
    int write = (mode & HF_WRITE) != 0, k = 0, fresh = 0;
    Result r = 0;
    if ((write && strncmp(p, "user/", 5)) || !full(p, b)) return -1;
    mutexLock(&files_lock);
    while (k < FILES && files[k]) k++;
    File *x = k < FILES ? opened(b) : NULL;
    if (k == FILES) r = 1;
    else if (x && write && !x->writable) {          // open for reading already
        mutexLock(&x->lock);
        fsFileClose(&x->f);
        r = open_fs(b, 1, &x->f);
        if (R_SUCCEEDED(r)) x->writable = 1;
        else if (R_FAILED(open_fs(b, 0, &x->f))) x->size = 0;           // reads find nothing from now on
        mutexUnlock(&x->lock);
    } else if (!x) {
        x = calloc(1, sizeof *x);
        r = !x ? 1 : open_fs(b, write, &x->f);
        if (x && R_FAILED(r) && mode & (HF_CREATE | HF_TRUNC)) { fsFsCreateFile(sd, b, 0, 0); r = open_fs(b, write, &x->f); }
        if (R_SUCCEEDED(r) && R_FAILED(r = fsFileGetSize(&x->f, &x->size))) fsFileClose(&x->f);
        if (R_FAILED(r)) { free(x); x = NULL; }
        else { static uint32_t ids; x->id = ++ids; x->next = -1; snprintf(x->path, sizeof x->path, "%s", b); x->writable = write; fresh = 1; }
    }
    if (R_SUCCEEDED(r)) { x->refs++; files[k] = x; }
    mutexUnlock(&files_lock);
    if (R_FAILED(r)) { if (r != 0x202) logf_("cannot open %s: error %x", p, r); return -1; }        // 202: not found
    if (mode & HF_TRUNC && (!fresh || x->size) && host_ftruncate(k, 0)) { host_close(k); return -1; }
    return k;
}
void host_close(int k)
{
    mutexLock(&files_lock);
    File *x = files[k];
    files[k] = NULL;
    int last = !--x->refs;
    if (last) {                                     // before the lock is given back, so that it can be opened again
        if (x->col_n) send_collected(x);
        if (x->written) fsFileFlush(&x->f);
        fsFileClose(&x->f);
    }
    mutexUnlock(&files_lock);
    if (last) { free(x->collected); free(x); }
}
int64_t host_pread(int k, void *out, uint64_t n, uint64_t at)
{
    File *x = files[k];
    uint8_t *o = out;
    int64_t total = 0;
    Result r = 0;
    mutexLock(&x->lock);
    if (at >= (uint64_t)x->size) n = 0;
    else if (n > x->size - at) n = x->size - at;
    if (n && x->col_n && (s64)at < x->col_at + x->col_n && (s64)(at + n) > x->col_at) r = send_collected(x);
    mutexLock(&cache_lock);
    if (!page_data && !(page_data = aligned_alloc(0x1000, (size_t)SETS * WAYS * PAGE))) r = 1;
    mutexUnlock(&cache_lock);
    while (n && R_SUCCEEDED(r)) {
        uint64_t part = cached(x->id, at, o, n);
        if (part) { o += part; at += part; n -= part; total += part; continue; }
        uint64_t from = at & ~(uint64_t)(PAGE - 1), want = (at - from + n + PAGE - 1) & ~(uint64_t)(PAGE - 1), got = 0;
        x->ahead = (s64)from == x->next ? (x->ahead * 2 < BUFFER ? x->ahead * 2 : BUFFER) : PAGE;      // reading on: more each time
        if (want < x->ahead) want = x->ahead;
        if (want > BUFFER) want = BUFFER;
        if (x->col_n && (s64)from < x->col_at + x->col_n && (s64)(from + want) > x->col_at && R_FAILED(r = send_collected(x))) break;
        mutexLock(&transfer_lock);
        r = fsFileRead(&x->f, from, transfer, want, FsReadOption_None, &got);
        __atomic_add_fetch(&nx_files.requests, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&nx_files.read, got, __ATOMIC_RELAXED);
        if (R_SUCCEEDED(r) && from + got > at) {
            for (uint64_t i = 0; i < got; i += PAGE) keep_page(x->id, (from + i) / PAGE, transfer + i, got - i < PAGE ? got - i : PAGE);
            part = from + got - at < n ? from + got - at : n;                   // straight from here: other threads may push the pages out
            memcpy(o, transfer + (at - from), part);
            o += part; at += part; n -= part; total += part;
        } else got = 0;
        mutexUnlock(&transfer_lock);
        x->next = from + want;
        if (!got) break;
    }
    mutexUnlock(&x->lock);
    if (R_FAILED(r)) logf_("read error %x in %s at %lld", r, x->path, (long long)at);
    return R_FAILED(r) && !total ? -1 : total;
}
int64_t host_pwrite(int k, const void *in, uint64_t n, uint64_t at)
{
    File *x = files[k];
    Result r = 0;
    if (!x->writable) return -1;
    if (!n) return 0;
    mutexLock(&x->lock);
    if (x->col_n && ((s64)at != x->col_at + x->col_n || n >= BUFFER / 2 || x->col_n + n > BUFFER)) r = send_collected(x);
    if (R_SUCCEEDED(r) && (s64)at > x->size && R_SUCCEEDED(r = fsFileSetSize(&x->f, at))) { forget_pages(x->id, x->size, at); x->size = at; }
    if (R_SUCCEEDED(r)) {
        forget_pages(x->id, at, at + n);
        if (n < BUFFER / 2 && (x->collected || (x->collected = malloc(BUFFER)))) {
            if (!x->col_n) { x->col_at = at; x->col_time = host_ticks_ns(); }
            memcpy(x->collected + x->col_n, in, n);
            x->col_n += n;
        } else r = write_now(x, at, in, n);
    }
    if (R_SUCCEEDED(r) && (s64)(at + n) > x->size) x->size = at + n;
    x->written = 1;
    mutexUnlock(&x->lock);
    return R_FAILED(r) ? -1 : (int64_t)n;
}
int64_t host_fsize(int k) { return files[k]->size; }
int host_ftruncate(int k, uint64_t n)
{
    File *x = files[k];
    if (!x->writable) return -1;
    mutexLock(&x->lock);
    Result r = send_collected(x);
    if (R_SUCCEEDED(r)) r = fsFileSetSize(&x->f, n);
    if (R_SUCCEEDED(r)) { forget_pages(x->id, (s64)n < x->size ? (s64)n : x->size, (s64)n < x->size ? x->size : (s64)n); x->size = n; }
    x->written = 1;
    mutexUnlock(&x->lock);
    return R_FAILED(r) ? -1 : 0;
}
static uint64_t file_time(const char *b)
{
    FsTimeStampRaw t = {0};
    return R_SUCCEEDED(fsFsGetFileTimeStampRaw(sd, b, &t)) && t.is_valid ? t.modified : 0;
}
int host_stat(const char *p, HostStat *o)
{
    char b[PATH_SIZE];
    FsDirEntryType type;
    if (!full(p, b) || R_FAILED(fsFsGetEntryType(sd, b, &type))) return -1;
    *o = (HostStat){.dir = type == FsDirEntryType_Dir};
    if (o->dir) return 0;
    mutexLock(&files_lock);
    File *x = opened(b);                            // a file open for writing cannot be opened a second time
    if (x) o->size = x->size;
    mutexUnlock(&files_lock);
    if (!x) {
        FsFile f;
        s64 size = 0;
        if (R_FAILED(open_fs(b, 0, &f))) return -1;
        fsFileGetSize(&f, &size);
        fsFileClose(&f);
        o->size = size;
    }
    o->mtime = file_time(b);
    return 0;
}
int host_mkdir(const char *p) { char b[PATH_SIZE]; return strncmp(p, "user", 4) || !full(p, b) || R_FAILED(fsFsCreateDirectory(sd, b)) ? -1 : 0; }
int host_remove(const char *p)
{
    char b[PATH_SIZE];
    FsDirEntryType type;
    if (strncmp(p, "user/", 5) || !full(p, b) || R_FAILED(fsFsGetEntryType(sd, b, &type))) return -1;
    return R_FAILED(type == FsDirEntryType_Dir ? fsFsDeleteDirectory(sd, b) : fsFsDeleteFile(sd, b)) ? -1 : 0;
}
int host_rename(const char *p, const char *q)
{
    char a[PATH_SIZE], b[PATH_SIZE];
    FsDirEntryType type;
    if (strncmp(p, "user/", 5) || strncmp(q, "user/", 5) || !full(p, a) || !full(q, b) || R_FAILED(fsFsGetEntryType(sd, a, &type))) return -1;
    return R_FAILED(type == FsDirEntryType_Dir ? fsFsRenameDirectory(sd, a, b) : fsFsRenameFile(sd, a, b)) ? -1 : 0;
}
enum { DIRS = 32, BATCH = 16 };
typedef struct { FsDir d; s64 n, at; char path[PATH_SIZE]; FsDirectoryEntry e[BATCH]; } Dir;
static Dir *dirs[DIRS];
int host_opendir(const char *p)
{
    Dir *d = calloc(1, sizeof *d);
    if (!d || !full(p, d->path) || R_FAILED(fsFsOpenDirectory(sd, d->path, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d->d))) { free(d); return -1; }
    int k = 0;
    mutexLock(&files_lock);
    while (k < DIRS && dirs[k]) k++;
    if (k < DIRS) dirs[k] = d;
    mutexUnlock(&files_lock);
    if (k == DIRS) { fsDirClose(&d->d); free(d); return -1; }
    return k;
}
int host_readdir(int k, char name[512], HostStat *st)
{
    Dir *d = dirs[k];
    char b[PATH_SIZE + FS_MAX_PATH];
    for (;;) {
        if (d->at == d->n) {
            d->at = 0;
            if (R_FAILED(fsDirRead(&d->d, &d->n, BATCH, d->e))) d->n = 0;
            if (!d->n) return 0;
        }
        FsDirectoryEntry *e = &d->e[d->at++];
        if (strlen(e->name) > 511) continue;
        strcpy(name, e->name);
        *st = (HostStat){.dir = e->type == FsDirEntryType_Dir, .size = e->type == FsDirEntryType_Dir ? 0 : e->file_size};
        if (!st->dir && snprintf(b, sizeof b, "%s/%s", d->path, name) < FS_MAX_PATH) st->mtime = file_time(b);
        return 1;
    }
}
void host_closedir(int k)
{
    mutexLock(&files_lock);
    Dir *d = dirs[k];
    dirs[k] = NULL;
    mutexUnlock(&files_lock);
    fsDirClose(&d->d);
    free(d);
}
#endif
