//! The run time that compiled code and std link against: memory, the stack, the program and I/O. What has a body
//! expressible in bober is in builtin/, which imports this as a C header.

#pragma once
#include <stdint.h>

// Memory, which the collector (src/gc.c) frees and moves.

/// Where the refs in a value are: its size, a multiple of 8, and a bit for each 8 bytes of it, set for a ref.
typedef struct { int64_t size; uint64_t refs[]; } bober_layout;
/// n new zero bytes, 16-aligned, of values laid out as l, or of none holding a ref if l is null: a ref, which may
/// point into them anywhere. It may collect, so that refs held across it move.
void *bober_alloc(int64_t n, const bober_layout *l);
/// Collects now if allocating n more bytes would, n the sizes of the allocations that follow, each rounded up to 16:
/// before any other call that may collect, those then do not, so that refs held across them stay.
void bober_reserve(int64_t n);
/// Collects the running isolate's heap now, a major collection if full, otherwise a minor one.
void bober_collect(int full);
/// For how many ns the running isolate should have waited before bober_gc_wait, which collects its heap and gives the
/// memory freed back, is worth its time, if it may wait for up to most; 0 if it is not, as when little was allocated.
int64_t bober_gc_patience(int64_t most);
void bober_gc_wait(void);
/// Counts n bytes less as allocated: of a buffer made next, those that bober_io_map maps a file's over, less what
/// lets mapping many collect before the heap's addresses run out.
void bober_unallocated(int64_t n);
/// n new zero bytes for a string's buffer, in pages of their own, by which a value crossing isolates has its strings
/// copied.
void *bober_strbuf(int64_t n);
/// 1 if p points into a frozen page (read-only const data shared by all isolates), else 0.
int bober_frozen(void *p);
/// Leaves the heap's address space never used out of a core dump; for a crash.
void bober_gc_undumped(void);
/// The base address of this isolate's top-level let variables.
char *bober_lets_base(void);
/// True once the const phase (isolate zero) has ended, including while initializing an isolate's lets.
int bober_lets_started(void);
/// Freezes everything reachable from top-level consts into read-only pages and starts the primary isolate's heap.
void bober_freeze(void);
/// Appends a module's let initializer while running the const pass.
void bober_add_lets(void (*fn)(void));
/// Appends fn if given, then runs the list for the first isolate. Each spawn replays the same list.
void bober_set_lets_init(void (*fn)(void));
/// Starts fn in a new isolate on a new OS thread with the exported arguments; returns a handle for bober_spawn_join.
uint64_t bober_spawn_start(void *fn, const void *args, const uint8_t *given, int64_t nargs);
/// Parks the calling fiber until the spawned isolate finishes, then imports its result, throw or trap message:
/// returns 0 (result in out), 1 (thrown in err) or 2 (trap message in trap_out).
int32_t bober_spawn_join(uint64_t handle, void *out, void *err, void *trap_out);
/// The bytes of a page of the heap. An object of more has pages of its own, from one's start, and never moves; once it
/// is not reached, they are mapped anew, which unmaps what bober_io_map mapped there but its first.
#define BOBER_PAGE (1 << 16)
/// Marks the card of place p, where a ref may have been stored, as the write barrier of compiled code does.
void bober_written(void *p);
/// Copies the n bytes at from, which may hold refs, to place to, and marks each card they are on.
void bober_move(void *to, const void *from, int64_t n);
/// A number that is p's alone while what p points into lives, however it moves, and may be another's after: where p
/// is once old (src/gc.c), as is 0 for null.
uint64_t bober_id(void *p);
/// n bytes from C's malloc, which the collector neither moves nor frees, for C to hold; exits if out of memory.
void *bober_malloc(uint64_t n);
/// p, from bober_malloc, moved to n bytes as C's realloc does; exits if out of memory.
void *bober_realloc(void *p, uint64_t n);
/// Frees p, from bober_malloc; nothing if p is null.
void bober_free(void *p);

/// A string as bober holds it, 24 bytes (builtin/string.bob): here a long one, its length after the 0xff of its first
/// byte and its bytes at the address of its second word, its ref null.
typedef struct { uint64_t head; const char *bytes; void *ref; } bober_string;
/// A value as a union holds it: its type's tag, its bits and its ref.
typedef struct { uint64_t tag, bits; void *ref; } bober_union;

// The stack. Locations come from the image's DWARF line tables.

/// Reports what with its stack and exits, or in a test fails just that test.
_Noreturn void bober_trap(const char *what);
/// As bober_trap, of a call of the system that failed, by which what could not be done: errno says why.
_Noreturn void bober_trap_errno(const char *what);
/// Traps as an assert that failed, with how, a string, saying how.
_Noreturn void bober_fail(const uint8_t *how);
/// Whether this process runs the running test's next subtest, which it asks before evaluating its name: not if one of
/// the processes running the test with it claimed it.
int32_t bober_claim(void);
/// Runs the function value f as the subtest name of the running test; a trap in it fails it and the test, which goes on.
void bober_subtest(const char *name, uint64_t f);
/// Makes the pool of n tokens, or with n < 1 of the processors, but one where CI is not set, at least one, that the
/// processes of the tests of programs started after share, so that no more run at once: a program takes one to
/// initialize its module, which its first test then runs by: how many it made.
int32_t bober_jobs(int32_t n);
/// Notes that the tests did what else their results may depend on than their code and the regular files they read, as
/// call C whose import is not @Deterministic (src/lower.bob), so that they are run again (src/io.c, which does so too).
void bober_taint(void);
/// Raises a value as a union holds it, preserving the original return address pc (null on the first throw).
_Noreturn void bober_throw(int64_t tag, int64_t bits, void *ref, void *pc, void *show);

/// The program's argument i, 0 its name, null past the last.
const char *bober_arg(int32_t i);
/// The value of the environment variable name, null if it is unset; in tests none but TMPDIR, the test's directory.
const char *bober_env(const char *name);
/// Ends the program with status, as main returning it does, from any fiber or isolate; in a test traps, "exit(status)".
_Noreturn void bober_exit(uint8_t status);

// Fibers (src/fiber.c), each on a stack of its own, taking turns: one runs until it parks. builtin/fiber.bob builds
// futures on them.

/// Runs f, the address of a function value taking and giving nothing, on a new fiber at once, as nice as the caller;
/// once that parks, the caller runs again first.
void bober_fiber(uint64_t f);
/// The fiber running, as bober_wake takes it.
uint64_t bober_self(void);
/// Parks the fiber running until bober_wake readies it, running those ready meanwhile; traps if none is.
void bober_park(void);
/// Readies fiber f, which parked, to run after those less nice and those as nice readied before it, unless it is ready
/// already.
void bober_wake(uint64_t f);
/// Readies f as bober_wake does, but before every fiber not woken so: for one a signal woke.
void bober_wake_signaled(uint64_t f);
/// Makes the fiber running as nice as nice, 0 at first, and looks for I/O, signals and deadlines without waiting; if
/// that or anything before readied a fiber less nice, runs those first. A fiber that computes long calls it now and
/// then, as nothing else takes turns from it.
void bober_yield(int8_t nice);

// A native event loop called from main, or an app's after bober_init returned, can drive this isolate on its first
// fiber. Call all four functions on that fiber. A callback may start async work but must not park. A nested async call
// still starts eagerly; when the child parks, yields or finishes, the host gets control before the parent continues.

/// A library's start, which an app that owns main calls once, on the thread that will call into Bober: it starts the
/// runtime, initializes the top-level consts and lets and runs main if the program has one, returning its status, else
/// 0. Every export (@C) and these four may then be called on that thread, from any depth; a throw an export does not
/// catch traps, and a call on another thread does, as does a second bober_init. Async work main or an export started
/// runs only as the app steps it, once it opened the host loop; an export the app calls that parks blocks the app
/// till it is woken, or traps if hosted.
int bober_init(int argc, char **argv);
/// Where a call from outside Bober begins on the running thread, and ends, given what bober_call_in gave (src/gc.c).
void **bober_call_in(void);
void bober_call_out(void **was);

/// Enters hosted mode and returns a borrowed descriptor. Watch it for readability; never read or close it.
/// Opening twice, from another fiber or under logical test time traps.
int bober_host_open(void);
/// Recheck after each step or callback: 0 to post another turn, -1 to wait only for readability, otherwise the
/// maximum wait in nanoseconds. Replace any previous timer.
long bober_host_timeout(void);
/// Polls without waiting, then runs the next ready fiber until a park, yield or completion. Returns 1 if a fiber
/// ran, 0 otherwise. A stale notification can legitimately run nothing.
int bober_host_step(void);
/// Restores ordinary scheduling. Stop host notifications first; pending work remains with the isolate.
void bober_host_close(void);

/// Rapidhash V1 (github.com/Nicoshev/rapidhash) of the n bytes at p, seeded with seed: std/hash.bob's hash.
uint64_t bober_hash(const void *p, uint64_t n, uint64_t seed);

// What differs between runs is fixed in tests, so that a test's result depends on its code alone and can be cached.

/// The time in ns since the epoch, in tests a fixed one plus bober_mono's logical time.
int64_t bober_now(void);
/// The local time zone as POSIX's TZ gives it, else what the system calls it, 0 if only a file tells; in tests "UTC".
const char *bober_tz(void);
/// 64 random bits, not for keys; in tests the same ones in each test.
uint64_t bober_random(void);
/// n bytes at p for keys, from the system's CSPRNG; in tests random's. 0, or -errno if that failed.
long bober_entropy(unsigned char *p, long n);
/// The time in ns since a fixed point, which nothing sets back or forward: for deadlines. In tests, bober_logical: it
/// starts at 1, as 0 is none to deadlines. Once no isolate runs and no socket is ready, a wait moves it to the
/// soonest deadline or network timer (src/net.h). A pending file operation or child wait keeps the isolate running,
/// as does waiting for a pipe whose other end a program started has; the isolate's own deadlines still come during that
/// wait for a pipe, or for a child with a timeout, after as much real time. Waiting for other data another process or
/// isolate sends through the kernel does not.
int64_t bober_mono(void);
/// The logical time in tests, which the end of a subtest sets back to where it began, for isolates that still run too;
/// -1 elsewhere. A subtest takes none of what runs around it: a deadline set outside it, by a fiber or an isolate
/// spawned there, comes only once it ended, and one set in it that a wait is still parked on at its end never does.
/// Once one is spawned, it is read and written atomically, as isolates read it while another moves it.
extern int64_t bober_logical;

// I/O, through which std makes every system call, so that it needs no header of the system's: src/io.c translates
// each for where it runs, through its libc. A call gives a result >= 0 or a failure < 0, which only bober_io_kind
// reads. A socket call that would block gives BOBER_IO_AGAIN. The caller parks until it is ready (bober_io_ready)
// and calls again. Socket calls taking buffers never park. Regular file writes copy their input before parking.
// Regular file reads and directory listings need storage that stays at the same address until they return.
// Open, stat, directory listings, mkdir, rename, remove and file close park the calling fiber. Paths are copied.
// Paths, hosts, modes and nets are C strings; a timeout is in ns, 0 for none.

/// What a call on a socket gives that would block, below every failure.
#define BOBER_IO_AGAIN (-0x10000)
/// The bytes a host takes, an IP or a Unix socket's path, with its NUL.
#define BOBER_IO_HOST 128

/// The kind of IoError (std/io) failure r is.
const char *bober_io_kind(long r);
/// Parks until the socket fd is ready to read or, if write, to write, or is shut down or closed: 0, or a failure once
/// timeout passes. The kernel watches fd from its first wait until bober_io_close.
long bober_io_ready(int fd, int write, long timeout);
/// Parks for ns.
void bober_io_sleep(long ns);
/// As bober_park, but for timeout ns at most: 0 once they passed, else 1.
int bober_io_park(long timeout);
/// Waits for I/O, a child process to exit or the soonest deadline, and wakes the waiting fibers.
/// Called by bober_park once no fiber is ready. Returns 0 if no event can wake a fiber.
int bober_io_wait(void);
/// What bober_io_wait does, but without waiting: for bober_yield.
void bober_io_poll(void);
/// This isolate's queue of the kernel, which bober_io_wait waits on, made if none is yet: its descriptor.
int bober_io_queue(void);
/// The ns till the next deadline or child poll, 0 if due or a signal came, -1 for no limit.
long bober_io_timeout(void);
/// Forgets the fibers waiting and ends the subscriptions to signals of this isolate, before its fibers are dropped.
void bober_io_cancel(void);
/// A descriptor of the file at path, CLOEXEC, opened as fopen's mode, "r", "w", "a" or "x", and "+", opens it.
long bober_io_open(const char *path, const char *mode);
/// Marks a prelude file and its optional malloc buffer for cleanup if reset drops the caller before close.
void bober_io_temporary(int fd, void *buffer);
/// Closes fd, waking what waits on it. One waited on closes only so: the kernel watches by number, which another takes.
long bober_io_close(int fd);
/// Stable read storage shared until the fiber parks again, also available before let initialization.
#define BOBER_IO_CHUNK 65536
void *bober_io_scratch(void);
/// Regular file reads and writes park the fiber and retain the original file across close.
/// Up to n bytes into buf; 0 at the end.
long bober_io_read(int fd, void *buf, unsigned long n);
/// Maps the n bytes of fd from its start at at, a page's address, in place of what is there: privately and read-only.
long bober_io_map(int fd, void *at, unsigned long n);
/// Writes up to n bytes of buf, without SIGPIPE: how many.
long bober_io_write(int fd, const void *buf, unsigned long n);
/// Writes the n bytes of buf at offset at of the file: how many.
long bober_io_write_at(int fd, const void *buf, unsigned long n, unsigned long at);
/// How many bytes the file has.
long bober_io_size(int fd);
/// A descriptor, to read and write, of a new file at path of fd's first n bytes, zeros past its end: copied by the
/// kernel, which shares their blocks where the file system can, else copies its data only, its holes kept.
long bober_io_copy(int fd, const char *path, unsigned long n);
/// Parks the calling fiber until fsync finishes. Closing fd meanwhile leaves the submitted sync on the original file.
long bober_io_sync(int fd);
/// 1 if fd is a terminal, else 0.
long bober_io_isatty(int fd);
/// Locks the file, shared or for fd alone, as flock does, waiting if wait for others' locks to go: 1; else 0.
long bober_io_lock(int fd, int shared, int wait);
long bober_io_mkdir(const char *path);
/// Removes a file or an empty directory.
long bober_io_remove(const char *path);
long bober_io_rename(const char *from, const char *to);
/// Sets the permission bits of the file at path, following a symlink.
long bober_io_chmod(const char *path, unsigned mode);
/// Makes a symlink at path that points to target.
long bober_io_symlink(const char *target, const char *path);
/// What the symlink at path points to, n bytes of it at most, in buf; its length.
long bober_io_readlink(const char *path, void *buf, unsigned long n);
/// The path of the running program's file, symlinks resolved, as a C string in buf, of PATH_MAX bytes; its length.
long bober_io_exe(char *buf);
/// What stat finds: err is 0 or a failure; times are in ns since the epoch, born 0 if unknown; kind is "file",
/// "directory", "symlink" or "other"; perm the permission bits.
typedef struct {
  long err, size, modified, accessed, born;
  const char *kind;
  unsigned perm;
  uint64_t dev, ino, nlink;
  int64_t blocks;  // allocated 512-byte blocks, as in stat(2)
} bober_stat;
/// Of path, not following a last symlink unless follow.
bober_stat bober_io_stat(const char *path, int follow);
/// The entries of the directory at path, without . and .., into the n bytes of buf, each its name, a NUL, its kind as
/// bober_stat has it and a NUL, if they fit: the bytes they take, which are more than n if they do not.
long bober_io_list(const char *path, char *buf, unsigned long n);
// Sockets, of a net, "tcp" for a stream or "udp" for datagrams, at a host and port: an IP, or a Unix socket's path,
// starting with /, and port 0. Each is non-blocking and CLOEXEC, a TCP one with TCP_NODELAY.

/// A socket connecting to host and port, until it is ready to write: its descriptor.
long bober_io_dial(const char *net, const char *host, int port);
/// 0 if fd, ready to write, connected, else the failure.
long bober_io_connected(int fd);
/// A socket bound to host and port, an IP's with SO_REUSEPORT if reuse_port, and but for "udp" listening, an IP's
/// with SO_REUSEADDR: its descriptor.
long bober_io_listen(const char *net, const char *host, int port, int backlog, int reuse_port);
/// A connection to the listening fd: its descriptor.
long bober_io_accept(int fd);
/// A datagram of up to n bytes into buf, its sender's host into host and port into *port: the bytes.
long bober_io_recvfrom(int fd, void *buf, unsigned long n, char *host, int *port);
/// Sends the n bytes of buf as a datagram to host and port: how many.
long bober_io_sendto(int fd, const void *buf, unsigned long n, const char *host, int port);
/// Ends fd's writes, or, if both, its reads too, waking what waits on fd; the peer reads an end.
long bober_io_shutdown(int fd, int both);
/// Closes the connected fd with a reset: the peer's calls fail with ConnectionReset.
long bober_io_reset(int fd);
/// 1 if the connected fd has nothing to read and its peer has not ended, else 0.
int bober_io_idle(int fd);
/// The host of fd, or of its peer, into host: its port.
long bober_io_name(int fd, int peer, char *host);
/// The bytes of the IP text is into ip: 4, 16, or 0 if text is none.
int bober_io_ip(const char *text, unsigned char *ip);
/// The text of the n, 4 or 16, bytes of an IP into text.
void bober_io_ip_text(const unsigned char *ip, int n, char *text);
/// Makes a pipe: what is written to fds[1] can be read from fds[0].
long bober_io_pipe(int *fds);
/// Starts the program file, found in PATH unless it holds a /, with the null-ended argv, in the directory dir unless
/// null: its pid. Its environment is the process's with the changes of the null-ended env, each NAME=value, or NAME to
/// leave it out. Its input, output and errors are fds[0] to fds[2], each this process's own if < 0; those that this
/// process opened block once it started, as programs expect, and are the caller's to close. If detached, as a daemon:
/// in a process group of its own, which the terminal's signals do not reach, reading /dev/null if not fds[0], and by a
/// child that ends at once, so that init is its parent, which waits for it: 0.
long bober_io_start(const char *file, char *const *argv, const char *dir, char *const *env, const int *fds,
                    int detached);
/// Waits for the process pid, parking only the calling fiber, up to timeout ns, 0 for no limit: its exit status, or 128
/// + the signal that ended it. In tests, logical time stands still meanwhile; with a timeout, this isolate's
/// deadlines come as in real time, but not other isolates'.
long bober_io_reap(long pid, long timeout);
/// Kills the process pid, a child of this one, unless its status was taken.
long bober_io_kill(long pid);
/// Runs file with argv to its end, for boot/interp.c: what bober_io_reap gives.
long bober_io_run(const char *file, char *const *argv);

// Signals, by their index in SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGUSR1, SIGUSR2 and SIGWINCH, each a bit of a mask.
// While one is subscribed to, it does nothing but come to each subscription; one of SIGINT, SIGQUIT and SIGTERM that
// comes again to a subscription before it took that ends the process, as by default.

/// A subscription of this isolate to the signals of mask, never 0, which no other isolate uses; 0 if 64 are open.
uint64_t bober_signals_watch(uint32_t mask);
/// Takes the signal of the lowest index that came to subscription s, parking until one does, if no other fiber does:
/// its index, or -1 if woken otherwise or s is closed.
int32_t bober_signals_next(uint64_t s);
/// Ends subscription s, unless it ended, waking who waits on it; the last to a signal leaves it to what handled it
/// before the first.
void bober_signals_close(uint64_t s);
/// Wakes who waits for a signal that came to a subscription of this isolate, as bober_park does first: whether any.
int bober_signals_deliver(void);
/// Raises signal i in this process, which comes before this returns, and in tests, wakes an isolate it came to.
void bober_signals_raise(int32_t i);
