//! The memory of src/os/os.h by mmap, a part of each kernel's file.

#include "os.h"
#include <sys/mman.h>

#ifndef MAP_NORESERVE  // FreeBSD, which sets no memory aside for a mapping
#define MAP_NORESERVE 0
#endif

static void *map(void *at, size_t size, int flags) {
  void *p = mmap(at, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | flags, -1, 0);
  return p == MAP_FAILED ? 0 : p;
}

void *bober_os_reserve(size_t size) { return map(0, size, 0); }
void bober_os_renew(void *p, size_t size) { map(p, size, MAP_FIXED); }
void bober_os_release(void *p, size_t size) { munmap(p, size); }
int bober_os_protect(void *p, size_t size, bool read) { return mprotect(p, size, read ? PROT_READ : PROT_NONE); }
