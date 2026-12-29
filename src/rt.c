//! The run time that code from src/emit.bob links against, but for its collector, src/gc.c; what std imports of it is
//! declared in rt.h. A thrown value is its tag, bits and ref after an _Unwind_Exception header, raised with
//! _Unwind_RaiseException and caught by the landing pad bober_personality finds; bobcc, which takes any C function to
//! unwind, compiles it. A trap prints where it happened and exits, or in a test fails just that test.
//! Traps and uncaught throws resolve their locations from the image's DWARF line tables.

#define _GNU_SOURCE  // REG_RSP
#include "rt.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <unwind.h>
#include "os/os.h"
#include "trace.h"

typedef struct Thrown {
  struct _Unwind_Exception header;
  int64_t tag, bits;
  void *ref;
  void *pc;  // return address of the original throw, preserved across fibers and isolates
  void *show;
  struct Thrown *next, **prev;
  Trace *trace;
  sigjmp_buf *owner;
} Thrown;
/// The exception bober_personality last landed with, for bober_caught.
static _Thread_local Thrown *caught;
static _Thread_local Thrown *pending;

static int argc_;
static char **argv_;
static bool tests;
static _Thread_local uint64_t seed;  // random's state

// In tests, now starts when Obergefell v. Hodges made same-sex marriage a right in all of the US, and random is seeded
// with the day Stonewall began.
#define OBERGEFELL 1435327200000000000
#define STONEWALL 0x19690628

static _Thread_local sigjmp_buf *trap_jmp;  // where a trap in a test or an isolate goes, null on main outside tests
static int cap = -1, saved[2] = {1, 2};  // in tests, the file the output and errors go to, and where they went
static const char *tmp;  // in tests, the directory in which each gets one of its own, by number, if any: BOBER_TMP
static const char *plan; // in declaration order, skip, pass or run each test (passing in src/bober.bob)
static bool explain_cache;  // report why a test was tainted in place of null
/// What src/io.c knows of the tests: the running one's directory, the files they read and whether they are tainted.
extern char bober_tmp[], *bober_reads;
extern long bober_nreads;
extern int bober_tainted;
const char *bober_taint_reason(int why);
/// Reserves the heap (src/gc.c), before any code runs that may store to it; at is the frame pointer of the program's
/// entry, whose frames the collector walks up to.
void bober_gc_start(void **at);
/// Whether a call into Bober runs on this thread, one with a heap (src/gc.c).
bool bober_running(void);
void bober_fibers_init(void);
/// Drops every fiber but the first (src/fiber.c), as once a trap jumped back to it.
void bober_fibers_reset(void);
static _Thread_local char msg[4096];
static _Thread_local bool in_init;
// Appended in import postorder during const initialization, immutable before the first isolate starts.
typedef void (*LetInit)(void);
static LetInit *lets;
static size_t nlets, caplets;
static void (*guard)(void (*)(void *), void *);

void bober_guard(void (*boundary)(void (*)(void *), void *), int fd) {
  guard = boundary;
  trace_image = fd;
}

/// Calls into Bober at the root of a fiber, test or initializer, where an uncaught throw becomes a trap.
void bober_guarded(void (*f)(void *), void *env) {
  if (guard) guard(f, env);
  else f(env);
}

void bober_add_lets(LetInit fn) {
  if (nlets == caplets) {
    caplets = caplets ? 2 * caplets : 16;
    lets = bober_realloc(lets, caplets * sizeof *lets);
  }
  lets[nlets++] = fn;
}

static void initialize(void *unused) {
  for (size_t i = 0; i < nlets; i++) lets[i]();
}

/// Runs the top-level lets' initializers, this isolate's own.
static void init_lets(void) {
  in_init = true;
  bober_guarded(initialize, 0);
  in_init = false;
}

void bober_set_lets_init(LetInit fn) {
  if (fn) bober_add_lets(fn);  // older compilers supply one initializer for the whole program
  init_lets();
}

/// Writes the n bytes at p to where the errors go, on this thread: put may have another write them, and the fiber wait.
static void tell(const char *p, size_t n) {
  for (ssize_t w; n > 0;) {
    if ((w = write(saved[1], p, n)) > 0) p += w, n -= w;
    else if (w < 0 && errno == EAGAIN) poll(&(struct pollfd){saved[1], POLLOUT}, 1, -1);
    else if (w == 0 || errno != EINTR) return;
  }
}

_Noreturn void bober_die(const char *why) {
  if (bober_library) signal(SIGPIPE, SIG_IGN);  // or it ends the app in place of the abort, if nobody reads stderr
  tell(why, strlen(why)), tell("\n", 1);
  if (!bober_library) exit(1);
  bober_os_report(why);
  bober_gc_undumped();
  abort();
}

_Noreturn void bober_die_errno(const char *what) {
  char why[256];
  snprintf(why, sizeof why, "%s: %s", what, strerror(errno));
  bober_die(why);
}

void *bober_malloc(uint64_t n) { return bober_realloc(0, n); }

void *bober_realloc(void *p, uint64_t n) {
  if (!(p = realloc(p, n ? n : 1))) bober_die("out of memory");
  return p;
}

void bober_free(void *p) { free(p); }

/// Writes the n bytes at p to fd; whether all were.
static bool put(int fd, const char *p, int64_t n) {
  for (long w; n > 0; p += w, n -= w)
    if ((w = bober_io_write(fd, p, n)) <= 0) return false;
  return true;
}

static _Noreturn void finish_trap(void) {
  if (trap_jmp) siglongjmp(*trap_jmp, 1);
  bober_die(msg);
}

static _Noreturn void trap_at(const char *what, void *pc) {
  Trace *trace = capture_trace(0);
  format_trace(trace, pc, what, msg, sizeof msg);
  free(trace);
  finish_trap();
}

_Noreturn void bober_trap(const char *what) { trap_at(what, 0); }

_Noreturn void bober_trap_errno(const char *what) {
  char s[256];
  snprintf(s, sizeof s, "%s: %s", what, strerror(errno));
  bober_trap(s);
}

_Noreturn static void failed(const char *what) { bober_trap_errno(what); }

/// Gives fault a stack of its own, as the faulting one is full, anew in a forked child, which macOS gives none; but
/// where an app gave the thread one, that.
static void altStack(void) {
  static char alt[1 << 16];
  stack_t was;
  if (!sigaltstack(0, &was) && !(was.ss_flags & SS_DISABLE)) return;
  sigaltstack(&(stack_t){.ss_sp = alt, .ss_size = sizeof alt}, 0);
}

static volatile sig_atomic_t crashed;  // the signal crash tells of
static pthread_t crasher;              // the thread that crash runs on, once one does
static const char *crash_msg;          // what it told so far, in that thread's msg
static struct sigaction before[2];     // what SIGSEGV and SIGBUS did before bober_start: in an app, maybe its reporter's
static struct sigaction alarmed;      // what SIGALRM did before crash, and the alarm there was: an app's
static struct itimerval alarming;
static struct sigaction piped;        // and what SIGPIPE did, which telling of the crash must not end the process by
static pthread_key_t ours;             // set on a thread with a heap; read on any without allocating, as _Thread_local may

/// Has a fault do what it did before bober_start, by default ending the process once the handler returned.
static void pass(int sig, siginfo_t *info, void *c) {
  struct sigaction *to = &before[sig == SIGBUS];
  // The flags alone do not tell: macOS keeps SA_SIGINFO past an exec, which resets the handler, as bober runs programs.
  if (to->sa_handler == SIG_DFL || to->sa_handler == SIG_IGN) bober_gc_undumped(), signal(sig, SIG_DFL), raise(sig);
  else if (to->sa_flags & SA_SIGINFO) to->sa_sigaction(sig, info, c);
  else to->sa_handler(sig);
}

/// Ends the process as the crash would have, once telling of it takes too long: on whichever thread the alarm came to.
static void crash_late(int sig) {
  sigset_t set;
  bober_os_report(crash_msg);
  sigemptyset(&set), sigaddset(&set, crashed);
  signal(crashed, SIG_DFL), pthread_sigmask(SIG_UNBLOCK, &set, 0);
  raise(crashed);
}

/// Leaves SIGALRM, its timer and SIGPIPE to the app again; and has the system's report say what was told of the crash,
/// once, as Android keeps the first message only: that of a later trap too, if the app goes on after this.
static void told(void) {
  setitimer(ITIMER_REAL, &alarming, 0), sigaction(SIGALRM, &alarmed, 0), sigaction(SIGPIPE, &piped, 0);
  bober_os_report(crash_msg);
}

/// Tells of a fault that is a bug of the compiler, the run time or C code: first what the kernel said, which takes no
/// memory or lock; then the trace, as of a trap, which does, and so may fault or wait forever if the fault left them
/// broken or held. The process then ends by sig all the same, where it faulted, at a second fault of this thread, or
/// after 5 s; but an app's own handler (pass) may have it go on. Any other thread that faults meanwhile waits (fault).
static void crash(int sig, siginfo_t *info, void *c) {
  crashed = sig;
  sigset_t set, old;
  sigemptyset(&set), sigaddset(&set, SIGALRM), sigaddset(&set, SIGSEGV), sigaddset(&set, SIGBUS);
  sigaction(SIGALRM, &(struct sigaction){.sa_handler = crash_late}, &alarmed);
  setitimer(ITIMER_REAL, &(struct itimerval){.it_value.tv_sec = 5}, &alarming);
  sigaction(SIGPIPE, &(struct sigaction){.sa_handler = SIG_IGN}, &piped);
  pthread_sigmask(SIG_UNBLOCK, &set, &old);
  bober_at at = bober_os_at(c);
  bool known = info->si_code > 0 && info->si_code != SI_USER;  // else a process sent it, and there is no address
#ifdef SI_KERNEL
  known = known && info->si_code != SI_KERNEL;  // as x86-64 has of an address no pointer can be
#endif
  const char *name = sig == SIGSEGV ? "SIGSEGV" : "SIGBUS";
  int n = snprintf(msg, sizeof msg, "crash: %s", name);
  if (known) n += snprintf(msg + n, sizeof msg - n, " at address 0x%lx", (long)info->si_addr);
  n += snprintf(msg + n, sizeof msg - n, ", pc 0x%lx", (long)at.pc);
  crash_msg = msg;
  msg[n++] = '\n', msg[n] = 0;
  tell(msg, n);
  bober_gc_undumped();

  Trace *trace = trace_interrupted(at);
  if (trace) {
    char *more = msg + n;
    format_trace(trace, 0, name, more, sizeof msg - n - 1);
    if (strchr(more, '\n')) strcat(more, "\n"), tell(more, strlen(more));
    else *more = 0;
  }
  told();
  pthread_sigmask(SIG_SETMASK, &old, 0);  // sig again waits for fault to return, so that a core dump is of the fault
}

/// Has a fault told of do what it did before (pass), after which an app may go on, so that the next is told of too.
static void pass_on(int sig, siginfo_t *info, void *c) {
  if (bober_library) __atomic_store_n(&crasher, 0, __ATOMIC_RELEASE);
  pass(sig, info, c);
}

/// bober_die in a signal handler, where exit is not safe.
static _Noreturn void die_in_fault(const char *why) {
  if (bober_library) bober_die(why);
  tell(why, strlen(why)), tell("\n", 1);
  _exit(1);
}

/// Traps on a write to a frozen value; ends the process as an uncaught trap on a fault by a frame stepping off the end
/// of its stack, onto the guard below, which may be in the C library holding its state; any other fault ends it as it
/// would have without, once crash told of it. One of an app's own code, not called from Bober, is the app's alone.
static void fault(int sig, siginfo_t *info, void *c) {
  if (bober_library && (!pthread_getspecific(ours) || !bober_running())) {
    pass(sig, info, c);
    return;
  }
  pthread_t by;
  while ((by = __atomic_load_n(&crasher, __ATOMIC_ACQUIRE)) && !pthread_equal(by, pthread_self())) poll(0, 0, 10);
  if (by) {  // telling of the crash faulted
    told(), pass_on(sig, info, c);
    return;
  }
  uintptr_t sp = bober_os_at(c).sp, at = (uintptr_t)info->si_addr;
  bool overflow = at - sp + (1 << 16) < 1 << 17;  // within a frame of sp
  if (bober_frozen((void *)at) || bober_os_denied(sig, info) && !overflow) {  // a T[n] const's elements are read-only data
    const char *what = "trap: cannot change the data of a top-level `const`; it is read-only";
    strcpy(msg, what);
    if (trap_jmp) siglongjmp(*trap_jmp, 1);
    die_in_fault(what);
  }
  if (overflow) die_in_fault("trap: stack overflow");
  for (by = 0; !__atomic_compare_exchange_n(&crasher, &by, pthread_self(), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); by = 0)
    poll(0, 0, 10);
  crash(sig, info, c);
  pass_on(sig, info, c);
}

/// String s as text, in buf; s is boxed, laid out as builtin/string.bob says.
static int show(char *buf, int n, const uint8_t *s) {
  bool far = s[0] == 0xff;
  int64_t len = far ? *(const uint64_t *)s >> 8 : s[0];
  return snprintf(buf, n, "%.*s", (int)len, far ? *(const char **)(s + 16) + *(const uint64_t *)(s + 8) : (const char *)s + 1);
}

_Noreturn void bober_trap_string(const uint8_t *s) {
  char what[sizeof msg];
  show(what, sizeof what, s);
  bober_trap(what);
}

_Noreturn void bober_fail(const uint8_t *how) {
  char what[2048] = "assert failed: ";
  show(what + 15, sizeof what - 15, how);
  bober_trap(what);
}

static void release_throw(Thrown *held) {
  if (held && held->trace) free(held->trace);
  free(held);
}

__attribute__((cold)) _Noreturn void bober_throw(int64_t tag, int64_t bits, void *ref, void *pc, void *show) {
  if (!pc) pc = ((void **)__builtin_frame_address(0))[1];  // saved return PC on arm64 and x86-64
  release_throw(caught), caught = 0;
  Thrown *e = bober_malloc(sizeof(Thrown));
  *e = (Thrown){.tag = tag, .bits = bits, .ref = ref, .pc = pc, .show = show};
  memcpy(&e->header.exception_class, "bober\0\0\0", 8);
  _Unwind_RaiseException(&e->header);
  // Even an uncaught throw lands at a boundary, which shows it after the cleanups have run.
  release_throw(e);
  trap_at("internal error: exception unwinding failed", pc);
}

static Thrown *exception_of(void *payload) { return (Thrown *)((char *)payload - offsetof(Thrown, tag)); }

void *bober_pending(void) {
  Thrown *held = caught;
  caught = 0;
  held->owner = trap_jmp;
  held->next = pending;
  if (pending) pending->prev = &held->next;
  held->prev = &pending;
  pending = held;
  return &held->tag;
}

static Thrown *detach(void *payload) {
  Thrown *held = exception_of(payload);
  *held->prev = held->next;
  if (held->next) held->next->prev = held->prev;
  return held;
}

void bober_discard(void *payload) { release_throw(detach(payload)); }

_Noreturn void bober_report(const uint8_t *shown, void *pc, void *payload) {
  char what[sizeof msg] = "uncaught throw: ";
  if (shown) show(what + 16, 2048 - 16, shown);
  else strcpy(what + 16, "<error displaying thrown value>");
  format_trace(exception_of(payload)->trace, pc, what, msg, sizeof msg);
  bober_discard(payload);
  finish_trap();
}

static void clear_throws(sigjmp_buf *owner) {
  for (Thrown *held = pending, *next; held; held = next) {
    next = held->next;
    if (!owner || held->owner == owner) bober_discard(&held->tag);
  }
  release_throw(caught), caught = 0;
}

_Noreturn void bober_resume(void *payload) {
  Thrown *held = detach(payload);
  release_throw(caught), caught = 0;
  _Unwind_Resume(&held->header);
  __builtin_unreachable();
}

/// Reads a value of the language-specific data: a uleb128, or a udata4, the two encodings LLVM uses for call sites.
static uintptr_t dwarf(const uint8_t **p, uint8_t enc) {
  uintptr_t v = 0;
  if (enc == 0x03) return memcpy(&v, *p, 4), *p += 4, v;
  for (int shift = 0;; shift += 7) {
    uint8_t b = *(*p)++;
    v |= (uintptr_t)(b & 0x7f) << shift;
    if (!(b & 0x80)) return v;
  }
}

static int64_t signed_leb(const uint8_t **cursor) {
  uint64_t value = 0;
  unsigned shift = 0;
  uint8_t byte;
  do {
    byte = *(*cursor)++;
    value |= (uint64_t)(byte & 127) << shift;
    shift += 7;
  } while (byte & 128);
  if ((byte & 64) && shift < 64) value |= UINT64_MAX << shift;
  return (int64_t)value;
}

static const int64_t *filter(const uint8_t *types, uint8_t encoding, int64_t index) {
  uintptr_t address = 0;
  if (!encoding) memcpy(&address, types - index * sizeof address, sizeof address);
  else if ((encoding & 0x7f) == 0x1b || (encoding & 0x7f) == 0x1c) {
    int width = (encoding & 15) == 11 ? 4 : 8;
    const uint8_t *slot = types - index * width;
    int64_t offset = 0;
    memcpy(&offset, slot, width);
    if (width == 4) offset = (int32_t)offset;
    if (offset) address = (uintptr_t)slot + offset;
  } else bober_trap("internal error: unknown encoding of an exception's type");
  if (address && (encoding & 0x80)) memcpy(&address, (const void *)address, sizeof address);
  return (const int64_t *)address;
}

_Unwind_Reason_Code bober_personality(int version, _Unwind_Action actions, uint64_t class, struct _Unwind_Exception *e,
                                     struct _Unwind_Context *ctx) {
  // One of another language may be thrown by another unwinder (src/sysroot.bob's ownNames), whose ctx is not ours to ask.
  if (memcmp(&e->exception_class, "bober\0\0\0", 8)) return _URC_CONTINUE_UNWIND;
  const uint8_t *p = (const uint8_t *)_Unwind_GetLanguageSpecificData(ctx);
  if (!p) return _URC_CONTINUE_UNWIND;
  uintptr_t start = _Unwind_GetRegionStart(ctx), ip = _Unwind_GetIP(ctx) - 1;
  if (*p++ != 0xff)  // LLVM split the function
    bober_trap("internal error: landing pads not relative to the function");
  uint8_t encoding = *p++;
  const uint8_t *types = 0;
  if (encoding != 0xff) {
    uintptr_t offset = dwarf(&p, 0x01);
    types = p + offset;
  }
  uint8_t enc = *p++;
  uintptr_t length = dwarf(&p, 0x01);
  const uint8_t *end = p + length;
  while (p < end) {
    uintptr_t at = start + dwarf(&p, enc), len = dwarf(&p, enc), pad = dwarf(&p, enc);
    uintptr_t action = dwarf(&p, 0x01);
    if (ip < at) break;
    if (ip >= at + len) continue;
    if (!pad) break;
    bool search = actions & _UA_SEARCH_PHASE;
    bool cleanup = !action, handles = false;
    if (action && !(actions & _UA_HANDLER_FRAME)) {
      const uint8_t *record = end + action - 1;
      for (;;) {
        int64_t index = signed_leb(&record);
        const uint8_t *link = record;
        int64_t next = signed_leb(&record);
        if (!index) cleanup = true;
        else if (index > 0) {
          const int64_t *tags = filter(types, encoding, index);
          if (!tags) handles = true;
          else {
            cleanup |= tags[0] != 0;
            if (search && tags[1] == -1) {
              ((Thrown *)e)->trace = capture_trace(ip);
              handles = true;
            } else if (search) {
              for (int64_t member = 0; member < tags[1]; member++)
                if (tags[member + 2] == ((Thrown *)e)->tag) { handles = true; break; }
            }
          }
        }
        if ((search ? handles : cleanup) || !next) break;
        record = link + next;
      }
    }
    if (search) return handles ? _URC_HANDLER_FOUND : _URC_CONTINUE_UNWIND;
    if (!(actions & _UA_HANDLER_FRAME) && !cleanup) break;
    caught = (Thrown *)e;
    _Unwind_SetIP(ctx, start + pad);
    return _URC_INSTALL_CONTEXT;
  }
  return _URC_CONTINUE_UNWIND;
}

/// Each process doing work locks one byte of a shared temporary file. POSIX drops its locks even on SIGKILL
/// and does not inherit them on fork, so neither a test nor a helper loses its job if its parent dies.
static int jobs, limit, slot = -1;

static int pool(int *fd, int n) {
  if (n < 1) n = sysconf(_SC_NPROCESSORS_ONLN) - !getenv("CI");
  FILE *f = tmpfile();
  if (!f || (*fd = dup(fileno(f))) < 0) failed("cannot create a temporary file for the tests");
  fclose(f);
  return n > 0 ? n : 1;
}

int32_t bober_jobs(int32_t n) {
  int fd;
  char s[32];
  n = pool(&fd, n), snprintf(s, sizeof s, "locks %d %d", fd, n), setenv("BOBER_JOBS", s, 1);
  return n;
}

/// Whether a job is free, taking it if requested. F_GETLK ignores the caller's own lock.
static bool available(bool take) {
  for (int i = 0; i < limit; i++) {
    if (i == slot) continue;
    struct flock l = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = i, .l_len = 1};
    int r;
    while ((r = fcntl(jobs, take ? F_SETLK : F_GETLK, &l)) < 0 && errno == EINTR) {}
    if (r < 0) {
      if (take && (errno == EAGAIN || errno == EACCES)) continue;
      failed("cannot lock the tests' temporary file");
    }
    if (take) slot = i;
    if (take || l.l_type == F_UNLCK) return true;
  }
  return false;
}

/// Wait for any slot. Blocking on a particular byte could leave other slots idle.
static void take(void) {
  int delay = 100;
  while (!available(true)) {
    usleep(delay);
    if (delay < 10000) delay *= 2;
  }
}

/// Where the tag, bits and ref of what a landing pad caught are.
void *bober_caught(void) { return &caught->tag; }

void bober_start(int argc, char **argv, int32_t tested) {
  static bool started;
  if (started) bober_trap("bober_init was called twice");
  started = in_init = true;
  bober_gc_start(*(void ***)__builtin_frame_address(0));  // the frame pointer of the entry, which calls this
  bober_fibers_init();
  argc_ = argc, argv_ = argv, tests = tested;
  if (tests) {
    FILE *f = tmpfile();
    seed = STONEWALL, bober_logical = 1, cap = f ? fileno(f) : -1, saved[0] = dup(1), saved[1] = dup(2);
    dup2(cap, 1), dup2(cap, 2);
    tmp = getenv("BOBER_TMP") ? realpath(getenv("BOBER_TMP"), 0) : 0;
    plan = getenv("BOBER_TEST_PLAN") ? strdup(getenv("BOBER_TEST_PLAN")) : 0;
    explain_cache = getenv("BOBER_EXPLAIN_CACHE") != 0;
    unsetenv("BOBER_EXPLAIN_CACHE");
    const char *j = getenv("BOBER_JOBS");
    // Older drivers bound concurrent files but use a socket pool. Run one test at a time per file there.
    if (!j || sscanf(j, "locks %d %d", &jobs, &limit) != 2 || limit < 1) limit = pool(&jobs, j ? 1 : 0);
    take();
    // Not for the programs tests run.
    unsetenv("BOBER_TMP"), unsetenv("BOBER_JOBS"), unsetenv("BOBER_TEST_PLAN"), unsetenv("BOBER_TTY");
  } else bober_os_entropy(&seed, sizeof seed);
  if (bober_library) bober_os_stay();
  else signal(SIGPIPE, SIG_IGN);  // a write to a socket the peer closed fails with EPIPE instead
  pthread_key_create(&ours, 0), pthread_setspecific(ours, &ours);
  altStack();
  struct sigaction a = {.sa_sigaction = fault, .sa_flags = SA_SIGINFO | SA_ONSTACK};
  sigaction(SIGSEGV, &a, &before[0]), sigaction(SIGBUS, &a, &before[1]);
}

const char *bober_arg(int32_t i) { return i < argc_ ? argv_[i] : 0; }

const char *bober_env(const char *name) {
  return !tests ? getenv(name) : !strcmp(name, "TMPDIR") && *bober_tmp ? bober_tmp : 0;
}

_Noreturn void bober_exit(uint8_t status) {
  if (!tests) exit(status);
  char what[16];
  snprintf(what, sizeof what, "exit(%d)", status);
  bober_trap(what);
}

/// A test or subtest running, or the tests: its children's entries in the report so far, members of a JSON object,
/// whether one failed, and where its output starts in cap.
typedef struct Level { struct Level *up; char *kids; size_t n; bool failed; long from; } Level;
static Level all, *level = &all;
static size_t sent;  // of all's entries, printed

/// Appends the n bytes at s to l's entries, escaped as in a JSON string if esc.
static void add(Level *l, const char *s, size_t n, bool esc) {
  char *p = (l->kids = bober_realloc(l->kids, l->n + 6 * n + 1)) + l->n;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = s[i];
    if (esc && (c == '"' || c == '\\')) *p++ = '\\';
    if (esc && c < 0x20) p += snprintf(p, 7, c == '\n' ? "\\n" : c == '\t' ? "\\t" : "\\u%04x", c);
    else *p++ = c;
  }
  l->n = p - l->kids;
}

static void raw(Level *l, const char *s) { add(l, s, strlen(s), false); }

/// Appends the key name to l's entries.
static void key(Level *l, const char *name) {
  raw(l, l->n ? ",\"" : "\""), add(l, name, strlen(name), true), raw(l, "\":");
}

/// Prints the entries of the tests not yet printed, so that a crash leaves those before it and the key of its test.
static void flush(void) { put(saved[0], all.kids + sent, all.n - sent), sent = all.n; }

/// Appends to l, escaped, at most the last 4 KiB of what file fd holds from byte from, and a newline if it ends none.
static void tail(Level *l, int fd, long from) {
  char buf[4096], *b = buf;
  long at = lseek(fd, 0, SEEK_END);
  bool cut = at - from > (long)sizeof buf;
  long n = pread(fd, buf, sizeof buf, cut ? at - (long)sizeof buf : from);
  while (cut && n > 0 && (*b & 0xC0) == 0x80) b++, n--;  // a character cut off
  add(l, b, n > 0 ? n : 0, true);
  if (n > 0 && b[n - 1] != '\n') raw(l, "\\n");
}

/// Ends l, which trapped with msg if trapped: adds its value to its parent's entries, "ok" if it and its subtests
/// passed, else what it printed, at most the last 4 KiB and with its subtests' output, and msg, or if subtests failed
/// their entries, and that as "trap", which a subtest may also be named.
static void end(Level *l, bool trapped) {
  Level *up = l->up;
  if (trapped) {
    Level *to = l->failed ? (key(l, "trap"), l) : up;
    raw(to, "\""), tail(to, cap, l->from), add(to, msg, strlen(msg), true), raw(to, "\"");
  }
  if (l->failed) raw(up, "{"), add(up, l->kids, l->n, false), raw(up, "}");
  else if (!trapped) raw(up, "\"ok\"");
  up->failed |= l->failed || trapped;
  free(l->kids);
}

/// In a test's process, its helpers: each runs the test as it does, but of its subtests only those it claims, so that
/// one of many subtests runs on as many processors as are free, each with the file its result goes to. A helper's
/// result is whether it failed, whether it is tainted, and the files it read.
static struct { pid_t pid; FILE *res; } helpers[64];
static int nhelpers;
static bool helper, alone;  // whether this process is a helper, and whether it runs every subtest, with no helpers
static int claimed[2];      // of the test's subtests, the first not claimed, a datagram its processes pass on
static long next, from, to;  // the next subtest of the test, and those this process claimed last

static void forked(void);
int bober_io_can_fork(void);

/// A subtest of a subtest is its parent's; of a test, once this process is past those it claimed last, it claims the
/// next not claimed, twice as many as last if those took it less than a millisecond, so that claims cost little next to
/// their subtests, having forked a helper first if a token is free.
int32_t bober_claim(void) {
  static long n = 1;
  static int64_t last;
  if (level->up != &all) return true;
  long i = next++;
  if (i >= to) {
    if (!helper && !alone && nhelpers < 64 && available(false)) {
      // It forks a helper only while it has one thread, as another's lock taken would stay so in the fork, as LLVM's
      // threads' may.
      FILE *res = bober_os_threads() == 1 && bober_io_can_fork() ? tmpfile() : 0;
      pid_t pid = res ? (fflush(0), fork()) : -1;
      if (pid < 0) res && fclose(res);
      else if (!pid) {
        slot = -1;
        // Another process may have taken the job since the check. A helper must never wait for its parent.
        if (!available(true)) put(fileno(res), "0", 2), _exit(0);
        helper = true, saved[0] = fileno(res), forked();
      } else helpers[nhelpers].pid = pid, helpers[nhelpers++].res = res;
    }
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    int64_t now = t.tv_sec * 1000000000 + t.tv_nsec;
    if (now - last < 1000000 && n < 1 << 16) n *= 2;
    last = now;
    if (recv(claimed[0], &from, sizeof from, 0) < 0) failed("cannot share subtests between processes");
    to = from + n;
    if (send(claimed[1], &to, sizeof to, 0) < 0) failed("cannot share subtests between processes");
  }
  return i >= from;
}

static void bober_spawn_finish(void);
void bober_io_subtest(int begins);

/// Runs f(env) as the test or subtest name, in the running one if any; a trap fails it. A helper exits at its test's
/// end, with its result. What runs on after it sees no time passed and nothing random drawn, the same in each process,
/// whichever of the subtests it ran.
static void run(const char *name, void (*f)(void *), void *env) {
  key(level, name), flush();
  Level l = {level, 0, 0, false, lseek(cap, 0, SEEK_CUR)};
  sigjmp_buf here, *up = trap_jmp;
  int64_t t = bober_mono();
  uint64_t s = seed;
  level = &l, trap_jmp = &here, bober_io_subtest(1);
  if (sigsetjmp(here, 1)) {
    bober_spawn_finish(), bober_fibers_reset(), end(&l, true);
    if (up) clear_throws(&here);
  } else {
    bober_guarded(f, env);
    end(&l, false);
  }
  if (!up) clear_throws(0);
  trap_jmp = up, level = l.up, seed = s, bober_io_subtest(0);
  __atomic_store_n(&bober_logical, t, __ATOMIC_RELAXED);
  if (helper && level == &all) {
    char result[] = {all.failed ? '1' : '0', bober_tainted};
    put(saved[0], result, 2);
    put(saved[0], bober_reads, bober_nreads), _exit(0);
  }
  flush();
}

/// The n bytes f holds.
static char *slurp(FILE *f, long *n) {
  char *r = bober_malloc(*n = lseek(fileno(f), 0, SEEK_END));
  *n = pread(fileno(f), r, *n, 0);
  return r;
}

/// Waits for the helpers, taking the files they read and whether they are tainted: whether one failed.
static bool helped(void) {
  bool failed = false;
  for (int i = 0; i < nhelpers; i++) {
    int status;
    long n;
    while (waitpid(helpers[i].pid, &status, 0) < 0 && errno == EINTR) {}
    char *r = slurp(helpers[i].res, &n);
    if (n < 2) failed = true;
    else {
      failed |= r[0] == '1';
      if (!bober_tainted) bober_tainted = r[1];
      bober_reads = bober_realloc(bober_reads, bober_nreads + n - 2);
      memcpy(bober_reads + bober_nreads, r + 2, n - 2), bober_nreads += n - 2;
    }
    free(r), fclose(helpers[i].res);
  }
  return failed;
}

/// A test running in a process of its own: its name and function, whether it runs alone, the files its output
/// and its result go to, and its entry of the report and the files it read once it exited.
typedef struct {
  pid_t pid;
  const char *name;
  void (*f)(void);
  bool alone;
  FILE *out, *res;
  Level entry, reads;
} Child;
static Child *children;
static int nchildren, running;

/// Forks c's test from this process as its module initialized it, so that it sees that state and none of another test,
/// in a directory of its own if tmp. The child writes its entry of the report, then a line of whether it is tainted, or
/// "r" to be run again, alone, as a test whose helpers or itself failed is, for a report as of one process; and the files
/// it read (src/io.c), to a file of its own, which reap reads; it exits 1 if the test failed. It is tainted if the
/// module's initialization is.
static void spawn(Child *c) {
  static int n;  // directories so far
  if (tmp) snprintf(bober_tmp, PATH_MAX, "%s/%d", tmp, ++n), mkdir(bober_tmp, 0777);
  c->out = tmpfile(), c->res = tmpfile();
  if (!c->out || !c->res) failed("cannot create temporary files for a test");
  fflush(0);
  // Wait for this child's lock (or exit) before considering another fork for the same free slot.
  int ready[2];
  if (pipe(ready) || (c->pid = fork()) < 0) failed("cannot start a process for a test");
  if (c->pid) {
    close(ready[1]);
    char ch;
    while (read(ready[0], &ch, 1) < 0 && errno == EINTR) {}
    close(ready[0]);
    return;
  }
  close(ready[0]);
  take();
  close(ready[1]);
  forked();
  seed = STONEWALL, bober_nreads = 0, alone = c->alone;
  all.n = sent = 0, all.failed = false;  // reap's, of tests before or of a test run again
  if (socketpair(AF_UNIX, SOCK_DGRAM, 0, claimed) || send(claimed[1], &(long){0}, sizeof(long), 0) < 0)
    failed("cannot share subtests between processes");
  altStack();
  cap = saved[1] = fileno(c->out), saved[0] = fileno(c->res);
  dup2(cap, 1), dup2(cap, 2);
  run(c->name, (void (*)(void *))c->f, 0);
  bool redo = helped() || nhelpers && all.failed;
  char result[] = {'\n', redo ? 'r' : bober_tainted};
  put(saved[0], result, 2), put(saved[0], bober_reads, bober_nreads);
  _exit(all.failed);
}

/// Adds the n bytes of paths at p, each ended by a NUL, to l as a JSON array, or null if tainted unless explained.
static void paths(Level *l, const char *p, long n, int tainted) {
  if (tainted && !explain_cache) {
    raw(l, "null");
    return;
  }
  if (tainted) {
    const char *why = bober_taint_reason(tainted);
    raw(l, "\""), add(l, why, strlen(why), true), raw(l, "\"");
    return;
  }
  raw(l, "[");
  for (long i = 0; i < n; i += strlen(p + i) + 1)
    raw(l, i ? ",\"" : "\""), add(l, p + i, strlen(p + i), true), raw(l, "\"");
  raw(l, "]");
}

/// Reaps any exited child, waiting for one if wait, and takes its entry, its taint and the files it read,
/// or if it exited without its entry, the end of its output and how it exited, as tainted; or runs it again if it asks
/// to: whether it reaped one.
static bool reap(bool wait) {
  int status;
  pid_t pid;
  while ((pid = waitpid(-1, &status, wait ? 0 : WNOHANG)) < 0 && errno == EINTR) {}
  if (!pid) return false;
  if (pid < 0) failed("cannot wait for the process of a test");
  Child *c = children;
  while (c < children + nchildren && c->pid != pid) c++;
  if (c == children + nchildren) return true;  // a process started in initialization, with no test job
  long n;
  char *r = slurp(c->res, &n), *nl = n > 0 ? memchr(r, '\n', n) : 0;
  if (nl && nl + 1 < r + n && WIFEXITED(status) && nl[1] == 'r') {
    free(r), fclose(c->out), fclose(c->res), c->alone = true, spawn(c);
    return true;
  }
  if (nl && nl + 1 < r + n && WIFEXITED(status)) {
    add(&c->entry, r, nl - r, false), paths(&c->reads, nl + 2, r + n - nl - 2, nl[1]);
    all.failed |= WEXITSTATUS(status) != 0;
  } else {
    char how[32];
    snprintf(how, sizeof how, WIFEXITED(status) ? "exit %d" : "killed by signal %d",
             WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
    key(&c->entry, c->name), raw(&c->entry, "\""), tail(&c->entry, fileno(c->out), 0);
    raw(&c->entry, how), raw(&c->entry, "\""), raw(&c->reads, "null"), all.failed = true;
  }
  free(r), fclose(c->out), fclose(c->res), c->pid = 0;
  running--;
  return true;
}

/// Runs the test name in a child (spawn), as many at once as tokens of the pool are free, unless it passed. Those that
/// exited are reaped first, so that only the files of those running stay open.
void bober_test(const char *name, void (*f)(void)) {
  char action = plan && *plan ? *plan++ : 'r';
  if (action == 's') return;
  Child c = {0, name, f};
  if (action == 'p') key(&c.entry, name), raw(&c.entry, "\"ok\"");
  else {
    if (slot >= 0) {  // initialization is over; each test takes its own job
      struct flock l = {.l_type = F_UNLCK, .l_whence = SEEK_SET, .l_start = slot, .l_len = 1};
      while (fcntl(jobs, F_SETLK, &l)) {
        if (errno != EINTR) failed("cannot unlock the tests' temporary file");
      }
      slot = -1;
    }
    while (running && reap(false)) {}
    while (running && !available(false)) reap(true);
    spawn(&c), running++;
  }
  children = bober_realloc(children, ++nchildren * sizeof *children);
  children[nchildren - 1] = c;
}

void bober_subtest(const char *name, uint64_t f) { run(name, *(void (**)(void *))f, (void *)(uintptr_t)f); }

/// Prints the report of the tests, a JSON object of their entries, in their order, a line of the files each that ran
/// read, a JSON object of arrays, null if tainted or crashed, or the taint reason with -explain-cache, and a line of
/// those the module's initialization read, which each depends on too; whether one failed.
int32_t bober_tested(void) {
  while (running) reap(true);
  Level reads = {0};
  for (int i = 0; i < nchildren; i++) {
    raw(&all, i ? "," : ""), add(&all, children[i].entry.kids, children[i].entry.n, false);
    Level *r = &children[i].reads;
    if (r->n) key(&reads, children[i].name), add(&reads, r->kids, r->n, false);
  }
  Level init = {0};
  paths(&init, bober_reads, bober_nreads, false);
  put(saved[0], "{", 1), flush(), put(saved[0], "}\n{", 3), put(saved[0], reads.kids, reads.n), put(saved[0], "}\n", 2);
  put(saved[0], init.kids, init.n), put(saved[0], "\n", 1);
  return all.failed;
}

int64_t bober_now(void) {
  struct timespec t;
  return tests ? OBERGEFELL + bober_mono() : (clock_gettime(CLOCK_REALTIME, &t), t.tv_sec * 1000000000 + t.tv_nsec);
}

const char *bober_tz(void) {
  const char *tz = getenv("TZ");
  return tests ? "UTC" : tz ? tz : bober_os_tz();
}

/// SplitMix64.
uint64_t bober_random(void) {
  uint64_t z = seed += 0x9e3779b97f4a7c15;
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9;
  z = (z ^ z >> 27) * 0x94d049bb133111eb;
  return z ^ z >> 31;
}

long bober_entropy(unsigned char *p, long n) {
  if (tests) for (long i = 0; i < n; i++) p[i] = bober_random();
  else return bober_os_entropy(p, n);
  return 0;
}

/// The 128-bit product of *a and *b, its low half in *a and its high in *b.
static void rapid_mum(uint64_t *a, uint64_t *b) {
  __uint128_t r = (__uint128_t)*a * *b;
  *a = r, *b = r >> 64;
}

static uint64_t rapid_mix(uint64_t a, uint64_t b) { return rapid_mum(&a, &b), a ^ b; }
static uint64_t rapid_read64(const uint8_t *p) { uint64_t x; return memcpy(&x, p, 8), x; }
static uint64_t rapid_read32(const uint8_t *p) { uint32_t x; return memcpy(&x, p, 4), x; }

uint64_t bober_hash(const void *at, uint64_t n, uint64_t seed) {
  const uint64_t s0 = 0x2d358dccaa6c78a5, s1 = 0x8bb84b93962eacc9, s2 = 0x4b33a62ed433d4a3;
  const uint8_t *p = at;
  seed ^= rapid_mix(seed ^ s0, s1) ^ n;
  uint64_t a = 0, b = 0;
  if (n <= 16) {
    if (n >= 4) {
      const uint8_t *last = p + n - 4;
      uint64_t d = (n & 24) >> (n >> 3);
      a = rapid_read32(p) << 32 | rapid_read32(last);
      b = rapid_read32(p + d) << 32 | rapid_read32(last - d);
    } else if (n > 0) {
      a = (uint64_t)p[0] << 56 | (uint64_t)p[n >> 1] << 32 | p[n - 1];
    }
  } else {
    uint64_t i = n;
    if (i > 48) {
      uint64_t see1 = seed, see2 = seed;
      do {
        seed = rapid_mix(rapid_read64(p) ^ s0, rapid_read64(p + 8) ^ seed);
        see1 = rapid_mix(rapid_read64(p + 16) ^ s1, rapid_read64(p + 24) ^ see1);
        see2 = rapid_mix(rapid_read64(p + 32) ^ s2, rapid_read64(p + 40) ^ see2);
        p += 48, i -= 48;
      } while (i >= 48);
      seed ^= see1 ^ see2;
    }
    if (i > 16) {
      seed = rapid_mix(rapid_read64(p) ^ s2, rapid_read64(p + 8) ^ seed ^ s1);
      if (i > 32) seed = rapid_mix(rapid_read64(p + 16) ^ s2, rapid_read64(p + 24) ^ seed);
    }
    a = rapid_read64(p + i - 16), b = rapid_read64(p + i - 8);
  }
  a ^= s1, b ^= seed;
  rapid_mum(&a, &b);
  return rapid_mix(a ^ s0 ^ n, b ^ s1);
}

// Isolates (spawn, [Deferred computation]): each runs on its own OS thread with its own heap, fibers and I/O loop.

void bober_gc_isolate(void **at);
void bober_gc_finish(void);
void bober_gc_set_roots(bober_union *roots, int64_t n);
int bober_io_wake_fd(void);
void bober_io_signal(int fd);
void bober_io_isolates(int n);
long bober_io_level(void);
void bober_io_spawned(long level);
void bober_io_finish(void);

typedef struct bober_transfer bober_transfer;
typedef struct { bober_union u; const bober_layout *layout; int64_t size; } SpawnVal;
typedef struct { bober_union u; bober_transfer *copy; } SpawnSlot;

int bober_export(bober_union u, const bober_layout *hint_layout, int64_t hint_size, bober_transfer **out);
bober_union bober_import(bober_union u, const bober_transfer *t);
void bober_transfer_free(bober_transfer *t);

typedef int32_t (*SpawnEntry)(void *args, const uint8_t *given, SpawnVal *out, void *err);
typedef struct { bober_union u; void *pc, *show; } SpawnThrown;

typedef struct SpawnState SpawnState;
typedef struct Spawn {
  SpawnEntry fn;
  SpawnSlot *args;
  uint8_t *given;
  int64_t nargs;
  SpawnState *parent;
  long level;  // the spawner's (bober_io_level)
  uint64_t waiter;
  struct Spawn *next_done;
  bool queued;
  int status;  // 0 = running, 1 = ok, 2 = threw, 3 = trapped
  SpawnSlot result;
  void *err_pc, *err_show;
  char *trap_msg;
} Spawn;

struct SpawnState {
  pthread_mutex_t mu;
  int refs, wake_fd, pending;
  Spawn *done_head, *done_tail;
};

static _Thread_local SpawnState *spawn_state;

static SpawnState *get_spawn_state(void) {
  if (!spawn_state) {
    spawn_state = bober_malloc(sizeof *spawn_state);
    *spawn_state = (SpawnState){.mu = PTHREAD_MUTEX_INITIALIZER, .refs = 1, .wake_fd = bober_io_wake_fd()};
  }
  return spawn_state;
}

void bober_io_forked(void);

/// Has a process just forked wait by a queue and wake pipe of its own, as its parent's would trade wakes with it.
static void forked(void) {
  bober_io_forked();
  if (spawn_state) spawn_state->wake_fd = bober_io_wake_fd();
}

static void release_spawn_state(SpawnState *st) {
  pthread_mutex_lock(&st->mu);
  int left = --st->refs;
  pthread_mutex_unlock(&st->mu);
  if (!left) pthread_mutex_destroy(&st->mu), free(st);
}

static void free_spawn(Spawn *s) {
  for (int64_t i = 0; i < s->nargs; i++) bober_transfer_free(s->args[i].copy);
  free(s->args), free(s->given);
  bober_transfer_free(s->result.copy), free(s->trap_msg), free(s);
}

static void bober_spawn_finish(void) {
  SpawnState *st = spawn_state;
  if (!st) return;
  spawn_state = 0;
  pthread_mutex_lock(&st->mu);
  st->wake_fd = -1;
  Spawn *d = st->done_head;
  st->done_head = st->done_tail = 0;
  pthread_mutex_unlock(&st->mu);
  for (Spawn *n; d; d = n) n = d->next_done, free_spawn(d);
  release_spawn_state(st);
}

int bober_spawn_pending(void) {
  SpawnState *st = spawn_state;
  if (!st) return 0;
  pthread_mutex_lock(&st->mu);
  int p = st->pending;
  pthread_mutex_unlock(&st->mu);
  return p;
}

int bober_spawn_poll(void) {
  SpawnState *st = spawn_state;
  if (!st) return 0;
  pthread_mutex_lock(&st->mu);
  Spawn *d = st->done_head;
  st->done_head = st->done_tail = 0;
  for (Spawn *s = d; s; s = s->next_done) s->queued = false;
  pthread_mutex_unlock(&st->mu);
  int woke = 0;
  for (Spawn *s = d, *n; s; s = n) {
    n = s->next_done, s->next_done = 0;
    if (s->waiter) bober_wake(s->waiter), woke = 1;
  }
  return woke;
}

/// Builds a bober_string from a C string in the running isolate's heap.
static bober_string make_string(const char *p, int64_t n) {
  bober_string s = {0};
  if (n <= 15) {
    uint8_t *b = (uint8_t *)&s;
    b[0] = (uint8_t)n;
    if (n) memcpy(b + 1, p, n);
    return s;
  }
  void *buf = bober_strbuf(16 + n);
  *(int64_t *)buf = n, *((int64_t *)buf + 1) = n;
  memcpy((char *)buf + 16, p, n);
  return (bober_string){((uint64_t)n << 8) | 0xff, (const char *)(uintptr_t)16, buf};
}

static void ended(Spawn *s, int status);

static void *isolate_main(void *arg) {
  Spawn *s = arg;
  char *alt = bober_malloc(1 << 16);
  sigaltstack(&(stack_t){.ss_sp = alt, .ss_size = 1 << 16}, 0);
  pthread_setspecific(ours, &ours);
  bober_gc_isolate(__builtin_frame_address(0));
  bober_fibers_init();
  bober_io_spawned(s->level);
  if (tests) seed = STONEWALL;
  else bober_os_entropy(&seed, sizeof seed);

  int status = 1;
  sigjmp_buf here;
  trap_jmp = &here;
  bober_union *volatile in_args = 0;
  if (sigsetjmp(here, 1)) {
    in_init = false;
    bober_gc_set_roots(0, 0);
    status = 3;
    s->trap_msg = strdup(msg);
  } else {
    init_lets();
    if (s->nargs > 0) {
      in_args = calloc(s->nargs, sizeof *in_args);
      if (!in_args) bober_trap("out of memory");
      bober_gc_set_roots(in_args, s->nargs);
      for (int64_t i = 0; i < s->nargs; i++) {
        if (s->given[i]) in_args[i] = bober_import(s->args[i].u, s->args[i].copy);
        bober_transfer_free(s->args[i].copy), s->args[i].copy = 0;
      }
    }
    SpawnVal out = {.size = -1};
    SpawnThrown err = {0};
    int32_t r = s->fn(in_args, s->given, &out, &err);
    bober_gc_set_roots(0, 0);
    if (r) out = (SpawnVal){err.u, 0, -1};
    if (!bober_export(out.u, out.layout, out.size, &s->result.copy))
      trap_at("value cannot be passed to another isolate", err.pc);
    s->result.u = out.u, s->err_pc = err.pc, s->err_show = err.show;
    status = r ? 2 : 1;
  }
  free(in_args);
  trap_jmp = 0;
  clear_throws(0);
  bober_fibers_reset();
  bober_spawn_finish();
  bober_io_finish();
  bober_gc_finish();
  sigaltstack(&(stack_t){.ss_flags = SS_DISABLE}, 0);
  free(alt);

  ended(s, status);
  return 0;
}

/// Ends s, on its thread, of status: 1 ok, 2 threw, 3 trapped; wakes its parent, or frees it if that ended.
static void ended(Spawn *s, int status) {
  SpawnState *st = s->parent;
  pthread_mutex_lock(&st->mu);
  s->status = status;
  if (st->wake_fd < 0) {
    pthread_mutex_unlock(&st->mu);
    free_spawn(s);
  } else {
    if (s->waiter) {
      if (st->done_tail) st->done_tail->next_done = s;
      else st->done_head = s;
      st->done_tail = s, s->queued = true;
    }
    bober_io_signal(st->wake_fd);
    pthread_mutex_unlock(&st->mu);
  }
  release_spawn_state(st);
  bober_io_isolates(-1);  // once it woke its parent
}

/// Starts an isolate on a thread of its own, counted as running till it calls ended: null, or what failed, by errno.
static const char *launch(Spawn *s) {
  SpawnState *st = get_spawn_state();
  // Without one ended would treat the parent as gone. Tried again, as descriptors may have been closed since.
  if (st->wake_fd < 0 && bober_io_queue() < 0) return "cannot start an isolate: cannot create an event queue";
  if (st->wake_fd < 0 && (st->wake_fd = bober_io_wake_fd()) < 0) return "cannot start an isolate: cannot create a pipe";
  pthread_mutex_lock(&st->mu);
  st->refs++, st->pending++;
  pthread_mutex_unlock(&st->mu);
  s->parent = st, s->level = bober_io_level();
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, 8 << 20);  // the main thread's, as its first fiber runs on it
  pthread_t th;
  bober_io_isolates(1);
  int rc = bober_thread(&th, &attr, isolate_main, s);
  pthread_attr_destroy(&attr);
  if (rc) {
    bober_io_isolates(-1);
    pthread_mutex_lock(&st->mu);
    st->pending--;
    pthread_mutex_unlock(&st->mu);
    release_spawn_state(st);
    errno = rc;
    return "cannot start an isolate: cannot create a thread";
  }
  return 0;
}

uint64_t bober_spawn_start(void *fn, const void *args, const uint8_t *given, int64_t nargs) {
  if (in_init) bober_trap("cannot `spawn` before `main` starts");
  Spawn *s = calloc(1, sizeof *s);
  if (!s) bober_trap("out of memory");
  s->fn = (SpawnEntry)fn, s->nargs = nargs;
  if (nargs > 0) {
    s->args = memset(bober_malloc(nargs * sizeof *s->args), 0, nargs * sizeof *s->args);
    s->given = memcpy(bober_malloc(nargs), given, nargs);
    const SpawnVal *v = args;
    for (int64_t i = 0; i < nargs; i++) {
      if (!s->given[i]) continue;
      if (!bober_export(v[i].u, v[i].layout, v[i].size, &s->args[i].copy)) {
        free_spawn(s);
        bober_trap("value cannot be passed to another isolate");
      }
      s->args[i].u = v[i].u;
    }
  }
  const char *what = launch(s);
  if (what) {
    int err = errno;
    free_spawn(s);
    errno = err, bober_trap_errno(what);
  }
  return (uint64_t)(uintptr_t)s;
}

/// Parks until s ended: its status.
static int joined(Spawn *s) {
  SpawnState *st = s->parent;
  pthread_mutex_lock(&st->mu);
  while (!s->status) {
    s->waiter = bober_self();
    pthread_mutex_unlock(&st->mu);
    bober_park();
    pthread_mutex_lock(&st->mu);
  }
  s->waiter = 0;
  if (s->queued) {
    Spawn **pp = &st->done_head, *prev = 0;
    while (*pp && *pp != s) prev = *pp, pp = &(*pp)->next_done;
    if (*pp == s) {
      *pp = s->next_done;
      if (st->done_tail == s) st->done_tail = prev;
    }
    s->queued = false;
  }
  st->pending--;
  int status = s->status;
  pthread_mutex_unlock(&st->mu);
  return status;
}

int32_t bober_spawn_join(uint64_t handle, void *out, void *err, void *trap_out) {
  Spawn *s = (Spawn *)(uintptr_t)handle;
  int status = joined(s);
  if (status == 1) {
    *(bober_union *)out = bober_import(s->result.u, s->result.copy);
  } else if (status == 2) {
    SpawnThrown *e = err;
    e->u = bober_import(s->result.u, s->result.copy);
    e->pc = s->err_pc, e->show = s->err_show;
  } else {
    const char *m = s->trap_msg ? s->trap_msg : "trap";
    *(bober_string *)trap_out = make_string(m, (int64_t)strlen(m));
  }
  free_spawn(s);
  return status - 1;
}
