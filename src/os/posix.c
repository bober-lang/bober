//! What src/os/os.h has that the kernels share, a part of each one's file: memory by mmap, and spawning.

#include "os.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_NORESERVE  // FreeBSD, which sets no memory aside for a mapping
#define MAP_NORESERVE 0
#endif

static void *map(void *at, size_t size, int flags) {
  void *p = mmap(at, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | flags, -1, 0);
  return p == MAP_FAILED ? 0 : p;
}

void *bober_os_reserve(size_t size) { return map(0, size, 0); }
void bober_os_renew(void *p, size_t size) {
  if (map(p, size, MAP_FIXED)) return;
#ifdef __linux__
  // As once the process has as many mappings as it may, 65530 by default. Memory of the heap's own is given back without
  // mapping it anew. That of a file, which madvise would give the file's content again, is what MADV_FREE refuses: the
  // file's mapping goes as a whole, so that there is room for one again.
  if (!madvise(p, size, MADV_FREE) && !madvise(p, size, MADV_DONTNEED)) return;
  if (!munmap(p, size) && map(p, size, MAP_FIXED_NOREPLACE) == p) return;
#else
  // What was there may be a file, mapped to be read.
  if (!mprotect(p, size, PROT_READ | PROT_WRITE)) {
    memset(p, 0, size);
    return;
  }
#endif
  char why[256];
  snprintf(why, sizeof why, "gc: could not clear freed memory: %s", strerror(errno));
  bober_die(why);
}
void bober_os_release(void *p, size_t size) { munmap(p, size); }
static int64_t physical(void) {
  long n = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
  return n > 0 && size > 0 ? (int64_t)n * size : 0;
}
int bober_os_protect(void *p, size_t size, bool read) { return mprotect(p, size, read ? PROT_READ : PROT_NONE); }

int bober_os_spawn_in(posix_spawn_file_actions_t *a, const char *path) {
#if defined(__ANDROID__) || defined(__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__)
  return ENOTSUP;  // Android has it since API 34; iOS spawns nothing
#else
  return posix_spawn_file_actions_addchdir_np(a, path);
#endif
}
