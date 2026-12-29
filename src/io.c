//! The I/O of src/rt.h, through the libc of the target: the subset of POSIX that Linux and Apple's share, and
//! what src/os/os.h has for each. A fiber may wait for file I/O, a child or a socket. A call on a socket that would block
//! gives BOBER_IO_AGAIN, and bober_io_ready parks its fiber until the kernel finds the socket ready. Once no fiber is
//! ready, bober_park asks the kernel (bober_io_wait). The kernel watches a socket from its first wait until its close,
//! edge-triggered both ways, so a wait costs no system call: an edge marks it ready that way until a call on it would
//! block, and a wait that finds it marked has the kernel look again, as the edge may be stale. Without src/fiber.c, as
//! in boot, the weak bober_park below asks in place.

#define _GNU_SOURCE  // statx
#include "os/os.h"
#include "net.h"
#ifdef __APPLE__
#include "os/darwin.c"
#else
#include "os/linux.c"
#endif
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

uint64_t __attribute__((weak)) bober_self(void) { return 0; }
void __attribute__((weak)) bober_wake(uint64_t f) {}
void __attribute__((weak)) bober_wake_signaled(uint64_t f) {}
void __attribute__((weak)) bober_park(void) { bober_io_wait(); }
int __attribute__((weak)) bober_spawn_poll(void) { return 0; }
int __attribute__((weak)) bober_spawn_pending(void) { return 0; }
_Noreturn void __attribute__((weak)) bober_trap(const char *what) { abort(); }
int64_t __attribute__((weak)) bober_gc_patience(int64_t most) { return 0; }
void __attribute__((weak)) bober_gc_wait(void) {}

int64_t bober_logical = -1;
/// bober_logical, which isolates read while another moves it.
static int64_t logical(void) { return __atomic_load_n(&bober_logical, __ATOMIC_RELAXED); }
struct bober_net __attribute__((weak)) bober_net;
/// Whether tests' TCP and UDP go through their network (src/net.h), not the kernel: where they link it.
#define NETWORK (logical() >= 0 && bober_net.poll)
/// Whether fd is a socket of that network.
#define NET(fd) (NETWORK && bober_net.ready(fd, 0) >= 0)

/// Of the tests, which src/rt.c reports: the running one's directory, where it does as it likes, "" if none; the
/// regular files outside it that they read, each path ended by a NUL; and whether they did what else their results
/// may depend on.
char bober_tmp[PATH_MAX];
char *bober_reads;
long bober_nreads;
int bober_tainted;
static pthread_mutex_t test_mu = PTHREAD_MUTEX_INITIALIZER;  // of what isolates share

// A byte passed back by each test and its helpers (src/rt.c). Keep the first cause across isolates.
enum { FOREIGN = 1, PATH_UNKNOWN, WRITE_OUTSIDE, SPECIAL_FILE, READ_STDIN, METADATA, LIST, EXE, SOCKET_IO, PROCESS };

static void taint(int why) {
  int clean = 0;
  __atomic_compare_exchange_n(&bober_tainted, &clean, why, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

void bober_taint(void) { taint(FOREIGN); }

const char *bober_taint_reason(int why) {
  switch (why) {
  case FOREIGN: return "called C imported without `@Deterministic`, or awaited an isolate that trapped";
  case PATH_UNKNOWN: return "used a file whose path could not be determined";
  case WRITE_OUTSIDE: return "wrote outside its temporary directory";
  case SPECIAL_FILE: return "opened something that is not a regular file";
  case READ_STDIN: return "read standard input";
  case METADATA: return "read a file's metadata outside its temporary directory";
  case LIST: return "listed a directory outside its temporary directory";
  case EXE: return "asked for the path of its own executable";
  case SOCKET_IO: return "used a socket of the operating system";
  case PROCESS: return "started an external process";
  default: return "did something bober does not track";
  }
}

/// Whether path is outside the running test's directory, as every path is when none runs.
static int outside(const char *path) {
  size_t n = strlen(bober_tmp);
  return !n || strncmp(path, bober_tmp, n) || (path[n] && path[n] != '/') || strstr(path + n, "/..");
}

/// Taints the tests where path is outside the running one's directory.
static void reach(const char *path) { if (outside(path)) taint(WRITE_OUTSIDE); }

/// Notes, in tests, that the running test read the file at path, which is regular or none, unless it did before.
static void note(const char *path) {
  char cwd[PATH_MAX] = "", full[2 * PATH_MAX];
  if (path[0] != '/' && !getcwd(cwd, sizeof cwd)) {
    taint(PATH_UNKNOWN);
    return;
  }
  size_t n = snprintf(full, sizeof full, "%s%s%s", cwd, cwd[0] ? "/" : "", path) + 1;
  if (n > sizeof full) {  // cut, so it would name another file
    taint(PATH_UNKNOWN);
    return;
  }
  pthread_mutex_lock(&test_mu);
  long i = 0;
  while (i < bober_nreads && strcmp(bober_reads + i, full)) i += strlen(bober_reads + i) + 1;
  if (i == bober_nreads) {
    bober_reads = realloc(bober_reads, bober_nreads + n);
    memcpy(bober_reads + bober_nreads, full, n), bober_nreads += n;
  }
  pthread_mutex_unlock(&test_mu);
}

static int64_t real(void) {
  struct timespec t;
  return clock_gettime(CLOCK_MONOTONIC, &t), t.tv_sec * 1000000000 + t.tv_nsec;
}

int64_t bober_mono(void) {
  int64_t l = logical();
  return l >= 0 ? l : real();
}

/// A wait on the parked fiber's stack. The heap orders deadlines by subtest depth, time and then parking order.
/// If the deadline comes first, cancel takes the wait off its queue.
typedef struct Wait {
  uint64_t fiber;
  long deadline, at, nth, level, result;  // at: index in the heap, if a deadline is set
  void (*cancel)(struct Wait *);
  bool done;
} Wait;
typedef struct FdWait { Wait wait; int fd, write; struct FdWait *next; int64_t ahead; } FdWait;  // ahead: as a Child's
/// A descriptor's, by way, read then write: who waits, in order, and whether it was ready since a call would block;
/// whether the kernel watches it; of a pipe's end, 1 + the other while that is open here, and whether a program has it.
typedef struct {
  FdWait *waits[2];
  struct Job *tail;  // last read or write sharing this file's current offset
  void *buffer;      // unmanaged storage of a prelude readFile
  char ready[2], watched, file, regular, locked, temporary, given;
  int other;
} Fd;
/// A child's registration, kept off the stack so a trap can forget it even after unwinding the wait. If timed, its wait
/// has a deadline, set when real time was ahead of logical time by ahead.
typedef struct Child { struct Child *next; Wait *wait; pid_t pid; int id; bool timed; int64_t ahead; } Child;

typedef enum {
  FILE_SYNC, FILE_READ, FILE_WRITE, FILE_WRITE_AT, FILE_OPEN, FILE_CLASSIFY, FILE_CLOSE,
  FILE_STAT, FILE_LIST, FILE_MKDIR, FILE_REMOVE, FILE_RENAME
} FileOp;

/// Only the isolate follows wait. queued links jobs awaiting ring submission or a worker. Workers publish
/// results and access the isolate's wake flag under pool.mu, until reset withdraws the wake pipe.
typedef struct Job {
  struct Job *next, *queued, **prev;  // prev points to the link to this job once delivered
  struct Job *after;  // next in submission order, even after the caller closes the file
  Wait *wait;
  FileOp op;
  size_t len;
  off_t offset;
  int fd, wake, original, flags;
  char *path;  // copied before parking, followed by the destination for rename
  bober_info *info;
  long result;
  bool done, regular;
  bool *notified;  // worker wake pending for this isolate, only accessed under pool.mu while wake >= 0
  char data[];  // never loan the kernel or a worker a fiber's stack or shared read buffer
} Job;

typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t ready;
  Job *head, *tail;
  int workers, pending;
} Pool;
#define EMPTY_POOL {.mu = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER}
static Pool pool = EMPTY_POOL;

typedef struct Io {
  void *scratch;  // shared by reads in this isolate, including those before freeze
  Fd *fds;
  Child *children;
  Job *jobs, *completed, *delivered;
  Job *first, *last;  // worker jobs staged since the last scheduler turn
  int staged;
  bool notified;
  int polling;  // how many children the kernel cannot watch
  Wait **heap;  // the soonest deadline of the deepest level first
  long nfds, deadlines, room, waiting, until, nth, level;  // level: how deep in subtests it runs, and its spawns
  int q, wake[2], idle;  // in tests, idle: 1 till it runs again, -1 if then stalled
  int signaled;          // whether a signal came to a subscription of it since it last looked
  bool inited, spawned;
  struct Io *next;  // the next idle
} Io;

static _Thread_local Io io;  // this isolate's
// The main isolate makes its wake pipe before starting any others. A spawned isolate that ends with waits still
// outstanding hands the children back to it, so their exit statuses get collected after the fibers are gone.
static int main_wake = -1;
static Child *abandoned;
/// Held to write while a descriptor is not yet CLOEXEC, and to read while a program starts, which would inherit it.
static pthread_rwlock_t spawning = PTHREAD_RWLOCK_INITIALIZER;

/// The signals one subscribes to, by index, which std/process's Sig names in this order.
static const int signals[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGUSR1, SIGUSR2, SIGWINCH};
#define NSIGNALS (int)(sizeof signals / sizeof *signals)
#define STOPS 0xe  // SIGINT, SIGQUIT and SIGTERM: one that comes again before taken ends the process

/// A subscription of the isolate whose io it is, null if free, to the signals of mask: those of them that came and
/// none took yet, the fiber waiting for one, 0 if none, and how many took its slot, which its handle holds.
typedef struct { uint32_t mask, pending, gen; Io *io; uint64_t fiber; } Sub;
static Sub subs[64];

static void unsubscribe(Sub *s);
static int inside;  // how many signal handlers run

/// Has io say it has no queue or wake pipe yet, before the first use of either, as zeroed it would not.
static inline void ready_io(void) {
  if (!io.inited) io.q = io.wake[0] = io.wake[1] = -1, io.inited = true;
}

void *bober_io_scratch(void) {
  ready_io();
  if (!io.scratch) io.scratch = bober_malloc(BOBER_IO_CHUNK);
  return io.scratch;
}

static void edge(int fd, int write);
static void check_children(int id);
static void finish_children(void);
static void adopt_children(void);
static long queue_job(Job *j);
static long submit(Job *j);
static void free_job(Job *j);
static void deliver(Job *j, long r);
static void finish_jobs(bool cancel);
static void flush_workers(void);
static void wake(Wait *w, long result);

static int watch(int fd, int how) { return bober_os_watch(io.q, fd, how); }

/// Whether the wake pipe had anything to read; wakes who waits for a signal that came.
static bool drain_wake(void) {
  char buf[64];
  bool any = false;
  while (read(io.wake[0], buf, sizeof buf) > 0) any = true;
  if (io.jobs) finish_jobs(false);
  if (!io.spawned && __atomic_load_n(&abandoned, __ATOMIC_RELAXED)) adopt_children(), any = true;
  return bober_signals_deliver() || any;
}

#include "ring.h"

bool bober_library;
_Noreturn void bober_end(void) {
  if (bober_library) bober_abort();
  exit(1);
}

int bober_thread(pthread_t *t, const pthread_attr_t *attr, void *(*f)(void *), void *arg) {
  if (!bober_library) return pthread_create(t, attr, f, arg);
  sigset_t none, was;
  sigfillset(&none);
  static const int own[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGSYS};
  for (size_t i = 0; i < sizeof own / sizeof *own; i++) sigdelset(&none, own[i]);
  pthread_sigmask(SIG_SETMASK, &none, &was);  // which the thread starts with
  int err = pthread_create(t, attr, f, arg);
  pthread_sigmask(SIG_SETMASK, &was, 0);
  return err;
}

/// Dispatches what the kernel finds ready within ms, -1 for no limit.
static void kernel_events(long ms) {
  bober_event e[256];
  int n = bober_os_wait(io.q, e, 256, ms);
  if (n < 0) perror("cannot wait for I/O"), bober_end();
  for (int i = 0; i < n; i++) {
    int id = e[i].id;
    if (e[i].what == ENDED) check_children(id);
    else if (ring_event(id)) drain_ring(false);
    else if (id == io.wake[0]) drain_wake();
    else {
      if (e[i].what & READS) edge(id, 0);
      if (e[i].what & WRITES) edge(id, 1);
    }
  }
}

/// Without a kernel watch, look again within 10 ms of real time, even in a test or a host loop.
#define CHILD_MS 10
static void events(long ms) {
  long before = io.waiting;
  flush_ring(ms < 0);
  flush_workers();
  if (ring_ready()) {
    bool only = ring_alone(before);
    drain_ring(false);
    if (only) return;
    ms = 0;
  }
  if (io.waiting != before) ms = 0;
  kernel_events(io.polling && (ms < 0 || ms > CHILD_MS) ? CHILD_MS : ms);
  if (io.polling) check_children(-1);
}

/// Makes fds a pipe, non-blocking and CLOEXEC: 0 or -errno.
static long new_pipe(int *fds) {
  pthread_rwlock_wrlock(&spawning);
  long r = pipe(fds) ? -errno : 0;
  for (int i = 0; i < 2 && !r; i++) fcntl(fds[i], F_SETFD, FD_CLOEXEC), fcntl(fds[i], F_SETFL, O_NONBLOCK);
  pthread_rwlock_unlock(&spawning);
  return r;
}

/// The write end of this isolate's wakeup pipe, created and watched on first use.
int bober_io_wake_fd(void) {
  int err;
  ready_io();
  if (io.wake[1] < 0) {
    if (bober_io_queue() < 0 || new_pipe(io.wake) < 0) return -1;
    if (bober_os_watch_in(io.q, io.wake[0]) < 0) goto fail;
    if (!io.spawned) main_wake = io.wake[1];
  }
  return io.wake[1];
fail:
  err = errno;
  close(io.wake[0]), close(io.wake[1]);
  io.wake[0] = io.wake[1] = -1, errno = err;
  return -1;
}

static void poke(int fd) {
  char b = 1;
  if (fd >= 0) while (write(fd, &b, 1) < 0 && errno == EINTR) {}
}

/// How many isolates run and, in tests, the idle ones, each till logical time is its until (0 for none) or a spawn of
/// its ends: logical time moves only once none runs, as in Go's testing/synctest; and how deep in subtests the main one
/// runs.
static long running = 1, depth;
static Io *idlers;

/// Where among the idle isolates the one is whose wake pipe fd writes to, at their end if none is.
static Io **idler(int fd) {
  Io **p = &idlers;
  while (*p && (*p)->wake[1] != fd) p = &(*p)->next;
  return p;
}

/// Has the idle isolate *p run again, stalled if stall, taking it from those idle.
static void rouse(Io **p, int stall) {
  Io *i = *p;
  *p = i->next, i->idle = -stall, running++;
  if (i != &io) poke(i->wake[1]);
}

/// Once no isolate runs, moves logical time on to the soonest until of those idle and rouses those whose until came, or
/// with none, every one stalled, as none would run again; those spawned outside the subtest the main one runs wait for
/// its end.
static void settle(void) {
  long soonest = 0;
  for (Io *i = idlers; i; i = i->next)
    if (i->level >= depth && i->until && (!soonest || i->until < soonest)) soonest = i->until;
  if (soonest) __atomic_store_n(&bober_logical, soonest, __ATOMIC_RELAXED);
  for (Io **p = &idlers; *p;)
    if ((*p)->level >= depth && (*p)->until == soonest) rouse(p, !soonest); else p = &(*p)->next;
}

/// Counts n more isolates running.
void bober_io_isolates(int n) {
  pthread_mutex_lock(&test_mu);
  if (!(running += n)) settle();
  pthread_mutex_unlock(&test_mu);
}

/// Wakes the isolate whose wake pipe fd writes to; in tests, it runs again if idle.
void bober_io_signal(int fd) {
  pthread_mutex_lock(&test_mu);
  Io **p = idler(fd);
  *p ? rouse(p, 0) : poke(fd);
  pthread_mutex_unlock(&test_mu);
}

void bober_io_finish(void) {
  if (!io.inited) return;
  close_ring(false);
  finish_jobs(true);
  finish_children();
  if (io.q >= 0) close(io.q);
  if (io.wake[0] >= 0) close(io.wake[0]);
  if (io.wake[1] >= 0) close(io.wake[1]);
  free(io.fds), free(io.heap), free(io.scratch);
  io = (Io){0};
}

/// A subtest helper cannot take its parent's child statuses or I/O completions.
int bober_io_can_fork(void) {
  return !ring_busy() && !io.jobs && !io.delivered && !io.children && !__atomic_load_n(&abandoned, __ATOMIC_RELAXED);
}

/// In a process just forked: a queue and wake pipe of its own, its parent's left to it; of the subscriptions to
/// signals, only its own, as no other isolate runs in it.
void bober_io_forked(void) {
  io.first = io.last = 0, io.staged = 0, io.notified = false;
  pool = (Pool)EMPTY_POOL;  // neither workers nor locks carry over
  bool mine = false;
  inside = 0;  // of handlers that ran on threads not forked
  for (Sub *s = subs; s < subs + 64; s++)
    if (s->io == &io) mine = true;
    else if (s->io) unsubscribe(s);
  if (!io.inited) return;
  close_ring(true);
  close(io.q), close(io.wake[0]), close(io.wake[1]);
  io.wake[0] = io.wake[1] = -1, io.q = bober_os_queue();
  for (long i = 0; i < io.nfds; i++)
    if (io.fds[i].watched) watch(i, ADD);
  if ((mine || io.jobs) && bober_io_wake_fd() < 0) perror("cannot create a pipe"), bober_end();
  if (io.jobs) {
    for (Job *j = io.jobs; j; j = j->next)
      if (!j->done) j->result = -ECANCELED, j->done = true;
    poke(io.wake[1]);
  }
}

/// p, an array of *n items of size bytes, grown to hold item i, zero.
static void *fit(void *p, long *n, long i, size_t size) {
  long m = i < 32 ? 64 : 2 * i;
  if (i < *n) return p;
  if (!(p = realloc(p, m * size))) fputs("out of memory\n", stderr), bober_end();
  return memset((char *)p + *n * size, 0, (m - *n) * size), *n = m, p;
}

/// Whether a's deadline comes before b's, as of a deeper subtest, or is the same, set before.
static int sooner(Wait *a, Wait *b) {
  if (a->level != b->level) return a->level > b->level;
  return a->deadline < b->deadline || (a->deadline == b->deadline && a->nth < b->nth);
}

/// Puts w at i in the heap and moves it up or down to where its deadline belongs.
static void sift(Wait *w, long i) {
  for (long up; i && sooner(w, io.heap[up = (i - 1) / 2]); i = up) (io.heap[i] = io.heap[up])->at = i;
  for (long c; (c = 2 * i + 1) < io.deadlines; i = c) {
    if (c + 1 < io.deadlines && sooner(io.heap[c + 1], io.heap[c])) c++;
    if (!sooner(io.heap[c], w)) break;
    (io.heap[i] = io.heap[c])->at = i;
  }
  (io.heap[i] = w)->at = i;
}

/// Takes w's deadline from the heap.
static void unheap(Wait *w) {
  if (w->deadline && w->at < --io.deadlines) sift(io.heap[io.deadlines], w->at);
  w->deadline = 0;
}

/// Once taken off what it waits on, w wakes with result, its deadline forgotten.
static void wake(Wait *w, long result) {
  unheap(w), w->result = result, w->done = true, io.waiting--, bober_wake(w->fiber);
}

/// The soonest deadline set in the subtest this isolate runs, 0 if none: one set outside it comes once it ended.
static long due(void) { return io.deadlines && io.heap[0]->level == io.level ? io.heap[0]->deadline : 0; }

/// Has the main isolate run in a subtest of the test it runs, as one begins, or back in that, as it ends. A wait still
/// parked at its end on a deadline set in it never sees that come, as in a process that skipped the subtest, none would.
void bober_io_subtest(int begins) {
  while (!begins && due()) unheap(io.heap[0]);
  pthread_mutex_lock(&test_mu);
  io.level = depth += begins ? 1 : -1;
  pthread_mutex_unlock(&test_mu);
}

/// How deep in subtests this isolate runs, which bober_io_spawned gives one it spawns.
long bober_io_level(void) { return io.level; }
void bober_io_spawned(long level) { io.level = level, io.spawned = true; }

/// Unlinks a wait whose deadline came. The array of descriptors may have moved since it parked.
static void cancel_fd(Wait *w) {
  FdWait *f = (FdWait *)w, **p = &io.fds[f->fd].waits[f->write];
  while (*p != f) p = &(*p)->next;
  *p = f->next;
}

/// Wakes a descriptor's readers or writers in order.
static void wake_fd(FdWait **p) {
  while (*p) {
    FdWait *f = *p;
    *p = f->next, wake(&f->wait, 0);
  }
}

/// fd has been ready to read or write: what waits for that wakes.
static void edge(int fd, int write) {
  Fd *f = &io.fds[fd];
  f->ready[write] = 1, wake_fd(&f->waits[write]);
}

void net_edge(int fd, int write) {
  if ((unsigned)fd < io.nfds) edge(fd, write);
}

/// What a call that gave r gives: r, or the failure errno is, BOBER_IO_AGAIN for one that would block.
static long result(long r) {
  return r >= 0 ? r : errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? BOBER_IO_AGAIN : -errno;
}

/// What a call on fd to read or write that gave r gives, as result; one that would block ends fd's readiness that way.
static long result_on(int fd, int write, long r) {
  if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && (unsigned)fd < io.nfds) io.fds[fd].ready[write] = 0;
  return result(r);
}

/// Has this fiber wait on w, initially zero but for an optional cancel, until wake gives its result or timeout passes.
static void enlist(Wait *w, long timeout) {
  long t = timeout ? bober_mono() : 0;  // a deadline past the largest long saturates to it, which never comes
  w->fiber = bober_self();
  w->deadline = !timeout ? 0 : timeout > LONG_MAX - t ? LONG_MAX : t + timeout, w->nth = io.nth++, io.waiting++;
  w->level = io.level;
  if (w->deadline) io.heap = fit(io.heap, &io.room, io.deadlines, sizeof *io.heap), sift(w, io.deadlines++);
}

/// Parks on w, as enlist takes it, until it is done: its result.
static long park(Wait *w, long timeout) {
  enlist(w, timeout);
  while (!w->done) bober_park();
  return w->result;
}

static void free_job(Job *j) {
  // On reset this includes any successors that were never submitted.
  while (j) {
    Job *after = j->after;
    if (j->fd >= 0) {
      if (j->op == FILE_CLOSE && j->flags) flock(j->fd, LOCK_UN);
      close(j->fd);
    }
    free(j);
    j = after;
  }
}

static long list_directory(const char *path, char *buf, size_t n);

/// Only job-owned data crosses threads. The isolate does the test bookkeeping and updates its file table.
static long perform(Job *j) {
  switch (j->op) {
  case FILE_READ: return read(j->fd, j->data, j->len);
  case FILE_WRITE: return write(j->fd, j->data, j->len);
  case FILE_WRITE_AT: return pwrite(j->fd, j->data, j->len, j->offset);
  case FILE_SYNC: return fsync(j->fd);
  case FILE_OPEN:
    j->fd = open(j->path, j->flags, 0666);
    if (j->fd < 0) return -1;
    // fall through
  case FILE_CLASSIFY: {
    struct stat st;
    if (fstat(j->fd, &st)) return -1;
    j->regular = S_ISREG(st.st_mode);
    return 0;
  }
  case FILE_CLOSE: {
    int fd = j->fd;
    j->fd = -1;
    if (j->flags) flock(fd, LOCK_UN);
    return close(fd);
  }
  case FILE_STAT:
    return bober_os_stat(j->path, j->flags, j->info);
  case FILE_LIST: return list_directory(j->path, j->data, j->len);
  case FILE_MKDIR: return mkdir(j->path, 0777);
  case FILE_REMOVE: return j->flags ? rmdir(j->path) : remove(j->path);
  case FILE_RENAME: return rename(j->path, j->path + j->len);
  }
  abort();
}

/// Take a short batch of directory or metadata requests per lock acquisition. Never hold another job
/// behind a potentially blocking open. Publish under the lock that withdraws the isolate's wake pipe.
static void *worker(void *unused) {
  pthread_mutex_lock(&pool.mu);
  for (;;) {
    while (!pool.head) pthread_cond_wait(&pool.ready, &pool.mu);
    Job *batch[8];
    int n = 0;
    do {
      Job *j = pool.head;
      if (!(pool.head = j->queued)) pool.tail = 0;
      batch[n++] = j;
    } while (n < 8 && pool.head && (batch[0]->op == FILE_LIST || batch[0]->op == FILE_STAT)
             && pool.head->op == batch[0]->op);
    pthread_mutex_unlock(&pool.mu);
    for (int i = 0; i < n; i++) batch[i]->result = result(perform(batch[i]));
    pthread_mutex_lock(&pool.mu);
    pool.pending -= n;
    Job *discard = 0;
    for (int i = 0; i < n; i++) {
      Job *j = batch[i];
      if (j->wake < 0) j->next = discard, discard = j;
      else {
        j->done = true;
        if (!*j->notified) *j->notified = true, poke(j->wake);
      }
    }
    if (discard) {
      pthread_mutex_unlock(&pool.mu);
      while (discard) {
        Job *j = discard;
        discard = j->next, free_job(j);
      }
      pthread_mutex_lock(&pool.mu);
    }
  }
  return 0;
}

static long queue_job(Job *j) {
  if (bober_io_wake_fd() < 0) return -errno;
  // Let workers start on a wide directory while the isolate is still discovering siblings.
  if (io.staged >= 16) flush_workers();
  j->next = io.jobs, io.jobs = j;
  j->wake = io.wake[1], j->notified = &io.notified, j->queued = 0;
  if (io.last) io.last->queued = j;
  else io.first = j;
  io.last = j, io.staged++;
  return 0;
}

/// Publish this turn's worker requests together. They are already on the isolate's cancellation list.
static void flush_workers(void) {
  if (!io.first) return;
  pthread_mutex_lock(&pool.mu);
  while (pool.workers < 4 && pool.pending + io.staged > pool.workers) {
    pthread_t thread;
    int err = bober_thread(&thread, 0, worker, 0);
    if (!err) pthread_detach(thread), pool.workers++;
    else {
      if (!pool.workers) {
        for (Job *j = io.first; j; j = j->queued) j->done = true, j->result = -err;
        io.first = io.last = 0, io.staged = 0;
        pthread_mutex_unlock(&pool.mu);
        finish_jobs(false);
        return;
      }
      break;
    }
  }
  if (pool.tail) pool.tail->queued = io.first;
  else pool.head = io.first;
  pool.tail = io.last, pool.pending += io.staged;
  if (io.staged == 1) pthread_cond_signal(&pool.ready);
  else pthread_cond_broadcast(&pool.ready);
  io.first = io.last = 0, io.staged = 0;
  pthread_mutex_unlock(&pool.mu);
}

static long submit(Job *j) { return submit_ring(j) ? 0 : queue_job(j); }

/// Keep completed jobs reachable through reset, even if waking traps. Submit the next operation on the
/// shared offset only after this one completes. A close and reopen may already have started another queue.
static void deliver(Job *j, long r) {
  for (;;) {
    j->prev = &io.delivered;
    if ((j->next = io.delivered)) j->next->prev = &j->next;
    io.delivered = j;
    wake(j->wait, r);
    Job *after = j->after;
    if (!after) {
      if ((unsigned)j->original < io.nfds && io.fds[j->original].tail == j) io.fds[j->original].tail = 0;
      return;
    }
    j->after = 0;
    j = after;
    if (r != -ECANCELED && !(r = submit(j))) return;
  }
}

static long run_job(Job *j) {
  Wait w = {0};
  j->wait = &w;
  // Duplicates share the file offset. Concurrent io_uring operations with off = -1 can otherwise overlap.
  Fd *f = j->op == FILE_READ || j->op == FILE_WRITE ? &io.fds[j->original] : 0;
  long r = 0;
  if (f && f->tail) f->tail->after = j;
  else r = submit(j);
  if (f && !r) f->tail = j;
  if (!r) {
    r = park(&w, 0);
    *j->prev = j->next;
    if (j->next) j->next->prev = j->prev;
  }
  return r;
}

/// The caller may close and reuse fd while parked, even before an unsupported ring operation falls back.
static long file_job(int fd, FileOp op, const void *buf, size_t len, off_t offset) {
  if (fd < 0) return -EBADF;
  if (len > INT_MAX) len = INT_MAX;
  int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  if (copy < 0) return -errno;
  Job *j = malloc(sizeof *j + len);
  if (!j) return close(copy), -ENOMEM;
  *j = (Job){.op = op, .fd = copy, .original = fd, .len = len, .offset = offset};
  if (op == FILE_WRITE || op == FILE_WRITE_AT) memcpy(j->data, buf, len);
  long r = run_job(j);
  // Only the resumed fiber can fill shared scratch space, immediately before returning.
  if (op == FILE_READ && r > 0) memcpy((void *)buf, j->data, r);
  free_job(j);
  return r;
}

/// After draining the pipe, take completions for this isolate. On reset, take queued jobs too and leave calls
/// already running to their workers, with the wake pipe withdrawn. Only the isolate ever follows a wait.
static void finish_jobs(bool cancel) {
  while (cancel && io.delivered) {
    Job *j = io.delivered;
    io.delivered = j->next, free_job(j);
  }
  if (!io.jobs && !io.completed) return;
  pthread_mutex_lock(&pool.mu);
  io.notified = false;
  if (cancel) {
    for (Job *j = io.first; j; j = j->queued) j->done = true;
    io.first = io.last = 0, io.staged = 0;
    pool.tail = 0;
    for (Job **p = &pool.head; *p;) {
      Job *j = *p;
      if (j->wake == io.wake[1]) *p = j->queued, j->done = true, pool.pending--;
      else pool.tail = j, p = &j->queued;
    }
  }
  for (Job **p = &io.jobs; *p;) {
    Job *j = *p;
    if (j->done) *p = j->next, j->next = io.completed, io.completed = j;
    else if (cancel) *p = j->next, j->wake = -1;
    else p = &j->next;
  }
  pthread_mutex_unlock(&pool.mu);
  while (io.completed) {
    Job *j = io.completed;
    io.completed = j->next;
    if (cancel) free_job(j);
    else deliver(j, j->result);
  }
}

long bober_io_pipe(int *fds) {
  long r = new_pipe(fds);
  if (r) return r;
  ready_io();
  io.fds = fit(io.fds, &io.nfds, fds[0] > fds[1] ? fds[0] : fds[1], sizeof *io.fds);
  io.fds[fds[0]] = (Fd){.other = 1 + fds[1]}, io.fds[fds[1]] = (Fd){.other = 1 + fds[0]};
  return 0;
}

long bober_io_ready(int fd, int write, long timeout) {
  ready_io();
  if (fd < 0) return 0;
  Fd *f = (io.fds = fit(io.fds, &io.nfds, fd, sizeof *io.fds)) + fd;
  int net = NETWORK ? bober_net.ready(fd, write) : -1;
  if (net > 0) return 0;
  // One the kernel cannot watch, as a file or one closed, is always ready: the call on it tells.
  if (net < 0 && (!f->watched || f->ready[write])) {
    if (io.q < 0 && (io.q = bober_os_queue()) < 0) return -errno;
    // Nor can kqueue one of a pipe whose other end is closed, by EPIPE.
    if (watch(fd, f->watched ? MOD : ADD)) return errno == EPERM || errno == EBADF || errno == EPIPE ? 0 : -errno;
    f->watched = 1, f->ready[write] = 0;
  }
  FdWait w = {{.cancel = cancel_fd}, fd, write, .ahead = f->given ? real() - bober_mono() : 0};
  FdWait **p = &f->waits[write];
  while (*p) p = &(*p)->next;
  *p = &w;
  return park(&w.wait, timeout);
}

void bober_io_sleep(long ns) {
  if (ns > 0) park(&(Wait){0}, ns);
}

int bober_io_park(long timeout) {
  Wait w = {0};
  enlist(&w, timeout), bober_park();
  if (!w.done) unheap(&w), io.waiting--;
  return !w.done;
}

/// Wakes those whose deadline came.
static void expire(void) {
  if (!io.deadlines) return;
  for (long t = bober_mono(), soonest; (soonest = due()) && soonest <= t;) {
    Wait *w = io.heap[0];
    if (w->cancel) w->cancel(w);
    wake(w, -ETIMEDOUT);
  }
}

/// In tests, idles this isolate till logical time is until, a spawn of its ends or a socket of the kernel is ready to a
/// fiber, which leaves fewer than before waiting, unless a spawn ended since it looked: 0 if it was stalled with no
/// fiber ready.
static int idle(long until, long before) {
  if (bober_io_wake_fd() < 0) perror("cannot create a pipe"), bober_end();
  pthread_mutex_lock(&test_mu);
  if ((io.idle = !drain_wake())) {
    io.until = until, io.next = idlers, idlers = &io;
    if (!--running) settle();
  }
  while (io.idle > 0 && io.waiting == before) pthread_mutex_unlock(&test_mu), events(-1), pthread_mutex_lock(&test_mu);
  if (io.idle > 0) rouse(idler(io.wake[1]), 0);
  pthread_mutex_unlock(&test_mu);
  return !io.idle || io.waiting != before;
}

/// How many ms of real time what programs do keeps logical time from soonest, the soonest deadline: -1 for till a fiber
/// is ready. While one is waited for without a timeout, logical time stands still; while one is with a timeout, or a
/// pipe of one is, this isolate's deadlines come as in real time, and other isolates' not till it idles.
static long programs_ms(long soonest) {
  long ns = 0, t = real();
  for (Child *c = io.children; c; c = c->next) {
    if (!c->timed || !soonest) return -1;
    if (soonest - (t - c->ahead) > ns) ns = soonest - (t - c->ahead);
  }
  for (long i = 0; i < io.nfds; i++)
    for (int way = 0; way < 2 && io.fds[i].given; way++)
      for (FdWait *w = io.fds[i].waits[way]; w; w = w->next) {
        if (!soonest) return -1;
        if (soonest - (t - w->ahead) > ns) ns = soonest - (t - w->ahead);
      }
  return ns / 1000000 + (ns % 1000000 > 0);
}

/// ns, over 0, in ms rounded up, at most an int's.
static long in_ms(long ns) {
  long ms = (ns - 1) / 1000000 + 1;
  return ms > INT_MAX ? INT_MAX : ms;
}

int bober_io_wait(void) {
  ready_io();
  if (bober_spawn_poll()) return 1;
  int spawns = bober_spawn_pending();
  if (!io.waiting && !spawns) return 0;
  if (io.q < 0) io.q = bober_os_queue();  // which a wait on a timer alone has not made
  long soonest = due(), t = soonest ? bober_mono() : 0, before = io.waiting;
  // A deadline later than an int's ms is waited for again.
  long ms = logical() >= 0 || soonest && soonest <= t ? 0 : soonest ? in_ms(soonest - t) : -1;
  // A file's call ends soon, so only what else is waited for leaves time to collect. When it ends none knows but of a
  // deadline: having waited for as long as the collection takes, it is as likely as not to go on for that long.
  long rest = ms && !io.jobs && !ring_busy() ? bober_gc_patience(soonest ? soonest - t : LONG_MAX) : 0;
  long from = rest ? bober_mono() : 0;
  events(rest ? in_ms(rest) : ms);
  if (bober_spawn_poll()) return 1;
  if (rest && io.waiting == before && bober_mono() - from >= rest) bober_gc_wait();
  // A child or file I/O keeps this isolate running, so logical time stands still, but see programs_ms.
  // Otherwise it idles till its soonest deadline or the timer of the network, or with neither, till a spawn ends, or
  // with none, never.
  if (logical() >= 0) {
    long timer = NETWORK ? bober_net.poll() : 0;
    if (io.waiting == before) {
      if (!soonest || soonest > t) {
        long hold = io.jobs || ring_busy() ? -1 : programs_ms(soonest);
        if (hold) return events(hold > INT_MAX ? INT_MAX : hold), 1;
      }
      if (timer && (!soonest || timer < soonest)) soonest = timer;
      if (soonest == LONG_MAX) soonest = 0;
      if (!soonest && !spawns) return 0;
      if ((!soonest || soonest > t) && !idle(soonest, before)) return 0;
    }
  }
  expire();
  return 1;
}

void bober_io_poll(void) {
  ready_io();
  if (io.q >= 0) events(0);
  bober_spawn_poll();
  expire();
}

int bober_io_queue(void) {
  ready_io();
  if (io.q < 0) io.q = bober_os_queue();
  return io.q;
}

long bober_io_timeout(void) {
  ready_io();
  // A host can go straight to polling the shared queue after a fiber parks.
  long before = io.waiting;
  flush_ring(false);
  flush_workers();
  if (io.waiting != before) return 0;
  if (__atomic_load_n(&io.signaled, __ATOMIC_RELAXED)) return 0;
  long soonest = due(), left = soonest ? soonest - bober_mono() : 0;
  if (io.polling && (!soonest || left > CHILD_MS * 1000000L)) return CHILD_MS * 1000000L;
  return !soonest ? -1 : left > 0 ? left : 0;
}

void bober_io_cancel(void) {
  // Forget waits without following them: a trap may have unwound the first fiber's stack already.
  if (ring_busy()) close_ring(false);
  finish_jobs(true);
  for (Child *c = io.children; c; c = c->next) c->wait = 0;
  for (long i = 0; i < io.nfds; i++) {
    Fd *f = &io.fds[i];
    f->waits[0] = f->waits[1] = 0;
    f->tail = 0;
    if (f->temporary) free(f->buffer), close(i), *f = (Fd){0};
  }
  pthread_mutex_lock(&test_mu);
  for (Sub *s = subs; s < subs + 64; s++)
    if (s->io == &io) unsubscribe(s);
  pthread_mutex_unlock(&test_mu);
  io.deadlines = io.waiting = 0;
}

// Signals. The handler, which runs on any thread between any two instructions, adds one that came to the pending ones
// of each subscription to it, marks that one's isolate and writes to its wake pipe; the isolate, as it next switches
// fibers or reads that, wakes who waits for one before every fiber woken otherwise. The table changes under test_mu.

/// Per signal, how many subscriptions take it, and what handled it before the first did.
static int takers[NSIGNALS];
static struct sigaction before[NSIGNALS];

static void caught(int sig) {
  int e = errno, i = 0, again = 0;
  while (signals[i] != sig) i++;
  __atomic_fetch_add(&inside, 1, __ATOMIC_SEQ_CST);
  for (Sub *s = subs; s < subs + 64; s++)
    if (__atomic_load_n(&s->mask, __ATOMIC_SEQ_CST) >> i & 1)
      again |= __atomic_fetch_or(&s->pending, 1u << i, __ATOMIC_SEQ_CST) >> i & 1,
      __atomic_store_n(&s->io->signaled, 1, __ATOMIC_SEQ_CST), poke(s->io->wake[1]);
  __atomic_fetch_sub(&inside, 1, __ATOMIC_SEQ_CST);
  if (again && STOPS >> i & 1) signal(sig, SIG_DFL), raise(sig);  // as a second ^C
  errno = e;
}

/// Ends subscription s, once no handler reads it; the last to a signal leaves that to what handled it before.
static void unsubscribe(Sub *s) {
  uint32_t mask = __atomic_exchange_n(&s->mask, 0, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&inside, __ATOMIC_SEQ_CST)) {}
  for (int i = 0; i < NSIGNALS; i++)
    if (mask >> i & 1 && !--takers[i]) sigaction(signals[i], &before[i], 0);
  *s = (Sub){.gen = s->gen};
}

/// The subscription handle h names, if still open and of this isolate's, else null.
static Sub *sub(uint64_t h) {
  Sub *s = &subs[h & 63];
  return s->io == &io && s->gen == h >> 6 ? s : 0;
}

int bober_signals_deliver(void) {
  int woke = 0;
  if (!__atomic_load_n(&io.signaled, __ATOMIC_RELAXED)) return 0;
  __atomic_store_n(&io.signaled, 0, __ATOMIC_SEQ_CST);
  for (Sub *s = subs; s < subs + 64; s++)
    if (s->io == &io && s->fiber && __atomic_load_n(&s->pending, __ATOMIC_SEQ_CST))
      io.waiting--, bober_wake_signaled(s->fiber), s->fiber = 0, woke = 1;
  return woke;
}

uint64_t bober_signals_watch(uint32_t mask) {
  Sub *s = subs;
  if (bober_io_wake_fd() < 0) return 0;
  pthread_mutex_lock(&test_mu);
  while (s < subs + 64 && s->io) s++;
  if (s < subs + 64) {
    struct sigaction a = {.sa_handler = caught, .sa_flags = SA_RESTART};
    for (int i = 0; i < NSIGNALS; i++)
      if (mask >> i & 1 && !takers[i]++) sigaction(signals[i], &a, &before[i]);
    s->io = &io, s->gen++, __atomic_store_n(&s->mask, mask, __ATOMIC_SEQ_CST);
  }
  pthread_mutex_unlock(&test_mu);
  return s < subs + 64 ? (uint64_t)s->gen << 6 | (s - subs) : 0;
}

int32_t bober_signals_next(uint64_t h) {
  Sub *s = sub(h);
  uint32_t p = s ? __atomic_load_n(&s->pending, __ATOMIC_SEQ_CST) : 0;
  if (s && !p) {
    if (s->fiber) bober_trap("two fibers wait for signals of one subscription");
    s->fiber = bober_self(), io.waiting++;
    bober_park();
    if ((s = sub(h)) && s->fiber) s->fiber = 0, io.waiting--;  // woken otherwise
    p = s ? __atomic_load_n(&s->pending, __ATOMIC_SEQ_CST) : 0;
  }
  if (!p) return -1;
  int i = __builtin_ctz(p);
  __atomic_fetch_and(&s->pending, ~(1u << i), __ATOMIC_SEQ_CST);
  return i;
}

void bober_signals_close(uint64_t h) {
  Sub *s = sub(h);
  if (!s) return;
  if (s->fiber) io.waiting--, bober_wake(s->fiber);
  pthread_mutex_lock(&test_mu);
  unsubscribe(s);
  pthread_mutex_unlock(&test_mu);
}

void bober_signals_raise(int32_t i) {
  raise(signals[i]);
  pthread_mutex_lock(&test_mu);
  for (Sub *s = subs; s < subs + 64; s++) {
    Io **p = s->mask >> i & 1 ? idler(s->io->wake[1]) : 0;
    if (p && *p) rouse(p, 0);
  }
  pthread_mutex_unlock(&test_mu);
}

const char *bober_io_kind(long r) {
  switch (-r) {
  case ENOENT: return "NotFound";
  case EEXIST: return "AlreadyExists";
  case EACCES: case EPERM: return "PermissionDenied";
  case EISDIR: return "IsADirectory";
  case ENOTDIR: return "NotADirectory";
  case ENOTEMPTY: return "NotEmpty";
  case EPIPE: return "BrokenPipe";
  case EBADF: return "BadResource";
  case ECONNREFUSED: return "ConnectionRefused";
  case ECONNRESET: return "ConnectionReset";
  case ECONNABORTED: return "ConnectionAborted";
  case ENOTCONN: return "NotConnected";
  case EADDRINUSE: return "AddrInUse";
  case EADDRNOTAVAIL: return "AddrNotAvailable";
  case ETIMEDOUT: return "TimedOut";
  case EPROTO: return "Protocol";
  case EMSGSIZE: return "TooLarge";
  case EINVAL: return "InvalidInput";
  case EMFILE: case ENFILE: case ENOBUFS: case ENOMEM: return "OutOfResources";
  case EPROTONOSUPPORT: case EAFNOSUPPORT: case ENOTSUP: return "Unsupported";
  default: return "Other";
  }
}

/// Keep paths, stat results and directory bytes alive even if reset drops the parked fiber.
static Job *path_job(FileOp op, const char *path, const char *to, size_t n) {
  size_t len = strlen(path) + 1, dest = to ? strlen(to) + 1 : 0;
  size_t extra = op == FILE_OPEN || op == FILE_STAT ? sizeof(bober_info) : n;
  if (extra > SIZE_MAX - sizeof(Job) - len - dest) return 0;
  Job *j = malloc(sizeof *j + extra + len + dest);
  if (!j) return 0;
  *j = (Job){.op = op, .fd = -1, .path = (char *)(j + 1) + extra, .len = to ? len : n};
  if (op == FILE_OPEN || op == FILE_STAT) j->info = (bober_info *)(j + 1);
  memcpy(j->path, path, len);
  if (to) memcpy(j->path + len, to, dest);
  return j;
}

static void opened(int fd, bool regular) {
  ready_io();
  io.fds = fit(io.fds, &io.nfds, fd, sizeof *io.fds);
  io.fds[fd] = (Fd){.file = 1, .regular = regular};
}

long bober_io_open(const char *path, const char *mode) {
  Job *j = path_job(FILE_OPEN, path, 0, 0);
  if (!j) return -ENOMEM;
  bool reading = !strcmp(mode, "r");
  int flags = mode[1] == '+' ? O_RDWR : mode[0] == 'r' ? O_RDONLY : O_WRONLY;
  flags |= mode[0] == 'w' ? O_CREAT | O_TRUNC : mode[0] == 'a' ? O_CREAT | O_APPEND : mode[0] == 'x' ? O_CREAT | O_EXCL : 0;
  j->flags = flags | O_CLOEXEC;
  long r = run_job(j);
  if (logical() >= 0 && outside(j->path)) {
    if (!reading) taint(WRITE_OUTSIDE);
    else if (!r && !j->regular) taint(SPECIAL_FILE);
    else note(j->path);
  }
  if (!r) opened(j->fd, j->regular), r = j->fd, j->fd = -1;
  free_job(j);
  return r;
}

void bober_io_temporary(int fd, void *buffer) {
  if ((unsigned)fd < io.nfds && io.fds[fd].regular) io.fds[fd].temporary = 1, io.fds[fd].buffer = buffer;
}

/// Wakes what waits on fd, ended or closed, at once: before the peer's answer to it, and another descriptor's number.
static void ended(int fd) {
  for (int w = 0; w < 2 && (unsigned)fd < io.nfds; w++) wake_fd(&io.fds[fd].waits[w]);
}

long bober_io_close(int fd) {
  ended(fd);
  if (NET(fd)) return bober_net.close(fd, 0);
  // The kernel forgets fd, which it would not for a dup's sake.
  if ((unsigned)fd < io.nfds) {
    if (io.fds[fd].watched) watch(fd, DEL);
    if (io.fds[fd].other) io.fds[io.fds[fd].other - 1].other = 0;
    bool file = io.fds[fd].file, locked = io.fds[fd].locked;
    io.fds[fd] = (Fd){0};
    if (file) {
      Job *j = malloc(sizeof *j);
      if (!j) {
        if (locked) flock(fd, LOCK_UN);
        return result(close(fd));
      }
      *j = (Job){.op = FILE_CLOSE, .fd = fd, .flags = locked};
      long r = run_job(j);
      free_job(j);
      return r;
    }
  }
  return result(close(fd));
}
long bober_io_read(int fd, void *buf, unsigned long n) {
  if (fd == 0) taint(READ_STDIN);
  if (n && (unsigned)fd < io.nfds && io.fds[fd].regular) return file_job(fd, FILE_READ, buf, n, 0);
  return NET(fd) ? bober_net.read(fd, buf, n) : result_on(fd, 0, read(fd, buf, n));
}
long bober_io_map(int fd, void *at, unsigned long n) {
  return result(mmap(at, n, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0) == MAP_FAILED ? -1 : 0);
}
long bober_io_write(int fd, const void *buf, unsigned long n) {
  if (n && (unsigned)fd < io.nfds && io.fds[fd].regular) return file_job(fd, FILE_WRITE, buf, n, 0);
  return NET(fd) ? bober_net.write(fd, buf, n) : result_on(fd, 1, bober_library ? bober_os_write(fd, buf, n) : write(fd, buf, n));
}
long bober_io_write_at(int fd, const void *buf, unsigned long n, unsigned long at) {
  if (at > INT64_MAX) return -EINVAL;
  if (n && (unsigned)fd < io.nfds && io.fds[fd].regular) return file_job(fd, FILE_WRITE_AT, buf, n, at);
  return result(pwrite(fd, buf, n, at));
}
long bober_io_size(int fd) {
  struct stat s;
  return result(fstat(fd, &s) ? -1 : s.st_size);
}

/// Copies fd's bytes from at to end into to.
static int copy(int fd, int to, off_t at, off_t end) {
  at = bober_os_copy(fd, to, at, end);
  char buf[1 << 15];  // a frame smaller than a fiber's guard (src/fiber.c)
  for (ssize_t k; at < end; at += k)
    if ((k = pread(fd, buf, end - at < (off_t)sizeof buf ? end - at : sizeof buf, at)) <= 0 || pwrite(to, buf, k, at) != k)
      return -1;
  return 0;
}

/// Copies fd's bytes into to: its data only, its holes kept.
static int replicate(int fd, int to) {
  for (off_t at = 0, end; (at = lseek(fd, at, SEEK_DATA)) >= 0; at = end)
    if ((end = lseek(fd, at, SEEK_HOLE)) < 0 || copy(fd, to, at, end)) return -1;
  return errno == ENXIO ? 0 : -1;
}

long bober_io_copy(int fd, const char *path, unsigned long n) {
  reach(path);
  unlink(path);
  bool cloned = bober_os_clone(fd, path);
  int to = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
  if (to >= 0 && ((!cloned && replicate(fd, to)) || ftruncate(to, n))) {
    long r = result(-1);
    close(to);
    return r;
  }
  if (to >= 0) opened(to, true);
  return result(to);
}

long bober_io_sync(int fd) {
  return file_job(fd, FILE_SYNC, 0, 0, 0);
}
long bober_io_isatty(int fd) { return isatty(fd); }
long bober_io_lock(int fd, int shared, int wait) {
  if (flock(fd, (shared ? LOCK_SH : LOCK_EX) | (wait ? 0 : LOCK_NB)) == 0) {
    if ((unsigned)fd < io.nfds) io.fds[fd].locked = 1;
    return 1;
  }
  return errno == EWOULDBLOCK ? 0 : result(-1);
}
static long change_path(FileOp op, const char *path, const char *to) {
  reach(path);
  if (to) reach(to);
  Job *j = path_job(op, path, to, 0);
  if (!j) return -ENOMEM;
  long r = run_job(j);
  free_job(j);
  return r;
}

long bober_io_mkdir(const char *path) { return change_path(FILE_MKDIR, path, 0); }
long bober_io_rename(const char *from, const char *to) { return change_path(FILE_RENAME, from, to); }
long bober_io_remove(const char *path) { return change_path(FILE_REMOVE, path, 0); }
long bober_io_chmod(const char *path, unsigned mode) { return reach(path), result(chmod(path, mode)); }
long bober_io_symlink(const char *target, const char *path) { return reach(path), result(symlink(target, path)); }

long bober_io_readlink(const char *path, void *buf, unsigned long n) {
  if (outside(path)) taint(METADATA);
  return result(readlink(path, buf, n));
}

long bober_io_exe(char *buf) {
  taint(EXE);
  const char *path = bober_os_exe();
  if (!path) return result(-1);
  return result(realpath(path, buf) ? (long)strlen(buf) : -1);
}

bober_stat bober_io_stat(const char *path, int follow) {
  if (outside(path)) taint(METADATA);
  Job *j = path_job(FILE_STAT, path, 0, 0);
  if (!j) return (bober_stat){-ENOMEM};
  j->flags = follow ? 0 : AT_SYMLINK_NOFOLLOW;
  long r = run_job(j);
  if (r) return free_job(j), (bober_stat){r};
  bober_stat s = bober_os_info(j->info);
  free_job(j);
  return s;
}

long bober_io_list(const char *path, char *buf, unsigned long n) {
  if (outside(path)) taint(LIST);
  Job *j = path_job(FILE_LIST, path, 0, n);
  if (!j) return -ENOMEM;
  long r = run_job(j);
  if (r > 0 && (unsigned long)r <= n) memcpy(buf, j->data, r);
  free_job(j);
  return r;
}

static long list_directory(const char *path, char *buf, size_t n) {
  DIR *d = opendir(path);
  if (!d) return -1;
  unsigned long at = 0;
  for (;;) {
    errno = 0;
    struct dirent *e = readdir(d);
    if (!e) break;
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    const char *k = e->d_type == DT_REG ? "file" : e->d_type == DT_DIR ? "directory" : e->d_type == DT_LNK ? "symlink" : "other";
    size_t a = strlen(e->d_name) + 1, b = strlen(k) + 1;
    if (at + a + b <= n) memcpy(buf + at, e->d_name, a), memcpy(buf + at + a, k, b);
    at += a + b;
  }
  int err = errno;
  if (closedir(d) && !err) return -1;
  if (err) return errno = err, -1;
  return at;
}

/// The sockaddr of host, an IP or a Unix socket's path, and port, into sa: its length, 0 if host is neither.
static socklen_t address(const char *host, int port, struct sockaddr_storage *sa) {
  struct sockaddr_in *v4 = (void *)sa;
  struct sockaddr_in6 *v6 = (void *)sa;
  struct sockaddr_un *u = (void *)sa;
  memset(sa, 0, sizeof *sa);
  if (*host == '/')
    return strlen(host) < sizeof u->sun_path ? (u->sun_family = AF_UNIX, strcpy(u->sun_path, host), sizeof *u) : 0;
  if (inet_pton(AF_INET, host, &v4->sin_addr) == 1) return v4->sin_family = AF_INET, v4->sin_port = htons(port), sizeof *v4;
  if (inet_pton(AF_INET6, host, &v6->sin6_addr) == 1)
    return v6->sin6_family = AF_INET6, v6->sin6_port = htons(port), sizeof *v6;
  return 0;
}

/// The IP, or Unix socket's path, of sa into host, BOBER_IO_HOST bytes: its port.
static int text(const struct sockaddr_storage *sa, char *host) {
  const struct sockaddr_in *v4 = (const void *)sa;
  const struct sockaddr_in6 *v6 = (const void *)sa;
  const struct sockaddr_un *u = (const void *)sa;
  *host = 0;
  switch (sa->ss_family) {
  case AF_INET: return inet_ntop(AF_INET, &v4->sin_addr, host, BOBER_IO_HOST), ntohs(v4->sin_port);
  case AF_INET6:  // a v4 peer of a v6 socket is ::ffff:a.b.c.d
    if (IN6_IS_ADDR_V4MAPPED(&v6->sin6_addr)) inet_ntop(AF_INET, &v6->sin6_addr.s6_addr[12], host, BOBER_IO_HOST);
    else inet_ntop(AF_INET6, &v6->sin6_addr, host, BOBER_IO_HOST);
    return ntohs(v6->sin6_port);
  case AF_UNIX: snprintf(host, BOBER_IO_HOST, "%.*s", (int)sizeof u->sun_path, u->sun_path); return 0;
  default: return 0;
  }
}

/// Makes fd non-blocking and CLOEXEC, a TCP one without Nagle, so that a small write after another is not held
/// ~40 ms for the peer's delayed ack; on any other, that fails harmlessly.
static long unblocked(long fd) {
  int on = 1;
  if (fd < 0) return -errno;
  fcntl(fd, F_SETFD, FD_CLOEXEC), fcntl(fd, F_SETFL, O_NONBLOCK);
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
#ifdef SO_NOSIGPIPE  // macOS's, which it takes only before the peer closes; what a listener accepts inherits it
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
  return fd;
}

/// Closes fd, giving the failure errno is.
static long failed(int fd) {
  long r = -errno;
  close(fd);
  return r;
}

long bober_io_dial(const char *net, const char *host, int port) {
  struct sockaddr_storage sa;
  socklen_t n = address(host, port, &sa);
  if (!n) return -EINVAL;
  if (NETWORK && sa.ss_family != AF_UNIX) return bober_net.dial(net, host, port);
  taint(SOCKET_IO);
  long fd = unblocked(socket(sa.ss_family, strcmp(net, "udp") ? SOCK_STREAM : SOCK_DGRAM, 0));
  return fd >= 0 && connect(fd, (void *)&sa, n) && errno != EINPROGRESS ? failed(fd) : fd;
}

long bober_io_connected(int fd) {
  int err = 0;
  socklen_t n = sizeof err;
  if (NET(fd)) return bober_net.connected(fd);
  return getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n) ? -errno : -err;
}

long bober_io_listen(const char *net, const char *host, int port, int backlog, int reuse_port) {
  struct sockaddr_storage sa;
  socklen_t n = address(host, port, &sa);
  if (!n) return -EINVAL;
  int stream = strcmp(net, "udp"), ip = sa.ss_family != AF_UNIX, on = 1, off = 0;
  if (NETWORK && ip) return bober_net.listen(net, host, port);
  taint(SOCKET_IO);
  long fd = unblocked(socket(sa.ss_family, stream ? SOCK_STREAM : SOCK_DGRAM, 0));
  // A v6 socket takes v4 too, whatever net.ipv6.bindv6only says. SO_REUSEADDR on UDP would let any user share the
  // port, so only a stream listener has it. SO_REUSEPORT is set after port 0 is bound, as before it the kernel could
  // pick a port another of the user's sockets shares.
  if (fd >= 0 && ((ip && stream && setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on))
                  || (ip && reuse_port && port && setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on))
                  || (sa.ss_family == AF_INET6 && setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off))
                  || bind(fd, (void *)&sa, n)
                  || (ip && reuse_port && !port && setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on))
                  || (stream && listen(fd, backlog))))
    return failed(fd);
  return fd;
}

long bober_io_accept(int fd) {
  if (NET(fd)) return bober_net.accept(fd);
  long c = accept(fd, 0, 0);
  if (c >= 0) return unblocked(c);
  // An abort or network error is the taken connection's, not the listener's, so accept(2) retries it as EAGAIN.
  switch (errno) {
  case ECONNABORTED: case ENETDOWN: case EPROTO: case ENOPROTOOPT: case EHOSTDOWN: case EHOSTUNREACH:
#ifdef ENONET  // Linux's
  case ENONET:
#endif
  case EOPNOTSUPP: case ENETUNREACH: return BOBER_IO_AGAIN;
  }
  return result_on(fd, 0, c);
}

long bober_io_recvfrom(int fd, void *buf, unsigned long n, char *host, int *port) {
  struct sockaddr_storage sa = {0};
  socklen_t len = sizeof sa;
  if (NET(fd)) return bober_net.recvfrom(fd, buf, n, host, port);
  long r = recvfrom(fd, buf, n, 0, (void *)&sa, &len);
  if (r >= 0) *port = text(&sa, host);
  return result_on(fd, 0, r);
}

long bober_io_sendto(int fd, const void *buf, unsigned long n, const char *host, int port) {
  struct sockaddr_storage sa;
  socklen_t len = address(host, port, &sa);
  if (NET(fd)) return len ? bober_net.sendto(fd, buf, n, host, port) : -EINVAL;
  return len ? result_on(fd, 1, sendto(fd, buf, n, 0, (void *)&sa, len)) : -EINVAL;
}

long bober_io_shutdown(int fd, int both) {
  long r = NET(fd) ? bober_net.shutdown(fd, both) : result(shutdown(fd, both ? SHUT_RDWR : SHUT_WR));
  if (both) ended(fd);
  return r;
}

long bober_io_reset(int fd) {
  struct linger l = {1, 0};  // a close resets
  if (!NET(fd)) return setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof l) ? -errno : bober_io_close(fd);
  ended(fd);
  return bober_net.close(fd, 1);
}

int bober_io_idle(int fd) {
  char c;
  if (NET(fd)) return bober_net.idle(fd);
  return recv(fd, &c, 1, MSG_PEEK) < 0 && errno == EWOULDBLOCK;
}

long bober_io_name(int fd, int peer, char *host) {
  struct sockaddr_storage sa = {0};
  socklen_t n = sizeof sa;
  if (NET(fd)) return bober_net.name(fd, peer, host);
  return (peer ? getpeername : getsockname)(fd, (void *)&sa, &n) ? -errno : text(&sa, host);
}

int bober_io_ip(const char *text, unsigned char *ip) {
  return inet_pton(AF_INET, text, ip) == 1 ? 4 : inet_pton(AF_INET6, text, ip) == 1 ? 16 : 0;
}

void bober_io_ip_text(const unsigned char *ip, int n, char *text) {
  inet_ntop(n == 4 ? AF_INET : AF_INET6, ip, text, BOBER_IO_HOST);
}

static long reap(pid_t pid, int options) {
  int status;
  pid_t r;
  while ((r = waitpid(pid, &status, options)) < 0)
    if (errno != EINTR) return -errno;
  if (!r) return BOBER_IO_AGAIN;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static void forget_child(Child **p) {
  Child *c = *p;
  if (c->id < 0) io.polling--;
  else bober_os_unwatch_child(io.q, c->id);
  *p = c->next, free(c);
}

/// Registers before looking, as the child may already have exited or may exit as the watch is installed.
static long register_child(Child *c) {
  for (Child *p = io.children; p; p = p->next)
    if (c->pid > 0 && p->pid == c->pid) return free(c), -ECHILD;  // only one wait can take its status
  c->next = io.children, io.children = c;
  c->id = c->pid > 0 ? bober_os_watch_child(io.q, c->pid) : -1;
  if (c->id < 0) io.polling++;
  long r = reap(c->pid, WNOHANG);
  if (r != BOBER_IO_AGAIN) forget_child(&io.children);
  return r;
}

static void finish_children(void) {
  if (!io.children) return;
  if (!io.spawned) {
    while (io.children) forget_child(&io.children);
    return;
  }
  Child *last = io.children;
  for (Child *c = io.children; c; c = c->next) {
    if (c->id >= 0) bober_os_unwatch_child(io.q, c->id);
    c->wait = 0, last = c;
  }
  Child *head = __atomic_load_n(&abandoned, __ATOMIC_RELAXED);
  do last->next = head;
  while (!__atomic_compare_exchange_n(&abandoned, &head, io.children, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
  bober_io_signal(main_wake);
}

static void adopt_children(void) {
  Child *c = __atomic_exchange_n(&abandoned, 0, __ATOMIC_ACQUIRE);
  for (Child *next; c; c = next) next = c->next, register_child(c);
}

/// Checks the child the kernel reported (by pidfd or pid), or all without a watch for -1.
static void check_children(int id) {
  for (Child **p = &io.children; *p;) {
    Child *c = *p;
    if (c->id != id) {
      p = &c->next;
      continue;
    }
    long r = reap(c->pid, WNOHANG);
    if (r != BOBER_IO_AGAIN) {
      Wait *w = c->wait;
      forget_child(p);
      if (w) wake(w, r);
    } else if (id < 0) p = &c->next;
    // NOTE_EXIT may come before waitpid can take the status. The event will not come again.
    else bober_os_unwatch_child(io.q, id), c->id = -1, io.polling++;
    if (id >= 0) return;
  }
}

/// How long the name of e is, a NAME=value or a NAME, and whether one of env, null-ended, has the same.
static size_t name_length(const char *e) { return strcspn(e, "="); }
static bool named(char *const *env, const char *e) {
  size_t n = name_length(e);
  while (*env && (name_length(*env) != n || memcmp(*env, e, n))) env++;
  return *env;
}

/// The process's environment with changes, as bober_io_start takes them, the last of a name counting, or null if there
/// is no memory; its strings are theirs.
static char **changed(char *const *changes) {
  extern char **environ;
  size_t n = 1;
  for (char *const *e = environ; e && *e; e++) n++;
  for (char *const *e = changes; *e; e++) n++;
  char **env = malloc(n * sizeof *env), **to = env;
  if (!env) return 0;
  for (char *const *e = environ; e && *e; e++)
    if (!named(changes, *e)) *to++ = *e;
  for (char *const *e = changes; *e; e++)
    if (strchr(*e, '=') && !named(e + 1, *e)) *to++ = *e;
  *to = 0;
  return env;
}

long bober_io_start(const char *file, char *const *argv, const char *dir, char *const *env, const int *fds,
                    int detached) {
  taint(PROCESS);
  char **vars = changed(env);
  if (!vars) return -ENOMEM;
  posix_spawn_file_actions_t fa;
  posix_spawnattr_t at;
  posix_spawn_file_actions_init(&fa), posix_spawnattr_init(&at);
  // low: dups of those up to 2, as an action before may replace one, and one in its place already stays CLOEXEC
  int err = 0, low[3] = {-1, -1, -1}, was[3] = {-1, -1, -1};  // was: the flags of those made to block
  if (detached && fds[0] < 0) err = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  for (int i = 0; i < 3 && !err; i++) {
    int fd = fds[i];
    if (fd < 0) continue;
    if (fcntl(fd, F_GETFD) & FD_CLOEXEC) was[i] = fcntl(fd, F_GETFL), fcntl(fd, F_SETFL, was[i] & ~O_NONBLOCK);
    if (fd <= 2 && (fd = low[i] = fcntl(fd, F_DUPFD_CLOEXEC, 3)) < 0) err = errno;
    if (!err) err = posix_spawn_file_actions_adddup2(&fa, fd, i);
  }
  if (dir && !err) err = bober_os_spawn_in(&fa, dir);
  sigset_t broken;  // which src/rt.c ignores, as a program started would then too
  sigemptyset(&broken), sigaddset(&broken, SIGPIPE), posix_spawnattr_setsigdefault(&at, &broken);
  posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGDEF | (detached ? POSIX_SPAWN_SETPGROUP : 0));
  posix_spawnattr_setpgroup(&at, 0);
  pid_t pid = 0;
  if (!err) {
    pthread_rwlock_rdlock(&spawning);
    if (!detached) err = posix_spawnp(&pid, file, &fa, &at, argv, vars);
    else if (!(pid = fork())) _exit(posix_spawnp(&pid, file, &fa, &at, argv, vars));
    else err = pid < 0 ? errno : reap(pid, 0), pid = 0;
    pthread_rwlock_unlock(&spawning);
  }
  posix_spawnattr_destroy(&at), posix_spawn_file_actions_destroy(&fa);
  for (int i = 0; i < 3; i++)
    if (low[i] >= 0) close(low[i]);
  free(vars);
  for (int i = 2; i >= 0 && err; i--)  // backwards, as one may be given twice
    if (was[i] >= 0) fcntl(fds[i], F_SETFL, was[i]);
  // If it failed too, as macOS's kernel may hold them for a moment after that.
  for (int i = 0; i < 3; i++) {
    if ((unsigned)fds[i] >= io.nfds || !io.fds[fds[i]].other) continue;
    Fd *other = &io.fds[io.fds[fds[i]].other - 1];
    for (int way = 0; way < 2 && !other->given; way++)
      for (FdWait *w = other->waits[way]; w; w = w->next) w->ahead = real() - bober_mono();  // which waited before
    other->given = 1;
  }
  return err ? -err : pid;
}

/// Forgets the child waited for by w, whose deadline came: another wait may take its status.
static void cancel_child(Wait *w) {
  Child **p = &io.children;
  while ((*p)->wait != w) p = &(*p)->next;
  forget_child(p);
}

long bober_io_reap(long pid, long timeout) {
  if (bober_io_queue() < 0) return -errno;
  Wait w = {.cancel = cancel_child};
  Child *c = malloc(sizeof *c);
  if (!c) return -ENOMEM;
  *c = (Child){.wait = &w, .pid = pid, .timed = timeout, .ahead = timeout ? real() - bober_mono() : 0};
  long r = register_child(c);
  return r == BOBER_IO_AGAIN ? park(&w, timeout) : r;
}

long bober_io_kill(long pid) {
  siginfo_t i;  // once its status is taken, the pid may be another's
  if (waitid(P_PID, pid, &i, WEXITED | WNOHANG | WNOWAIT)) return errno == ECHILD ? 0 : -errno;
  return kill(pid, SIGKILL) ? -errno : 0;
}

long bober_io_run(const char *file, char *const *argv) {
  long pid = bober_io_start(file, argv, 0, (char *[]){0}, (int[]){-1, -1, -1}, 0);
  return pid < 0 ? pid : reap(pid, 0);
}
