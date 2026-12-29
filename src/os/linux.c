//! Linux's src/os/os.h, and Android's, whose C library has less of it and whose apps may make fewer system calls.

#include "posix.c"
#include "elf.c"
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdlib.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#ifdef __ANDROID__
#include <android/set_abort_message.h>
#include <sys/system_properties.h>
#endif
#include <sys/ucontext.h>
#include <unistd.h>

#ifdef __ANDROID__
void bober_os_report(const char *why) { android_set_abort_message(why); }  // which logcat shows with the crash, too
#else
void bober_os_report(const char *why) {}  // stderr it is
#endif

int bober_os_queue(void) { return epoll_create1(EPOLL_CLOEXEC); }

int bober_os_watch(int q, int fd, int how) {
  struct epoll_event e = {EPOLLIN | EPOLLOUT | EPOLLET, {.fd = fd}};
  return epoll_ctl(q, how == ADD ? EPOLL_CTL_ADD : how == MOD ? EPOLL_CTL_MOD : EPOLL_CTL_DEL, fd, &e);
}

int bober_os_watch_in(int q, int fd) {
  struct epoll_event e = {EPOLLIN, {.fd = fd}};
  return epoll_ctl(q, EPOLL_CTL_ADD, fd, &e);
}

int bober_os_watch_child(int q, int pid) {
#if defined(SYS_pidfd_open) && !defined(__ANDROID__)
  int fd = syscall(SYS_pidfd_open, pid, 0);
  if (fd >= 0) {
    struct epoll_event e = {EPOLLIN, {.fd = ~fd}};  // negative to distinguish it from what else is watched
    if (!epoll_ctl(q, EPOLL_CTL_ADD, fd, &e)) return fd;
    close(fd);
  }
#endif
  return -1;
}

void bober_os_unwatch_child(int q, int fd) { bober_os_watch(q, fd, DEL), close(fd); }

int bober_os_wait(int q, bober_event *to, int n, long ms) {
  struct epoll_event e[256];
  int k = epoll_wait(q, e, n < 256 ? n : 256, ms);
  if (k < 0) return errno == EINTR ? 0 : -1;
  for (int i = 0; i < k; i++) {
    int fd = e[i].data.fd, ends = e[i].events & (EPOLLHUP | EPOLLERR);
    to[i] = fd < 0 ? (bober_event){~fd, ENDED}
                   : (bober_event){fd, (e[i].events & EPOLLIN || ends ? READS : 0) |
                                           (e[i].events & EPOLLOUT || ends ? WRITES : 0)};
  }
  return k;
}

#ifdef __ANDROID__  // whose C library has statx and copy_file_range only since API 30 and 34
int bober_os_stat(const char *path, bool link, bober_info *to) {
  return fstatat(AT_FDCWD, path, (struct stat *)to, link ? AT_SYMLINK_NOFOLLOW : 0);
}
bober_stat bober_os_info(const bober_info *of) {
  const struct stat *s = (const struct stat *)of;
  return (bober_stat){0, s->st_size, bober_ns(s->st_mtim.tv_sec, s->st_mtim.tv_nsec),
                      bober_ns(s->st_atim.tv_sec, s->st_atim.tv_nsec), 0, bober_kind(s->st_mode), s->st_mode & 07777,
                      s->st_dev, s->st_ino, s->st_nlink, s->st_blocks};
}
int64_t bober_os_copy(int fd, int to, int64_t at, int64_t end) { return at; }
#else
int bober_os_stat(const char *path, bool link, bober_info *to) {
  return statx(AT_FDCWD, path, link ? AT_SYMLINK_NOFOLLOW : 0, STATX_BASIC_STATS | STATX_BTIME, (struct statx *)to);
}
bober_stat bober_os_info(const bober_info *of) {
  const struct statx *x = (const struct statx *)of;
  return (bober_stat){0, x->stx_size, bober_ns(x->stx_mtime.tv_sec, x->stx_mtime.tv_nsec),
                      bober_ns(x->stx_atime.tv_sec, x->stx_atime.tv_nsec),
                      x->stx_mask & STATX_BTIME ? bober_ns(x->stx_btime.tv_sec, x->stx_btime.tv_nsec) : 0,
                      bober_kind(x->stx_mode), x->stx_mode & 07777, makedev(x->stx_dev_major, x->stx_dev_minor),
                      x->stx_ino, x->stx_nlink, x->stx_blocks};
}
int64_t bober_os_copy(int fd, int to, int64_t at, int64_t end) {
  for (off_t from = at, o = at; at < end; at = from)
    if (copy_file_range(fd, &from, to, &o, end - at, 0) <= 0) break;
  return at;
}
#endif

bool bober_os_clone(int fd, const char *path) {
  int to = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
  bool cloned = to >= 0 && ioctl(to, FICLONE, fd) == 0;
  if (to >= 0) close(to);
  return cloned;
}

long bober_os_write(int fd, const void *buf, unsigned long n) {
  sigset_t broken, was, now;
  sigemptyset(&broken), sigaddset(&broken, SIGPIPE), sigpending(&now);
  bool mine = !sigismember(&now, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &broken, &was);
  long r = write(fd, buf, n);
  int e = errno, got;
  // It comes to the thread that wrote, but not where the app ignores it.
  if (r < 0 && e == EPIPE && mine && !sigpending(&now) && sigismember(&now, SIGPIPE)) sigwait(&broken, &got);
  pthread_sigmask(SIG_SETMASK, &was, 0), errno = e;
  return r;
}

const char *bober_os_exe(void) { return "/proc/self/exe"; }

#ifdef __ANDROID__
const char *bober_os_tz(void) {
  static _Thread_local char name[PROP_VALUE_MAX];
  return __system_property_get("persist.sys.timezone", name) > 0 ? name : 0;
}
#else
const char *bober_os_tz(void) { return 0; }
#endif

int bober_os_threads(void) {
  char b[4096], *p;
  int fd = open("/proc/self/status", O_RDONLY);
  long k = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
  close(fd);
  return k > 0 && (b[k] = 0, p = strstr(b, "Threads:")) ? atoi(p + 8) : 0;
}

long bober_os_entropy(void *p, long n) {  // 256 bytes at a time, the most getentropy takes
  for (long i = 0; i < n; i += 256) if (getentropy((char *)p + i, n - i < 256 ? n - i : 256)) return -errno;
  return 0;
}

bober_at bober_os_at(void *c) {
  ucontext_t *u = c;
#if defined(__aarch64__)
  return (bober_at){u->uc_mcontext.pc, u->uc_mcontext.sp, u->uc_mcontext.regs[29], u->uc_mcontext.regs[30]};
#else
  return (bober_at){u->uc_mcontext.gregs[REG_RIP], u->uc_mcontext.gregs[REG_RSP], u->uc_mcontext.gregs[REG_RBP], 0};
#endif
}

bool bober_os_denied(int sig, const siginfo_t *info) { return sig == SIGSEGV && info->si_code == SEGV_ACCERR; }

/// What the file at path starts with, up to n - 1 bytes of it, ended by a NUL, in to: whether it is there.
static bool starts(const char *path, char *to, int n) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  long k = read(fd, to, n - 1);
  close(fd);
  to[k > 0 ? k : 0] = 0;
  return k > 0;
}

/// The least of the system's memory and the limits, "max" if none, of the process's cgroup and those it is in, as a
/// container or a service has: of version 2, or where a container sees it as its root, version 1.
int64_t bober_os_memory(void) {
  char own[1024], path[1100], b[32];
  int64_t least = physical();
  char *in = starts("/proc/self/cgroup", own, sizeof own) ? strstr(own, "0::/") : 0;
  if (in) in += 3, in[strcspn(in, "\n")] = 0;
  for (char *up; in; in = up ? (*up = 0, in) : 0) {
    snprintf(path, sizeof path, "/sys/fs/cgroup%s/memory.max", in);
    int64_t n = starts(path, b, sizeof b) ? strtoll(b, 0, 10) : 0;
    if (n > 0 && n < least) least = n;
    up = strrchr(in, '/');
  }
  int64_t n = starts("/sys/fs/cgroup/memory/memory.limit_in_bytes", b, sizeof b) ? strtoll(b, 0, 10) : 0;
  return n > 0 && n < least ? n : least;
}

void bober_os_undumped(void *p, size_t size) {
  uintptr_t page = sysconf(_SC_PAGESIZE), from = ((uintptr_t)p + page - 1) & -page, to = ((uintptr_t)p + size) & -page;
  if (from < to) madvise((void *)from, to - from, MADV_DONTDUMP);
}

void bober_os_huge(void *p, size_t size, bool huge) { madvise(p, size, huge ? MADV_HUGEPAGE : MADV_NOHUGEPAGE); }
