//! macOS's and iOS's src/os/os.h.

#include "os.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <stdlib.h>
#include <sys/event.h>
#include <sys/ucontext.h>  // <ucontext.h> is an #error without _XOPEN_SOURCE
#include <time.h>

int bober_os_queue(void) { return kqueue(); }

int bober_os_watch(int q, int fd, int how) {  // close forgets it; adding again looks again
  struct kevent k[2];
  EV_SET(&k[0], fd, EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, 0);
  EV_SET(&k[1], fd, EVFILT_WRITE, EV_ADD | EV_CLEAR, 0, 0, 0);
  return how == DEL ? 0 : kevent(q, k, 2, 0, 0, 0);
}

int bober_os_watch_in(int q, int fd) {
  struct kevent k;
  EV_SET(&k, fd, EVFILT_READ, EV_ADD, 0, 0, 0);
  return kevent(q, &k, 1, 0, 0, 0);
}

int bober_os_watch_child(int q, int pid) {
  struct kevent k;
  EV_SET(&k, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, 0);
  return kevent(q, &k, 1, 0, 0, 0) < 0 ? -1 : pid;
}

void bober_os_unwatch_child(int q, int pid) {
  struct kevent k;
  EV_SET(&k, pid, EVFILT_PROC, EV_DELETE, 0, 0, 0);
  kevent(q, &k, 1, 0, 0, 0);
}

int bober_os_wait(int q, bober_event *to, int n, long ms) {
  struct kevent e[256];
  struct timespec t = {ms / 1000, ms % 1000 * 1000000};
  int k = kevent(q, 0, 0, e, n < 256 ? n : 256, ms < 0 ? 0 : &t);
  if (k < 0) return errno == EINTR ? 0 : -1;
  for (int i = 0; i < k; i++)
    to[i] = (bober_event){(int)e[i].ident,
                          e[i].filter == EVFILT_PROC ? ENDED : e[i].filter == EVFILT_WRITE ? WRITES : READS};
  return k;
}

int bober_os_stat(const char *path, bool link, bober_info *to) {
  return (link ? lstat : stat)(path, (struct stat *)to);
}

bober_stat bober_os_info(const bober_info *of) {
  const struct stat *s = (const struct stat *)of;
#define TIME(x) bober_ns(s->st_##x##timespec.tv_sec, s->st_##x##timespec.tv_nsec)
  return (bober_stat){0, s->st_size, TIME(m), TIME(a), TIME(birth), bober_kind(s->st_mode), s->st_mode & 07777,
                      s->st_dev, s->st_ino, s->st_nlink, s->st_blocks};
}

bool bober_os_clone(int fd, const char *path) {
  int fclonefileat(int, int, const char *, uint32_t);  // of <sys/clonefile.h>
  return fclonefileat(fd, AT_FDCWD, path, 0) == 0;
}

int64_t bober_os_copy(int fd, int to, int64_t at, int64_t end) { return at; }

/// The program's as dyld started it, rooted: not where it was moved to since.
const char *bober_os_exe(void) {
  const char *_dyld_get_image_name(uint32_t);  // of <mach-o/dyld.h>
  return _dyld_get_image_name(0);
}

int bober_os_threads(void) {
  thread_act_array_t list;
  mach_msg_type_number_t n;
  if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return 0;
  for (mach_msg_type_number_t i = 0; i < n; i++) mach_port_deallocate(mach_task_self(), list[i]);
  vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof *list);
  return n;
}

long bober_os_entropy(void *p, long n) { return arc4random_buf(p, n), 0; }

uintptr_t bober_os_sp(void *c) {
#if defined(__aarch64__)
  return ((ucontext_t *)c)->uc_mcontext->__ss.__sp;
#else
  return ((ucontext_t *)c)->uc_mcontext->__ss.__rsp;
#endif
}

bober_debug bober_os_debug(bober_data image, bober_symbol *found, void *to) {
  bober_debug debug = {0};
  const struct mach_header_64 *header = (const struct mach_header_64 *)image.bytes;
  Dl_info info;
  if (image.size < sizeof *header || header->magic != MH_MAGIC_64 || !dladdr((void *)bober_os_debug, &info))
    return debug;
  debug.slide = (uintptr_t)info.dli_fbase;
  size_t offset = sizeof *header;
  for (unsigned index = 0; index < header->ncmds; index++) {
    const struct load_command *command = (const struct load_command *)bober_slice(image, offset, sizeof *command).bytes;
    if (!command || command->cmdsize < sizeof *command) break;
    bober_data data = bober_slice(image, offset, command->cmdsize);
    offset += command->cmdsize;
    if (command->cmd == LC_SEGMENT_64 && data.size >= sizeof(struct segment_command_64)) {
      const struct segment_command_64 *segment = (const struct segment_command_64 *)data.bytes;
      if (!strncmp(segment->segname, "__TEXT", 16)) debug.slide -= segment->vmaddr;
      const struct section_64 *sections = (const struct section_64 *)(segment + 1);
      if (segment->nsects > (data.size - sizeof *segment) / sizeof *sections) break;
      for (unsigned part = 0; part < segment->nsects; part++) {
        const struct section_64 *section = &sections[part];
        bober_data bytes = bober_slice(image, section->offset, section->size);
        if (!strncmp(section->sectname, "__debug_line", 16)) debug.lines = bytes;
        if (!strncmp(section->sectname, "__debug_line_str", 16)) debug.strings = bytes;
      }
    } else if (command->cmd == LC_SYMTAB && data.size >= sizeof(struct symtab_command)) {
      const struct symtab_command *table = (const struct symtab_command *)data.bytes;
      bober_data strings = bober_slice(image, table->stroff, table->strsize);
      const struct nlist_64 *symbols = (const struct nlist_64 *)bober_slice(image, table->symoff,
          table->nsyms * sizeof *symbols).bytes;
      if (symbols) for (unsigned sym = 0; sym < table->nsyms; sym++)
        found(to, symbols[sym].n_value + debug.slide, bober_text(strings, symbols[sym].n_un.n_strx));
    }
  }
  return debug;
}
