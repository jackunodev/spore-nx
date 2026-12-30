// Stand-in for libnx: a card in memory with the rules files_nx.c relies on. Only for tools/filetest.sh.
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t Result, u32; typedef uint64_t u64; typedef int64_t s64;
#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)
#define FS_MAX_PATH 0x301
typedef struct { pthread_mutex_t m; int made; } Mutex;
extern pthread_mutex_t mock_make;
static inline void mutexLock(Mutex *m) { if (!__atomic_load_n(&m->made, __ATOMIC_ACQUIRE)) { pthread_mutex_lock(&mock_make); if (!m->made) { pthread_mutex_init(&m->m, 0); __atomic_store_n(&m->made, 1, __ATOMIC_RELEASE); } pthread_mutex_unlock(&mock_make); } pthread_mutex_lock(&m->m); }
static inline void mutexUnlock(Mutex *m) { pthread_mutex_unlock(&m->m); }
typedef struct { int x; } FsFileSystem;
typedef struct { int node, mode; } FsFile;
typedef struct { int x; } FsDir;
typedef enum { FsDirEntryType_Dir, FsDirEntryType_File } FsDirEntryType;
typedef struct { char name[FS_MAX_PATH]; int type; s64 file_size; } FsDirectoryEntry;
typedef struct { u64 created, modified, accessed; uint8_t is_valid; } FsTimeStampRaw;
enum { FsOpenMode_Read = 1, FsOpenMode_Write = 2, FsOpenMode_Append = 4, FsReadOption_None = 0, FsWriteOption_None = 0, FsDirOpenMode_ReadDirs = 1, FsDirOpenMode_ReadFiles = 2 };
Result fsFsOpenFile(FsFileSystem *, const char *, u32, FsFile *);
Result fsFsCreateFile(FsFileSystem *, const char *, s64, u32);
Result fsFsDeleteFile(FsFileSystem *, const char *);
Result fsFsRenameFile(FsFileSystem *, const char *, const char *);
Result fsFsGetEntryType(FsFileSystem *, const char *, FsDirEntryType *);
Result fsFileGetSize(FsFile *, s64 *);
Result fsFileSetSize(FsFile *, s64);
Result fsFileRead(FsFile *, s64, void *, u64, u32, u64 *);
Result fsFileWrite(FsFile *, s64, const void *, u64, u32);
Result fsFileFlush(FsFile *);
void fsFileClose(FsFile *);
static inline Result fsFsGetFileTimeStampRaw(FsFileSystem *f, const char *p, FsTimeStampRaw *t) { (void)f; (void)p; (void)t; return 1; }
static inline Result fsFsCreateDirectory(FsFileSystem *f, const char *p) { (void)f; (void)p; return 1; }
static inline Result fsFsDeleteDirectory(FsFileSystem *f, const char *p) { (void)f; (void)p; return 1; }
static inline Result fsFsRenameDirectory(FsFileSystem *f, const char *p, const char *q) { (void)f; (void)p; (void)q; return 1; }
static inline Result fsFsOpenDirectory(FsFileSystem *f, const char *p, u32 m, FsDir *d) { (void)f; (void)p; (void)m; (void)d; return 1; }
static inline Result fsDirRead(FsDir *d, s64 *n, size_t k, FsDirectoryEntry *e) { (void)d; (void)k; (void)e; *n = 0; return 0; }
static inline void fsDirClose(FsDir *d) { (void)d; }
