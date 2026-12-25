//! macOS's and iOS's src/os/os.h.

#include "posix.c"
#include "kqueue.c"
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ucontext.h>  // <ucontext.h> is an #error without _XOPEN_SOURCE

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

bool bober_os_denied(int sig, const siginfo_t *info) { return sig == SIGBUS; }

void bober_os_huge(void *p, size_t size, bool huge) {}  // it pages the heap as it will

const char *bober_os_debug_path(void) { return NULL; }

bober_debug bober_os_debug(bober_data image, bober_symbol *found, void *to) {
  bober_debug debug = {0};
  // The runtime and Bober code link into the same image, possibly an app's framework.
  // Read standalone line units from loaded memory, where dyld has fixed up their PCs.
  // The incremental linker instead supplies an fd for its unmapped __DWARF sections.
  Dl_info info;
  if (!dladdr((void *)bober_os_debug, &info)) return debug;
  const bool loaded = !image.bytes;
  debug.blocks = loaded;
  if (loaded) {
    const struct mach_header_64 *base = info.dli_fbase;
    image = (bober_data){(const uint8_t *)base, sizeof *base + base->sizeofcmds};
  }
  const struct mach_header_64 *header = (const struct mach_header_64 *)image.bytes;
  if (image.size < sizeof *header || header->magic != MH_MAGIC_64) return debug;
  debug.slide = (uintptr_t)info.dli_fbase;
  bober_data linkedit = image;
  size_t linkoff = 0;
  size_t offset = sizeof *header;
  for (unsigned index = 0; index < header->ncmds; index++) {
    const struct load_command *command = (const struct load_command *)bober_slice(image, offset, sizeof *command).bytes;
    if (!command || command->cmdsize < sizeof *command) break;
    bober_data data = bober_slice(image, offset, command->cmdsize);
    offset += command->cmdsize;
    if (command->cmd == LC_SEGMENT_64 && data.size >= sizeof(struct segment_command_64)) {
      const struct segment_command_64 *segment = (const struct segment_command_64 *)data.bytes;
      if (!strncmp(segment->segname, "__TEXT", 16)) debug.slide -= segment->vmaddr;
      if (loaded && !strncmp(segment->segname, "__LINKEDIT", 16)) {
        linkedit = (bober_data){(const uint8_t *)(debug.slide + segment->vmaddr), segment->filesize};
        linkoff = segment->fileoff;
      }
      const struct section_64 *sections = (const struct section_64 *)(segment + 1);
      if (segment->nsects > (data.size - sizeof *segment) / sizeof *sections) break;
      for (unsigned part = 0; part < segment->nsects; part++) {
        const struct section_64 *section = &sections[part];
        if (loaded) {
          if (!strncmp(section->sectname, "__bober_line", 16))
            debug.lines = (bober_data){(const uint8_t *)(debug.slide + section->addr), section->size};
          continue;
        }
        bober_data bytes = bober_slice(image, section->offset, section->size);
        if (!strncmp(section->sectname, "__debug_line", 16)) debug.lines = bytes;
        if (!strncmp(section->sectname, "__debug_line_str", 16)) debug.strings = bytes;
      }
    } else if (command->cmd == LC_SYMTAB && data.size >= sizeof(struct symtab_command)) {
      const struct symtab_command *table = (const struct symtab_command *)data.bytes;
      bober_data strings = bober_slice(linkedit, table->stroff - linkoff, table->strsize);
      const struct nlist_64 *symbols = (const struct nlist_64 *)bober_slice(linkedit, table->symoff - linkoff,
          table->nsyms * sizeof *symbols).bytes;
      if (symbols) for (unsigned sym = 0; sym < table->nsyms; sym++)
        if (!(symbols[sym].n_type & N_STAB) && (symbols[sym].n_type & N_TYPE) == N_SECT)
          found(to, symbols[sym].n_value + debug.slide, bober_text(strings, symbols[sym].n_un.n_strx));
    }
  }
  return debug;
}
