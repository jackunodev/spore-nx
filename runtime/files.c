// Files and folders. Guest paths map to two host folders:
//   C:\Games\SPORE\...   -> game/...   the user's own copy, never written
//   C:\Users\Player\...  -> user/...   settings, saves, temporary files
#include "runtime.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

#define GAME_DIR "C:\\Games\\SPORE"
#define USER_DIR "C:\\Users\\Player"
#define EXE_DIR GAME_DIR "\\SporebinEP1"
#define EXE_PATH EXE_DIR "\\SporeApp.exe"
#define TEMP_DIR USER_DIR "\\AppData\\Local\\Temp\\"
enum { ERR_FILE = 2, ERR_PATH = 3, ERR_ACCESS = 5, ERR_HANDLE = 6, ERR_NO_MORE = 18, ERR_EXISTS = 80, ERR_PARAM = 87,
       ERR_BUFFER = 122, ERR_ALREADY = 183, ERR_NAME = 123 };
enum { PATH_MAX_ = 1024 };

// ---- text conversion
int to_utf8(const uint8_t *m, uint32_t w, int len, char *out, int size)
{
    int n = 0;
    for (int i = 0; len < 0 || i < len; i++) {
        uint32_t u = rd16(m, w + 2 * i);
        if (!u && len < 0) break;
        if (u >= 0xd800 && u < 0xdc00 && (len < 0 || i + 1 < len)) {
            uint32_t v = rd16(m, w + 2 * i + 2);
            if (v >= 0xdc00 && v < 0xe000) { u = 0x10000 + ((u - 0xd800) << 10) + (v - 0xdc00); i++; }
        }
        uint8_t b[4];
        int k = 0;
        if (u < 0x80) b[k++] = u;
        else if (u < 0x800) { b[k++] = 0xc0 | u >> 6; b[k++] = 0x80 | (u & 63); }
        else if (u < 0x10000) { b[k++] = 0xe0 | u >> 12; b[k++] = 0x80 | (u >> 6 & 63); b[k++] = 0x80 | (u & 63); }
        else { b[k++] = 0xf0 | u >> 18; b[k++] = 0x80 | (u >> 12 & 63); b[k++] = 0x80 | (u >> 6 & 63); b[k++] = 0x80 | (u & 63); }
        if (size) { if (n + k > size - (len < 0)) break; memcpy(out + n, b, k); }       // size 0: only count
        n += k;
    }
    if (size && len < 0) out[n] = 0;
    return n;
}
static const uint8_t *next_utf8(const uint8_t *s, const uint8_t *end, uint32_t *u)
{
    int k = *s < 0x80 ? 0 : *s >= 0xf0 ? 3 : *s >= 0xe0 ? 2 : *s >= 0xc0 ? 1 : -1;
    if (k < 0 || end - s <= k) { *u = 0xfffd; return s + 1; }
    *u = k ? *s & (0x3f >> k) : *s;
    for (s++; k > 0; k--) *u = *u << 6 | (*s++ & 63);
    return s;
}
static int utf8_units(uint8_t *m, uint32_t w, int size, const uint8_t *s, const uint8_t *end)
{
    int n = 0;
    while (s < end) {
        uint32_t u;
        s = next_utf8(s, end, &u);
        int k = u > 0xffff ? 2 : 1;
        if (size && n + k > size) break;
        if (size && k == 1) wr16(m, w + 2 * n, u);
        if (size && k == 2) { wr16(m, w + 2 * n, 0xd7c0 + (u >> 10)); wr16(m, w + 2 * n + 2, 0xdc00 | (u & 0x3ff)); }
        n += k;
    }
    return n;
}
int from_utf8(uint8_t *m, uint32_t w, int size, const char *s)
{
    int n = utf8_units(m, w, size - 1, (const uint8_t *)s, (const uint8_t *)s + strlen(s));
    wr16(m, w + 2 * n, 0);
    return n;
}
N(MultiByteToWideChar)
{
    uint32_t cp = ARG(0), out = ARG(4);
    const uint8_t *s = PTR(ARG(2));
    int len = ARG(3), size = ARG(5), n;
    if (len < 0) len = strlen((const char *)s) + 1;
    if (cp == 65001) {
        n = utf8_units(NULL, 0, 0, s, s + len);
        if (size && n > size) { utf8_units(c->mem, out, size, s, s + len); SET_ERROR(ERR_BUFFER); n = 0; }
        else if (size) utf8_units(c->mem, out, size, s, s + len);
    }
    else for (n = 0; n < len && (!size || n < size); n++) if (size) wr16(c->mem, out + 2 * n, s[n]);
    if (size && n < len && cp != 65001) { SET_ERROR(ERR_BUFFER); n = 0; }
    STD_RET(6, n);
}
N(WideCharToMultiByte)
{
    uint32_t cp = ARG(0), w = ARG(2), out = ARG(4);
    int len = ARG(3), size = ARG(5), n;
    if (len < 0) { len = 0; while (rd16(c->mem, w + 2 * len)) len++; len++; }
    if (cp == 65001) {
        n = to_utf8(c->mem, w, len, NULL, 0);
        if (size && n > size) { SET_ERROR(ERR_BUFFER); n = 0; }
        else if (size) to_utf8(c->mem, w, len, PTR(out), size);
    } else {
        for (n = 0; n < len && (!size || n < size); n++) { uint32_t u = rd16(c->mem, w + 2 * n); if (size) wr8(c->mem, out + n, u < 256 ? u : '?'); }
        if (size && n < len) { SET_ERROR(ERR_BUFFER); n = 0; }
    }
    if (ARG(7)) wr32(c->mem, ARG(7), 0);
    STD_RET(8, n);
}

// ---- paths
static char cwd[PATH_MAX_] = EXE_DIR;

// full Windows path without "." and "..", no trailing separator except for the root
static void full_path(const char *in, char *out)
{
    char t[2 * PATH_MAX_];
    if (!strncmp(in, "\\\\?\\", 4)) in += 4;
    if (isalpha((uint8_t)in[0]) && in[1] == ':') snprintf(t, sizeof t, "%s%s", in, in[2] ? "" : "\\");
    else if (in[0] == '\\' || in[0] == '/') snprintf(t, sizeof t, "C:%s", in);
    else snprintf(t, sizeof t, "%s\\%s", cwd, in);
    int n = 2;
    out[0] = toupper((uint8_t)t[0]);
    out[1] = ':';
    for (char *p = t + 2; *p;) {
        while (*p == '\\' || *p == '/') p++;
        int k = strcspn(p, "\\/");
        if (!k || (k == 1 && *p == '.')) { p += k; continue; }
        if (k == 2 && p[0] == '.' && p[1] == '.') { while (n > 2 && out[--n] != '\\') ; p += k; continue; }
        if (n + k + 2 > PATH_MAX_) break;
        out[n++] = '\\';
        memcpy(out + n, p, k);
        n += k;
        p += k;
    }
    if (n == 2) out[n++] = '\\';
    out[n] = 0;
}

// host path for a full Windows path; 0 when it is outside both folders
static int host_path(const char *full, char *out)
{
    static const char *const map[][2] = {{GAME_DIR, "game"}, {USER_DIR, "user"}};
    for (int i = 0; i < 2; i++) {
        int n = strlen(map[i][0]);
        if (strncasecmp(full, map[i][0], n) || (full[n] && full[n] != '\\')) continue;
        snprintf(out, PATH_MAX_, "%s%s", map[i][1], full + n);
        for (char *p = out; *p; p++) if (*p == '\\') *p = '/';
        return 1;
    }
    return 0;
}
static int is_parent(const char *full)              // "C:\", "C:\Games", "C:\Users"
{
    return !strcasecmp(full, "C:\\") || !strcasecmp(full, "C:\\Games") || !strcasecmp(full, "C:\\Users");
}
static int stat_path(const char *full, HostStat *st)
{
    char h[PATH_MAX_];
    memset(st, 0, sizeof *st);
    if (is_parent(full)) { st->dir = 1; return 0; }
    return host_path(full, h) ? host_stat(h, st) : -1;
}
static uint32_t missing(const char *full)           // error code for a file that is not there
{
    char p[PATH_MAX_];
    HostStat st;
    snprintf(p, sizeof p, "%s", full);
    char *e = strrchr(p, '\\');
    if (e) e[e == p + 2] = 0;
    return !stat_path(p, &st) && st.dir ? ERR_FILE : ERR_PATH;
}
static uint32_t attributes(const HostStat *st) { return st->dir ? 0x10 : 0x20; }
static uint64_t filetime(uint64_t t) { return (t + 11644473600ull) * 10000000; }
static void arg_path(Cpu *c, int k, int wide, char *full)
{
    char t[PATH_MAX_];
    if (wide) to_utf8(c->mem, ARG(k), -1, t, sizeof t);
    else snprintf(t, sizeof t, "%s", (char *)PTR(ARG(k)));
    full_path(t, full);
}

// text result with the length rules shared by the Get...Path functions
static uint32_t put_a(Cpu *c, uint32_t buf, uint32_t size, const char *s)
{
    uint32_t n = strlen(s);
    if (n >= size) return n + 1;
    memcpy(PTR(buf), s, n + 1);
    return n;
}
static uint32_t put_w(Cpu *c, uint32_t buf, uint32_t size, const char *s)
{
    uint32_t n = utf8_units(NULL, 0, 0, (const uint8_t *)s, (const uint8_t *)s + strlen(s));
    if (n >= size) return n + 1;
    return from_utf8(c->mem, buf, size, s);
}
N(GetModuleFileNameA) { STD_RET(3, put_a(c, ARG(1), ARG(2), EXE_PATH)); }
N(GetModuleFileNameW) { STD_RET(3, put_w(c, ARG(1), ARG(2), EXE_PATH)); }
N(GetCurrentDirectoryA) { STD_RET(2, put_a(c, ARG(1), ARG(0), cwd)); }
N(GetTempPathW) { host_mkdir("user/AppData"); host_mkdir("user/AppData/Local"); host_mkdir("user/AppData/Local/Temp"); STD_RET(2, put_w(c, ARG(1), ARG(0), TEMP_DIR)); }
N(GetWindowsDirectoryW) { STD_RET(2, put_w(c, ARG(0), ARG(1), "C:\\Windows")); }
N(GetSystemDirectoryW) { STD_RET(2, put_w(c, ARG(0), ARG(1), "C:\\Windows\\system32")); }
N(GetLongPathNameW) { char f[PATH_MAX_]; arg_path(c, 0, 1, f); STD_RET(3, put_w(c, ARG(1), ARG(2), f)); }
N(GetFullPathNameA)
{
    char f[PATH_MAX_];
    arg_path(c, 0, 0, f);
    uint32_t n = put_a(c, ARG(2), ARG(1), f), k = strrchr(f, '\\') + 1 - f;
    if (ARG(3)) wr32(c->mem, ARG(3), n < ARG(1) ? ARG(2) + k : 0);
    STD_RET(4, n);
}
N(GetFullPathNameW)
{
    char f[PATH_MAX_];
    arg_path(c, 0, 1, f);
    uint32_t n = put_w(c, ARG(2), ARG(1), f);
    if (ARG(3)) {
        uint32_t k = n;
        while (n < ARG(1) && k && rd16(c->mem, ARG(2) + 2 * k - 2) != '\\') k--;
        wr32(c->mem, ARG(3), n < ARG(1) ? ARG(2) + 2 * k : 0);
    }
    STD_RET(4, n);
}
N(_wgetcwd) { uint32_t r = ARG(0) && put_w(c, ARG(0), ARG(1), cwd) < ARG(1) ? ARG(0) : 0; CDECL_RET(r); }
N(_wgetdcwd) { uint32_t r = ARG(1) && put_w(c, ARG(1), ARG(2), cwd) < ARG(2) ? ARG(1) : 0; CDECL_RET(r); }
N(_getdrive) { CDECL_RET(3); }
N(SHGetFolderPathW)
{
    static const struct { uint8_t id; const char *dir; } map[] = {{0x05, "Documents"}, {0x0d, "Music"}, {0x0e, "Videos"}, {0x10, "Desktop"},
        {0x00, "Desktop"}, {0x1a, "AppData/Roaming"}, {0x1c, "AppData/Local"}, {0x23, "ProgramData"}, {0x27, "Pictures"}, {0x28, ""}, {0x2e, "Documents"}};
    uint32_t id = ARG(1) & 0xff;
    for (unsigned i = 0; i < sizeof map / sizeof *map; i++)
        if (map[i].id == id) {
            char h[128], w[128];
            if (strchr(map[i].dir, '/')) host_mkdir("user/AppData");
            snprintf(h, sizeof h, "user/%s", map[i].dir);
            if (*map[i].dir) host_mkdir(h);
            snprintf(w, sizeof w, "%s%s%s", USER_DIR, *map[i].dir ? "\\" : "", map[i].dir);
            for (char *p = w; *p; p++) if (*p == '/') *p = '\\';
            from_utf8(c->mem, ARG(4), 260, w);
            STD_RET(5, 0);
        }
    logf_("SHGetFolderPathW: folder %x not known", id);
    STD_RET(5, 0x80070002);
}

// ---- files
static uint32_t open_file(Cpu *c, int wide)
{
    char f[PATH_MAX_], h[PATH_MAX_];
    uint32_t access = ARG(1), how = ARG(4), flags = ARG(5);
    HostStat st;
    arg_path(c, 0, wide, f);
    int want_write = (access & 0x40000000) || (access & 0x10000000) || (access & 6), exists = !stat_path(f, &st);
    if (!host_path(f, h) && !(exists && st.dir)) { logf_("open %s: outside the mapped folders", f); SET_ERROR(ERR_PATH); return -1; }
    if (!strncmp(h, "game", 4) && (want_write || how != 3) && !(exists && (how == 3 || how == 4) && !want_write)) { SET_ERROR(ERR_ACCESS); return -1; }
    if (exists && how == 1) { SET_ERROR(ERR_EXISTS); return -1; }
    if (!exists && (how == 3 || how == 5)) { SET_ERROR(missing(f)); return -1; }
    int fd = -1;
    if (exists && st.dir) {
        if (!(flags & 0x02000000)) { SET_ERROR(ERR_ACCESS); return -1; }
    } else {
        int create = how == 1 || how == 2 || how == 4, trunc = how == 2 || how == 5;
        fd = host_open(h, (want_write || create ? HF_WRITE : 0) | (create ? HF_CREATE : 0) | (trunc ? HF_TRUNC : 0));
        if (fd < 0) { SET_ERROR(exists ? ERR_ACCESS : missing(f)); return -1; }
    }
    Object *o;
    host_lock();
    uint32_t r = ko_new(K_FILE, &o);
    o->fd = fd;
    o->writable = want_write;
    o->append = (access & 6) == 4;
    o->path = strdup(h);
    o->manual = flags & 0x04000000 ? 2 : 0;         // delete on close
    o->count = 1;
    host_unlock();
    SET_ERROR(exists && (how == 2 || how == 4) ? ERR_ALREADY : 0);
    if (strncmp(h, "user/AppData/Local/Temp", 23)) logf_("open %s%s", h, want_write ? " (write)" : "");
    return r;
}
N(CreateFileW) { STD_RET(7, open_file(c, 1)); }
N(CreateFileA) { STD_RET(7, open_file(c, 0)); }

typedef struct FindList { uint32_t n, at; struct { char name[256]; HostStat st; } e[]; } FindList;
void file_release(Object *o)
{
    if (o->fd >= 0) host_close(o->fd);
    if (o->kind == K_FILE && o->manual & 2) host_remove(o->path);
    free(o->path);
    free(o->find);
}

// takes a reference so that the file stays open while it is used without the lock
static Object *hold_file(Cpu *c, uint32_t h)
{
    host_lock();
    Object *o = ko_get(h, K_FILE);
    if (o && o->fd >= 0) o->refs++; else o = NULL;
    host_unlock();
    if (!o) SET_ERROR(ERR_HANDLE);
    return o;
}
static void drop_file(Object *o)
{
    host_lock();
    if (!--o->refs) { file_release(o); free(o); }
    host_unlock();
}
static uint32_t transfer(Cpu *c, int write)
{
    uint32_t buf = ARG(1), n = ARG(2), done = ARG(3), ov = ARG(4);
    if (done) wr32(c->mem, done, 0);
    Object *o = hold_file(c, ARG(0));
    if (!o) return 0;
    if ((uint64_t)buf + n > g_mem_size) { drop_file(o); SET_ERROR(998); return 0; }
    uint64_t at = ov ? rd64(c->mem, ov + 8) : o->append && write ? (uint64_t)host_fsize(o->fd) : o->pos;
    int64_t r = write ? (o->writable ? host_pwrite(o->fd, PTR(buf), n, at) : -1) : host_pread(o->fd, PTR(buf), n, at);
    if (r >= 0) o->pos = at + r;
    drop_file(o);
    if (r < 0) { SET_ERROR(write ? ERR_ACCESS : 1117); return 0; }
    if (done) wr32(c->mem, done, r);
    if (ov) {                                       // finished at once
        wr32(c->mem, ov, 0); wr32(c->mem, ov + 4, r);
        if (!r && n) { SET_ERROR(38); return 0; }
        host_lock();
        Object *e = ko_get(rd32(c->mem, ov + 16) & ~1u, K_EVENT);
        if (e) { e->count = 1; host_wake(); }
        host_unlock();
    }
    return 1;
}
N(ReadFile) { STD_RET(5, transfer(c, 0)); }
N(WriteFile) { STD_RET(5, transfer(c, 1)); }
N(SetFilePointer)
{
    uint32_t high = ARG(2), how = ARG(3), r = 0xffffffff;
    Object *o = hold_file(c, ARG(0));
    if (!o) STD_RET(4, r);
    int64_t d = high ? (int64_t)((uint64_t)rd32(c->mem, high) << 32 | ARG(1)) : (int32_t)ARG(1);
    int64_t p = d + (how == 0 ? 0 : how == 1 ? (int64_t)o->pos : host_fsize(o->fd));
    if (p < 0) SET_ERROR(131);
    else { o->pos = p; r = p; if (high) wr32(c->mem, high, p >> 32); SET_ERROR(0); }
    drop_file(o);
    STD_RET(4, r);
}
N(SetEndOfFile)
{
    Object *o = hold_file(c, ARG(0));
    int ok = o && o->writable && !host_ftruncate(o->fd, o->pos);
    if (o) drop_file(o);
    if (!ok) SET_ERROR(ERR_ACCESS);
    STD_RET(1, ok);
}
N(GetFileSize)
{
    Object *o = hold_file(c, ARG(0));
    if (!o) STD_RET(2, 0xffffffff);
    uint64_t n = host_fsize(o->fd);
    drop_file(o);
    if (ARG(1)) wr32(c->mem, ARG(1), n >> 32);
    SET_ERROR(0);
    STD_RET(2, n);
}
N(FlushFileBuffers) { STD_RET(1, 1); }
N(GetFileType) { host_lock(); int k = ko_get(ARG(0), K_FILE) != NULL; host_unlock(); STD_RET(1, k); }
N(CancelIo) { STD_RET(1, 1); }
N(DeviceIoControl) { SET_ERROR(1); STD_RET(8, 0); }
N(GetStdHandle) { STD_RET(1, 0); }

// ---- names
static uint32_t get_attributes(Cpu *c, int wide)
{
    char f[PATH_MAX_];
    HostStat st;
    arg_path(c, 0, wide, f);
    if (!stat_path(f, &st)) return attributes(&st);
    SET_ERROR(missing(f));
    return 0xffffffff;
}
N(GetFileAttributesW) { STD_RET(1, get_attributes(c, 1)); }
N(SetFileAttributesW) { STD_RET(2, get_attributes(c, 1) != 0xffffffff); }
static uint32_t change(Cpu *c, int wide, int op)     // 0 make folder, 1 delete file, 2 delete folder
{
    char f[PATH_MAX_], h[PATH_MAX_];
    HostStat st;
    arg_path(c, 0, wide, f);
    int exists = !stat_path(f, &st);
    if (!op && exists) { SET_ERROR(ERR_ALREADY); return 0; }
    if (op && !exists) { SET_ERROR(missing(f)); return 0; }
    if (!host_path(f, h) || strncmp(h, "user", 4) || (op && (int)st.dir != op - 1)) { SET_ERROR(ERR_ACCESS); return 0; }
    int bad = op ? host_remove(h) : host_mkdir(h);
    if (bad) SET_ERROR(op == 2 ? 145 : op ? ERR_ACCESS : missing(f));
    return !bad;
}
N(CreateDirectoryW) { STD_RET(2, change(c, 1, 0)); }
N(CreateDirectoryA) { STD_RET(2, change(c, 0, 0)); }
N(DeleteFileW) { STD_RET(1, change(c, 1, 1)); }
N(DeleteFileA) { STD_RET(1, change(c, 0, 1)); }
N(RemoveDirectoryW) { STD_RET(1, change(c, 1, 2)); }
N(RemoveDirectoryA) { STD_RET(1, change(c, 0, 2)); }

static int copy_host(const char *a, const char *b)
{
    int x = host_open(a, 0), y = x < 0 ? -1 : host_open(b, HF_WRITE | HF_CREATE | HF_TRUNC), bad = y < 0;
    char *t = malloc(1 << 16);
    int64_t n;
    for (uint64_t at = 0; !bad && (n = host_pread(x, t, 1 << 16, at)) != 0; at += n) bad = n < 0 || host_pwrite(y, t, n, at) != n;
    free(t);
    if (x >= 0) host_close(x);
    if (y >= 0) host_close(y);
    return bad;
}
static uint32_t move_or_copy(Cpu *c, int wide, int copy, int replace)
{
    char a[PATH_MAX_], b[PATH_MAX_], ha[PATH_MAX_], hb[PATH_MAX_];
    HostStat sa, sb;
    arg_path(c, 0, wide, a);
    arg_path(c, 1, wide, b);
    if (stat_path(a, &sa)) { SET_ERROR(missing(a)); return 0; }
    int there = !stat_path(b, &sb);
    if (there && !replace) { SET_ERROR(copy ? ERR_EXISTS : ERR_ALREADY); return 0; }
    if (!host_path(a, ha) || !host_path(b, hb) || strncmp(hb, "user", 4) || (!copy && strncmp(ha, "user", 4)) || (there && sb.dir)) { SET_ERROR(ERR_ACCESS); return 0; }
    if (!copy && there && strcasecmp(ha, hb)) host_remove(hb);
    if (copy ? copy_host(ha, hb) : host_rename(ha, hb)) { SET_ERROR(missing(b) == ERR_PATH ? ERR_PATH : ERR_ACCESS); return 0; }
    return 1;
}
N(CopyFileW) { STD_RET(3, move_or_copy(c, 1, 1, !ARG(2))); }
N(MoveFileA) { STD_RET(2, move_or_copy(c, 0, 0, 0)); }
N(MoveFileExW) { STD_RET(3, move_or_copy(c, 1, 0, ARG(2) & 1)); }

// ---- folder search
static int match(const char *p, const char *s)
{
    if (!strcmp(p, "*.*")) return 1;
    for (; *p; p++, s++) {
        if (*p == '*') { while (*p == '*') p++; if (!*p) return 1; for (; *s; s++) if (match(p, s)) return 1; return 0; }
        if (!*s || (*p != '?' && tolower((uint8_t)*p) != tolower((uint8_t)*s))) return 0;
    }
    return !*s;
}
static int by_name(const void *a, const void *b) { return strcasecmp(a, b); }
static void put_find(Cpu *c, uint32_t d, Object *o, int wide)
{
    const char *name = o->find->e[o->find->at].name;
    HostStat *st = &o->find->e[o->find->at++].st;
    memset(PTR(d), 0, wide ? 592 : 320);
    uint64_t t = filetime(st->mtime);
    wr32(c->mem, d, attributes(st));
    wr64(c->mem, d + 4, t); wr64(c->mem, d + 12, t); wr64(c->mem, d + 20, t);
    wr32(c->mem, d + 28, st->size >> 32); wr32(c->mem, d + 32, st->size);
    if (wide) from_utf8(c->mem, d + 44, 260, name);
    else snprintf(PTR(d + 44), 260, "%s", name);
}
static uint32_t find_first(Cpu *c, int wide)
{
    char f[PATH_MAX_], h[PATH_MAX_];
    uint32_t cap = 64;
    HostStat st;
    arg_path(c, 0, wide, f);
    char *pat = strrchr(f, '\\');
    *pat++ = 0;
    int is_root = !strcmp(f, "C:");
    if (is_root || !host_path(f, h)) {
        // the folders above the two mapped ones: only a lookup by exact name can succeed
        char whole[PATH_MAX_];
        snprintf(whole, sizeof whole, "%.500s\\%.500s", f, pat);
        if (strpbrk(pat, "*?") || stat_path(whole, &st)) { SET_ERROR(ERR_FILE); return -1; }
        h[0] = 0;
    } else if (host_stat(h, &st) || !st.dir) { SET_ERROR(ERR_PATH); return -1; }
    FindList *l = malloc(sizeof *l + cap * sizeof l->e[0]);
    l->n = l->at = 0;
    if (!h[0]) { snprintf(l->e[0].name, 256, "%s", pat); l->e[0].st = st; l->n = 1; }
    else if (!strpbrk(pat, "*?")) {                 // exact name
        strcat(h, "/");
        strncat(h, pat, PATH_MAX_ - strlen(h) - 1);
        if (!host_stat(h, &l->e[0].st)) { snprintf(l->e[0].name, 256, "%s", pat); l->n = 1; }
    } else {
        for (int i = 1; i <= 2; i++) if (match(pat, i == 1 ? "." : "..")) { strcpy(l->e[l->n].name, i == 1 ? "." : ".."); l->e[l->n++].st = st; }
        uint32_t dots = l->n;
        int d = host_opendir(h);
        char name[512];
        while (d >= 0 && host_readdir(d, name, &st)) {
            if (!match(pat, name) || strlen(name) > 255) continue;
            if (l->n == cap) l = realloc(l, sizeof *l + (cap *= 2) * sizeof l->e[0]);
            strcpy(l->e[l->n].name, name);
            l->e[l->n++].st = st;
        }
        if (d >= 0) host_closedir(d);
        qsort(l->e + dots, l->n - dots, sizeof l->e[0], by_name);
    }
    if (!l->n) { free(l); SET_ERROR(ERR_FILE); return -1; }
    Object *o;
    host_lock();
    uint32_t r = ko_new(K_FIND, &o);
    host_unlock();
    o->find = l;
    put_find(c, ARG(1), o, wide);
    return r;
}
static uint32_t find_next(Cpu *c, int wide)
{
    host_lock();
    Object *o = ko_get(ARG(0), K_FIND);
    int ok = o && o->find->at < o->find->n;
    if (ok) put_find(c, ARG(1), o, wide);
    host_unlock();
    if (!ok) SET_ERROR(o ? ERR_NO_MORE : ERR_HANDLE);
    return ok;
}
N(FindFirstFileW) { STD_RET(2, find_first(c, 1)); }
N(FindFirstFileA) { STD_RET(2, find_first(c, 0)); }
N(FindNextFileW) { STD_RET(2, find_next(c, 1)); }
N(FindNextFileA) { STD_RET(2, find_next(c, 0)); }
// nothing else changes the game's folders while it runs, so a change is never reported
N(FindFirstChangeNotificationW) { Object *o; host_lock(); uint32_t h = ko_new(K_EVENT, &o); o->manual = 1; host_unlock(); STD_RET(3, h); }
N(FindNextChangeNotification) { STD_RET(1, 1); }

// ---- drives
N(GetLogicalDrives) { STD_RET(0, 4); }
N(GetDriveTypeA) { const char *p = ARG(0) ? PTR(ARG(0)) : "C"; STD_RET(1, !*p || toupper((uint8_t)*p) == 'C' || *p == '\\' ? 3 : 1); }
N(GetDiskFreeSpaceExA)
{
    for (int i = 1; i < 4; i++) if (ARG(i)) wr64(c->mem, ARG(i), i == 2 ? 64ull << 30 : 16ull << 30);
    STD_RET(4, 1);
}
static uint32_t volume(Cpu *c, int wide)
{
    if (ARG(1) && ARG(2)) { if (wide) from_utf8(c->mem, ARG(1), ARG(2), "SPORE"); else snprintf(PTR(ARG(1)), ARG(2), "SPORE"); }
    if (ARG(3)) wr32(c->mem, ARG(3), 0x53504f52);
    if (ARG(4)) wr32(c->mem, ARG(4), 255);
    if (ARG(5)) wr32(c->mem, ARG(5), 6);
    if (ARG(6) && ARG(7)) { if (wide) from_utf8(c->mem, ARG(6), ARG(7), "NTFS"); else snprintf(PTR(ARG(6)), ARG(7), "NTFS"); }
    return 1;
}
N(GetVolumeInformationA) { STD_RET(8, volume(c, 0)); }
N(GetVolumeInformationW) { STD_RET(8, volume(c, 1)); }
N(GetVolumePathNameW) { from_utf8(c->mem, ARG(1), ARG(2), "C:\\"); STD_RET(3, 1); }

static void stat_struct(Cpu *c, int wide)            // struct _stat64i32
{
    char f[PATH_MAX_];
    HostStat st;
    uint32_t p = ARG(1);
    arg_path(c, 0, wide, f);
    if (stat_path(f, &st)) CDECL_RET(-1);
    memset(PTR(p), 0, 48);
    wr32(c->mem, p, 2); wr16(c->mem, p + 6, st.dir ? 0x41ff : 0x81b6); wr16(c->mem, p + 8, 1); wr32(c->mem, p + 16, 2);
    wr32(c->mem, p + 20, st.size);
    for (int i = 0; i < 3; i++) wr64(c->mem, p + 24 + 8 * i, st.mtime);
    CDECL_RET(0);
}
N(_stat64i32) { stat_struct(c, 0); }
N(_wstat64i32) { stat_struct(c, 1); }

// ---- FILE streams: a 32-byte guest block whose first word is a slot number; 1 to 3 are the standard streams
typedef struct { int fd, used, append, eof, err; uint64_t pos; char *remove; } Stream;
static Stream streams[256];
static uint32_t iob;
static Stream *stream(Cpu *c, uint32_t f) { uint32_t k = rd32(c->mem, f); return k && k < 256 && streams[k].used ? &streams[k] : NULL; }
static uint32_t new_stream(Cpu *c, int fd, int append, const char *remove)
{
    uint32_t f = 0;
    host_lock();
    for (uint32_t k = 4; k < 256; k++)
        if (!streams[k].used) {
            streams[k] = (Stream){.fd = fd, .used = 1, .append = append, .remove = remove ? strdup(remove) : NULL};
            f = gm_alloc(32);
            wr32(c->mem, f, k);
            break;
        }
    host_unlock();
    return f;
}
N(__iob_func)
{
    host_lock();
    if (!iob) { iob = rt_static(NULL, 96); for (int i = 0; i < 3; i++) wr32(c->mem, iob + 32 * i, i + 1); }
    host_unlock();
    CDECL_RET(iob);
}
uint8_t *rt_load_file(Cpu *c, int arg, int wide, uint32_t *size)
{
    char full[1024], h[1024];
    arg_path(c, arg, wide, full);
    int fd = host_path(full, h) ? host_open(h, 0) : -1;
    if (fd < 0) return NULL;
    int64_t n = host_fsize(fd);
    uint8_t *p = n > 0 && n < 1 << 24 ? malloc(n) : NULL;
    if (p && host_pread(fd, p, n, 0) != n) { free(p); p = NULL; }
    host_close(fd);
    *size = n;
    return p;
}
N(fopen)
{
    char f[PATH_MAX_], h[PATH_MAX_];
    const char *m = PTR(ARG(1));
    arg_path(c, 0, 0, f);
    int plus = strchr(m, '+') != NULL, w = *m != 'r' || plus;
    if (!host_path(f, h) || (w && strncmp(h, "user", 4))) CDECL_RET(0);
    int fd = host_open(h, (w ? HF_WRITE : 0) | (*m != 'r' ? HF_CREATE : 0) | (*m == 'w' ? HF_TRUNC : 0));
    if (fd < 0) CDECL_RET(0);
    logf_("fopen %s %s", h, m);
    CDECL_RET(new_stream(c, fd, *m == 'a', NULL));
}
N(tmpfile)
{
    static int count;
    char h[64];
    host_mkdir("user/AppData"); host_mkdir("user/AppData/Local"); host_mkdir("user/AppData/Local/Temp");
    snprintf(h, sizeof h, "user/AppData/Local/Temp/tmpfile%d", __atomic_fetch_add(&count, 1, __ATOMIC_SEQ_CST));
    int fd = host_open(h, HF_WRITE | HF_CREATE | HF_TRUNC);
    CDECL_RET(fd < 0 ? 0 : new_stream(c, fd, 0, h));
}
N(fclose)
{
    Stream *s = stream(c, ARG(0));
    if (!s) CDECL_RET(-1);
    host_close(s->fd);
    if (s->remove) { host_remove(s->remove); free(s->remove); }
    gm_free(ARG(0));
    s->used = 0;
    CDECL_RET(0);
}
static uint32_t stream_write(Cpu *c, uint32_t f, const char *p, uint32_t n)
{
    uint32_t k = rd32(c->mem, f);
    if (k == 2 || k == 3) { logf_("%s: %.*s", k == 2 ? "stdout" : "stderr", (int)n, p); return n; }
    Stream *s = stream(c, f);
    if (!s) return 0;
    if (s->append) s->pos = host_fsize(s->fd);
    int64_t r = host_pwrite(s->fd, p, n, s->pos);
    if (r < 0) { s->err = 1; return 0; }
    s->pos += r;
    return r;
}
N(fwrite) { uint32_t n = ARG(1) * ARG(2); CDECL_RET(n ? stream_write(c, ARG(3), PTR(ARG(0)), n) / ARG(1) : 0); }
N(fputs) { const char *p = PTR(ARG(0)); stream_write(c, ARG(1), p, strlen(p)); CDECL_RET(0); }
N(fread)
{
    Stream *s = stream(c, ARG(3));
    uint32_t n = ARG(1) * ARG(2);
    if (!s || !n) CDECL_RET(0);
    int64_t r = host_pread(s->fd, PTR(ARG(0)), n, s->pos);
    if (r < 0) { s->err = 1; r = 0; }
    if (r < n) s->eof = 1;
    s->pos += r;
    CDECL_RET(r / ARG(1));
}
N(fgets)
{
    Stream *s = stream(c, ARG(2));
    int size = ARG(1), n = 0;
    if (!s || size < 1) CDECL_RET(0);
    char *b = PTR(ARG(0));
    int64_t r = host_pread(s->fd, b, size - 1, s->pos);
    if (r <= 0) { s->eof = 1; CDECL_RET(0); }
    char *e = memchr(b, '\n', r);
    n = e ? e + 1 - b : r;
    if (!e && n < size - 1) s->eof = 1;
    s->pos += n;
    b[n] = 0;
    if (e && n > 1 && b[n - 2] == '\r') { b[n - 2] = '\n'; b[n - 1] = 0; }
    CDECL_RET(ARG(0));
}
N(fseek)
{
    Stream *s = stream(c, ARG(0));
    if (!s) CDECL_RET(-1);
    int64_t p = (int32_t)ARG(1) + (ARG(2) == 0 ? 0 : ARG(2) == 1 ? (int64_t)s->pos : host_fsize(s->fd));
    if (p < 0) CDECL_RET(-1);
    s->pos = p;
    s->eof = 0;
    CDECL_RET(0);
}
N(ftell) { Stream *s = stream(c, ARG(0)); CDECL_RET(s ? s->pos : -1); }
N(feof) { Stream *s = stream(c, ARG(0)); CDECL_RET(s && s->eof); }
N(ferror) { Stream *s = stream(c, ARG(0)); CDECL_RET(s && s->err); }
N(fflush) { CDECL_RET(0); }
static uint32_t stream_format(Cpu *c, uint32_t ap)
{
    char *b = malloc(16384);
    int n = rt_format(c, b, 16384, PTR(ARG(1)), ap);
    stream_write(c, ARG(0), b, n < 16384 ? n : 16383);
    free(b);
    return n;
}
N(fprintf) { CDECL_RET(stream_format(c, c->esp + 12)); }
N(vfprintf) { CDECL_RET(stream_format(c, ARG(2))); }

const Native natives_files[] = {
    E(MultiByteToWideChar), E(WideCharToMultiByte), E(GetModuleFileNameA), E(GetModuleFileNameW), E(GetCurrentDirectoryA), E(GetTempPathW),
    E(GetWindowsDirectoryW), E(GetSystemDirectoryW), E(GetLongPathNameW), E(GetFullPathNameA), E(GetFullPathNameW), E(_wgetcwd), E(_wgetdcwd),
    E(_getdrive), E(SHGetFolderPathW), E(CreateFileW), E(CreateFileA), E(ReadFile), E(WriteFile), E(SetFilePointer), E(SetEndOfFile),
    E(GetFileSize), E(FlushFileBuffers), E(GetFileType), E(CancelIo), E(DeviceIoControl), E(GetStdHandle), E(GetFileAttributesW),
    E(SetFileAttributesW), E(CreateDirectoryW), E(CreateDirectoryA), E(DeleteFileW), E(DeleteFileA), E(RemoveDirectoryW), E(RemoveDirectoryA),
    E(CopyFileW), E(MoveFileA), E(MoveFileExW), E(FindFirstFileW), E(FindFirstFileA), E(FindNextFileW), E(FindNextFileA),
    E(FindFirstChangeNotificationW), E(FindNextChangeNotification),
    E(GetLogicalDrives), E(GetDriveTypeA), E(GetDiskFreeSpaceExA), E(GetVolumeInformationA), E(GetVolumeInformationW), E(GetVolumePathNameW),
    E(_stat64i32), E(_wstat64i32), E(__iob_func), E(fopen), E(tmpfile), E(fclose), E(fwrite), E(fputs), E(fread), E(fgets), E(fseek),
    E(ftell), E(feof), E(ferror), E(fflush), E(fprintf), E(vfprintf), {0, 0}};
