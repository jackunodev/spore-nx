// Linked OpenGL programs kept in one file, because linking takes about 0.1 s each on the console.
// user/ShaderCache/programs.bin: a header, then index blocks and program data in the order they were made. Data is written
// before the index entry that names it, and entries carry a checksum, so a file cut off anywhere stays usable.
// A file made by another driver is started again. Create user/ShaderCache/off to run without the cache.
#include "progcache.h"
#include "gl.h"
#include "runtime.h"
#include <stdlib.h>

#define FOLDER "user/ShaderCache"
#define MAGIC 0x3130434750535053ull
enum { PER_BLOCK = 255, SLOTS = 16384, FULL = SLOTS / 4 * 3, LARGEST = 4 << 20 };
typedef struct { uint64_t key, offset, sum; uint32_t size, format; } Entry;
typedef struct { uint64_t magic, driver, unused[2]; } Header;
typedef struct { uint64_t next, unused[3]; Entry e[PER_BLOCK]; } Block;
typedef struct Item { struct Item *next; Entry *slot; uint8_t data[]; } Item;
static Entry slots[SLOTS];                                  // by key; offset 0: not written yet, or damaged (then size is 0 too)
static unsigned count;
static int file = -1, state;                                // state: 0 not opened, 1 in use, -1 off
static uint64_t end, block_at;                              // where the file ends, and its last index block with `used` entries
static uint32_t used;
static Item *queue;

uint64_t pc_hash(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    h ^= n;
    while (n) {
        uint64_t w = 0;
        size_t k = n < 8 ? n : 8;
        memcpy(&w, b, k);
        h = (h ^ w) * 0x9e3779b97f4a7c15ull;
        h ^= h >> 32;
        b += k; n -= k;
    }
    return h;
}
static Entry *find(uint64_t key)                            // its slot, or the free one it belongs in
{
    uint32_t i = key % SLOTS;
    while (slots[i].key && slots[i].key != key) i = (i + 1) % SLOTS;
    return &slots[i];
}
static int put(const void *p, uint64_t n, uint64_t at) { return host_pwrite(file, p, n, at) == (int64_t)n; }
static int new_block(uint64_t at)
{
    Block *b = calloc(1, sizeof *b);
    int ok = b && put(b, sizeof *b, at);
    free(b);
    if (ok) { block_at = at; used = 0; end = at + sizeof *b; }
    return ok;
}
static int read_index(uint64_t size)                        // 0 when not even the first block is there
{
    Block *b = malloc(sizeof *b);
    uint64_t at = sizeof(Header);
    int any = 0;
    while (b && at + sizeof *b <= size && host_pread(file, b, sizeof *b, at) == sizeof *b) {
        any = 1;
        block_at = at;
        for (used = 0; used < PER_BLOCK && b->e[used].key; used++) {
            Entry *e = &b->e[used];
            if (!e->size || e->size > LARGEST || e->offset < sizeof(Header) || e->offset > size - e->size) continue;
            Entry *s = find(e->key);
            if (!s->key && count >= FULL) continue;
            if (!s->key) count++;
            *s = *e;                                        // a later entry replaces an earlier one
        }
        if (b->next <= at) break;
        used = PER_BLOCK;                                   // if the next block is cut off, a new one takes its place
        at = b->next;
    }
    free(b);
    end = (size + 15) & ~15ull;
    return any;
}
static int start(void)
{
    if (state) return state > 0;
    state = -1;
    HostStat st;
    int formats = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
    if (formats < 1) { host_log("program cache: off, the driver has no program binaries"); return 0; }
    if (!host_stat(FOLDER "/off", &st)) { host_log("program cache: off"); return 0; }
    host_mkdir(FOLDER);
    file = host_open(FOLDER "/programs.bin", HF_WRITE | HF_CREATE);
    if (file < 0) { host_log("program cache: cannot open its file"); return 0; }
    Header want = {.magic = MAGIC}, h = {0};
    const char *text[2] = {(const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER)};
    for (int i = 0; i < 2; i++) if (text[i]) want.driver = pc_hash(want.driver, text[i], strlen(text[i]));
    int64_t size = host_fsize(file);
    if (size < (int64_t)sizeof h || host_pread(file, &h, sizeof h, 0) != sizeof h || memcmp(&h, &want, sizeof h) || !read_index(size)) {
        if (size > 0) host_log("program cache: made by another driver or damaged, starting again");
        if (host_ftruncate(file, 0) || !put(&want, sizeof want, 0) || !new_block(sizeof want)) { host_log("program cache: cannot write its file"); return 0; }
    }
    logf_("program cache: %u programs, %u KB", count, (unsigned)(end >> 10));
    state = 1;
    return 1;
}

static void drop_errors(void) { for (int i = 0; i < 8 && glGetError(); i++) ; }
unsigned pc_load(uint64_t key)
{
    if (!start()) return 0;
    key += !key;
    Entry *s = find(key);
    uint64_t offset = __atomic_load_n(&s->offset, __ATOMIC_ACQUIRE);
    if (!s->key || !offset) return 0;
    void *b = malloc(s->size);
    unsigned p = 0;
    if (b && host_pread(file, b, s->size, offset) == s->size && pc_hash(0, b, s->size) == s->sum) {
        int ok = 0;
        p = glCreateProgram();
        glProgramBinary(p, s->format, b, s->size);
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { glDeleteProgram(p); drop_errors(); p = 0; }
    }
    free(b);
    if (!p) {
        static int told;
        if (told++ < 5) logf_("program cache: entry %016llx not usable", (unsigned long long)key);
        s->offset = s->size = 0;                            // pc_save may add it again
    }
    return p;
}
void pc_save(uint64_t key, unsigned program)
{
    static int asked;
    if (!start()) return;
    key += !key;
    Entry *s = find(key);
    int n = 0, len = 0;
    uint32_t format = 0;
    if (s->key ? s->size : count >= FULL) return;           // known already, or no room
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &n);
    if (n < 1 || n > LARGEST) return;
    Item *it = malloc(sizeof *it + n);
    if (!it) return;
    glGetProgramBinary(program, n, &len, &format, it->data);
    if (len < 1 || len > n) { free(it); drop_errors(); return; }
    if (!s->key) count++;
    *s = (Entry){key, 0, pc_hash(0, it->data, len), len, format};
    it->slot = s;
    it->next = __atomic_load_n(&queue, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(&queue, &it->next, it, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) ;
    if (!host_background) pc_flush();
    else if (!asked) { asked = 1; host_background(pc_flush); }
}
void pc_flush(void)
{
    static int failed;
    Item *l = __atomic_exchange_n(&queue, NULL, __ATOMIC_ACQUIRE), *next, *first = NULL;
    for (; l; l = next) { next = l->next; l->next = first; first = l; }     // oldest first
    for (l = first; l; l = next) {
        next = l->next;
        Entry e = *l->slot;
        uint64_t full = block_at;
        if (!failed && used == PER_BLOCK && !(new_block(end) && put(&block_at, 8, full))) failed = 1;
        e.offset = end;
        if (!failed && put(l->data, e.size, end) && put(&e, sizeof e, block_at + offsetof(Block, e) + used * sizeof e)) {
            used++;
            end = (end + e.size + 15) & ~15ull;
            __atomic_store_n(&l->slot->offset, e.offset, __ATOMIC_RELEASE);
        } else if (failed < 2) { failed = 2; host_log("program cache: cannot write, no more programs are kept"); }
        free(l);
    }
}
