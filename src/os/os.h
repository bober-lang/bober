//! What the run time asks of the system that POSIX does not say alike everywhere: a file here for each kernel, linux.c
//! of Linux and Android, darwin.c of macOS and iOS, freebsd.c, made of the parts some share, posix.c, kqueue.c and elf.c;
//! and for each format of object files, elf.h and macho.h. All else is in src/*.c, with no #if of an operating system but
//! io.c's, which has the kernel's file.

#pragma once
#include "../rt.h"
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include "macho.h"
#else
#include "elf.h"
#endif

/// size bytes of zeros, which take memory only once written, or 0 if there are none.
void *bober_os_reserve(size_t size);
/// Makes size bytes at p, whole pages of those reserved, zeros that take no memory again, or if the system cannot, zeros
/// that do.
void bober_os_renew(void *p, size_t size);
/// Gives back what was reserved.
void bober_os_release(void *p, size_t size);
/// Has whole pages of those reserved only be read, or not even that: 0, or -1 if it cannot.
int bober_os_protect(void *p, size_t size, bool read);
/// How many bytes of memory the process may take: the system's, or less if it is limited; 0 if unknown.
int64_t bober_os_memory(void);
/// Asks for huge pages at p, or for none, where the system can be asked.
void bober_os_huge(void *p, size_t size, bool huge);
/// Leaves the whole pages within the size bytes at p out of a core dump, where the system can be asked.
void bober_os_undumped(void *p, size_t size);

/// A queue of events, or -1.
int bober_os_queue(void);
/// Has queue q watch fd edge-triggered both ways (ADD), look at it again (MOD), or forget it (DEL): 0, or -1 if it
/// cannot, as epoll cannot a file.
enum { ADD, MOD, DEL };
int bober_os_watch(int q, int fd, int how);
/// Has q say that fd can be read for as long as it can.
int bober_os_watch_in(int q, int fd);
/// Has q say once that child pid ended: what names it to the next and in its event, or -1 if it cannot.
int bober_os_watch_child(int q, int pid);
void bober_os_unwatch_child(int q, int id);
/// What q says of fd id, or that the child id names ended.
typedef struct { int id; enum { READS = 1, WRITES = 2, ENDED = 4 } what; } bober_event;
/// Up to n events, waiting up to ms for one, -1 for no limit: how many, 0 once interrupted.
int bober_os_wait(int q, bober_event *to, int n, long ms);

/// Has the program spawned with a run in the directory path: 0 or an errno, ENOTSUP where it cannot.
int bober_os_spawn_in(posix_spawn_file_actions_t *a, const char *path);

/// What the kernel says of a file, which only the kernel's file here reads, room for struct statx and any struct stat.
typedef struct { int64_t words[32]; } bober_info;
int bober_os_stat(const char *path, bool link, bober_info *to);
bober_stat bober_os_info(const bober_info *of);

/// Makes the file path of the bytes of fd by sharing its blocks: whether it could. If not, path may be there, empty.
bool bober_os_clone(int fd, const char *path);
/// Copies fd's bytes from at to end into to within the kernel: how far it came, the rest to be copied by hand.
int64_t bober_os_copy(int fd, int to, int64_t at, int64_t end);

/// A path of the running program's file.
const char *bober_os_exe(void);
/// How many threads the process has, 0 if unknown.
int bober_os_threads(void);
/// The time zone's name in the tz database, where the system keeps that rather than a file of the zone, else 0.
const char *bober_os_tz(void);
/// Fills p's n bytes from the system's random source: 0, or -errno.
long bober_os_entropy(void *p, long n);
/// Where the ucontext_t a signal handler is given was: the instruction, the stack and frame pointers, and arm64's link
/// register, 0 on x86-64.
typedef struct { uintptr_t pc, sp, fp, lr; } bober_at;
bober_at bober_os_at(void *context);
/// Whether signal sig is of an access that its page, though there, does not allow, as a write to constants.
bool bober_os_denied(int sig, const siginfo_t *info);

static inline const char *bober_kind(unsigned mode) {
  return S_ISREG(mode) ? "file" : S_ISDIR(mode) ? "directory" : S_ISLNK(mode) ? "symlink" : "other";
}
static inline int64_t bober_ns(int64_t s, int64_t n) { return s * 1000000000 + n; }

// The program's debug info, for traces (src/trace.h).

typedef struct { const uint8_t *bytes; size_t size; } bober_data;
typedef struct {
  bober_data lines, strings;
  uintptr_t slide;
  // Of an image without lines, as a Mach-O file, whose DWARF is not linked in, or a stripped ELF one: its loaded code,
  // whose PCs a trace has then, less base, to look up by the unstripped one; and which image that is.
  bober_data text;
  uintptr_t base;
  char image[128];
} bober_debug;

static inline bober_data bober_slice(bober_data data, size_t offset, size_t size) {
  if (offset > data.size || size > data.size - offset) return (bober_data){0};
  return (bober_data){data.bytes + offset, size};
}

static inline const char *bober_text(bober_data data, size_t offset) {
  if (offset >= data.size || !memchr(data.bytes + offset, 0, data.size - offset)) return 0;
  return (const char *)data.bytes + offset;
}

/// Given to, a symbol of a function: its address as loaded, and its name, 0 if malformed.
typedef void bober_symbol(void *to, uintptr_t start, const char *name);
/// Opens the file of the program or library this is linked in, to map for its traces, and sets at to where it starts in
/// there, as a library may lie in an app's package: -1 to read what is loaded.
int bober_os_debug_open(size_t *at);
/// Where the DWARF lines and their strings are in image, the running program's file or the image's this is linked in,
/// and how far it is loaded from its addresses; calls found with to and each function's symbol.
bober_debug bober_os_debug(bober_data image, bober_symbol *found, void *to);

/// write, but one to what nobody reads any more fails without SIGPIPE, whatever an app does at that.
long bober_os_write(int fd, const void *buf, unsigned long n);

/// Whether this is a library's run time, in a process that is an app's (src/io.c); set by bober_init before all else.
extern bool bober_library;
/// Tells why the process cannot go on, on stderr, and ends it (src/rt.c): by exit status 1, or an app's by SIGABRT, so
/// that the system reports it as the crash it is, with why, and the app's code at exit does not run.
_Noreturn void bober_die(const char *why);
/// bober_die of what could not be done, and errno's reason.
_Noreturn void bober_die_errno(const char *what);
/// Gives the system why the process is about to end by a signal, for its report of the crash, as an app's stderr goes
/// nowhere: once, as Android keeps the first why given. It takes no memory of malloc, as a fault may have been in there.
void bober_os_report(const char *why);
/// pthread_create, of a thread of the run time's: in an app's process no signal comes to it but of its own faults, as
/// the app's handlers may expect a thread of the app's.
int bober_thread(pthread_t *t, const pthread_attr_t *attr, void *(*f)(void *), void *arg);
/// Keeps the library this is linked in loaded for good, as its threads and handlers go on once it is started.
void bober_os_stay(void);
