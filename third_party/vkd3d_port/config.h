/* Hand-written instead of running configure; one file for devkitA64 (newlib) and llvm-mingw. */
#define HAVE_ATOMIC_EXCHANGE_N 1
#define HAVE_BUILTIN_ADD_OVERFLOW 1
#define HAVE_BUILTIN_CLZ 1
#define HAVE_BUILTIN_CTZ 1
#define HAVE_BUILTIN_POPCOUNT 1
#define HAVE_SYNC_ADD_AND_FETCH 1
#define HAVE_SYNC_BOOL_COMPARE_AND_SWAP 1
#ifdef _WIN32
#define HAVE__STRTOF_L 1
#else
#define HAVE_STRTOF_L 1
#define HAVE_PTHREAD_H 1
#endif
#define PACKAGE_VERSION "2.1"
#define VKD3D_VCS_ID ""
