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
#include <uuid/uuid.h>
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

const char *bober_os_tz(void) { return 0; }

int bober_os_threads(void) {
  thread_act_array_t list;
  mach_msg_type_number_t n;
  if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return 0;
  for (mach_msg_type_number_t i = 0; i < n; i++) mach_port_deallocate(mach_task_self(), list[i]);
  vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof *list);
  return n;
}

long bober_os_entropy(void *p, long n) { return arc4random_buf(p, n), 0; }

bober_at bober_os_at(void *c) {
  ucontext_t *u = c;
#if defined(__aarch64__)
  return (bober_at){u->uc_mcontext->__ss.__pc, u->uc_mcontext->__ss.__sp, u->uc_mcontext->__ss.__fp, u->uc_mcontext->__ss.__lr};
#else
  return (bober_at){u->uc_mcontext->__ss.__rip, u->uc_mcontext->__ss.__rsp, u->uc_mcontext->__ss.__rbp, 0};
#endif
}

bool bober_os_denied(int sig, const siginfo_t *info) { return sig == SIGBUS; }

/// A write going on, to a file that is not to raise SIGPIPE until the last of them to it is over; unless set, as it did
/// not before either.
typedef struct Writing { struct Writing *next; int fd; bool set; } Writing;
static Writing *writing;
static pthread_mutex_t writes = PTHREAD_MUTEX_INITIALIZER;

static Writing *writing_to(int fd) {
  Writing *w = writing;
  while (w && w->fd != fd) w = w->next;
  return w;
}

long bober_os_write(int fd, const void *buf, unsigned long n) {
  // SIGPIPE comes to the process, on any thread, so masking it here does not do. A socket has this from the start.
  pthread_mutex_lock(&writes);
  Writing *other = writing_to(fd);
  Writing own = {writing, fd, other ? other->set : !fcntl(fd, F_GETNOSIGPIPE) && !fcntl(fd, F_SETNOSIGPIPE, 1)};
  writing = &own;
  pthread_mutex_unlock(&writes);
  long r = write(fd, buf, n);
  int e = errno;
  pthread_mutex_lock(&writes);
  Writing **at = &writing;
  while (*at != &own) at = &(*at)->next;
  *at = own.next;
  if (own.set && !writing_to(fd)) fcntl(fd, F_SETNOSIGPIPE, 0);
  pthread_mutex_unlock(&writes);
  errno = e;
  return r;
}

void bober_os_stay(void) {  // ld has no flag for it, as -z nodelete
  Dl_info info;
  if (dladdr((void *)bober_os_stay, &info)) dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NODELETE | RTLD_LAZY);
}

int64_t bober_os_memory(void) { return physical(); }

void bober_os_undumped(void *p, size_t size) {}  // it dumps no core by default

void bober_os_huge(void *p, size_t size, bool huge) {}  // it pages the heap as it will

int bober_os_debug_open(size_t *at) { return -1; }

/// Nothing: a crash report has the system's own texts only, not even Swift's of a fatalError, as of macOS 27.
void bober_os_report(const char *why) {}

bober_debug bober_os_debug(bober_data image, bober_symbol *found, void *to) {
  bober_debug debug = {0};
  // The incremental launcher supplies the image file. For a standalone binary or framework
  // only the loaded Mach-O header is needed to identify the image and its code addresses.
  Dl_info info;
  if (!dladdr((void *)bober_os_debug, &info)) return debug;
  const bool loaded = !image.bytes;
  if (loaded) {
    const struct mach_header_64 *base = info.dli_fbase;
    snprintf(debug.image, sizeof debug.image, "%p", info.dli_fbase);
    image = (bober_data){(const uint8_t *)base, sizeof *base + base->sizeofcmds};
  }
  const struct mach_header_64 *header = (const struct mach_header_64 *)image.bytes;
  if (image.size < sizeof *header || header->magic != MH_MAGIC_64) return debug;
  debug.slide = (uintptr_t)info.dli_fbase;
  size_t offset = sizeof *header;
  for (unsigned index = 0; index < header->ncmds; index++) {
    const struct load_command *command = (const struct load_command *)bober_slice(image, offset, sizeof *command).bytes;
    if (!command || command->cmdsize < sizeof *command) break;
    bober_data data = bober_slice(image, offset, command->cmdsize);
    offset += command->cmdsize;
    if (command->cmd == LC_SEGMENT_64 && data.size >= sizeof(struct segment_command_64)) {
      const struct segment_command_64 *segment = (const struct segment_command_64 *)data.bytes;
      if (!strncmp(segment->segname, "__TEXT", 16)) {
        debug.slide -= segment->vmaddr;
        if (loaded) debug.text = (bober_data){info.dli_fbase, segment->vmsize};
      }
      if (loaded) continue;
      const struct section_64 *sections = (const struct section_64 *)(segment + 1);
      if (segment->nsects > (data.size - sizeof *segment) / sizeof *sections) break;
      for (unsigned part = 0; part < segment->nsects; part++) {
        const struct section_64 *section = &sections[part];
        bober_data bytes = bober_slice(image, section->offset, section->size);
        if (!strncmp(section->sectname, "__debug_line", 16)) debug.lines = bytes;
        if (!strncmp(section->sectname, "__debug_line_str", 16)) debug.strings = bytes;
      }
    } else if (loaded && command->cmd == LC_UUID && data.size >= sizeof(struct uuid_command)) {
      uuid_string_t uuid;
      uuid_unparse_lower(((const struct uuid_command *)command)->uuid, uuid);
      snprintf(debug.image, sizeof debug.image, "%p UUID %s", info.dli_fbase, uuid);
    } else if (!loaded && command->cmd == LC_SYMTAB && data.size >= sizeof(struct symtab_command)) {
      const struct symtab_command *table = (const struct symtab_command *)data.bytes;
      bober_data strings = bober_slice(image, table->stroff, table->strsize);
      const struct nlist_64 *symbols = (const struct nlist_64 *)bober_slice(image, table->symoff,
          table->nsyms * sizeof *symbols).bytes;
      if (symbols) for (unsigned sym = 0; sym < table->nsyms; sym++)
        if (!(symbols[sym].n_type & N_STAB) && (symbols[sym].n_type & N_TYPE) == N_SECT)
          found(to, symbols[sym].n_value + debug.slide, bober_text(strings, symbols[sym].n_un.n_strx));
    }
  }
  return debug;
}
