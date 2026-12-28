//! io_uring as src/io.c submits file jobs to it, a part of that file; where there is none, or as in Android's apps,
//! which are killed for asking, none of them are taken, and workers do them.

#if defined(__linux__) && !defined(__ANDROID__) && __has_include(<linux/io_uring.h>)
#include <linux/io_uring.h>
#include <linux/stat.h>
#include <sys/syscall.h>
#endif
#ifdef IORING_FEAT_SINGLE_MMAP
/// One ring per isolate. Keep at most one outstanding job per slot so every completion fits.
/// Jobs beyond that limit stay parked on the isolate's FIFO until a completion returns a slot.
enum { RING_SIZE = 256 };
typedef struct {
  int fd;
  bool disabled;
  char *map;
  size_t size;
  unsigned *sq_head, *sq_tail, *cq_head, *cq_tail, cq_mask;
  struct io_uring_sqe *sqes;
  struct io_uring_cqe *cqes;
  unsigned busy, slots[RING_SIZE];
  Job *first, *last;
  Job *jobs[RING_SIZE];
  unsigned features;
} Ring;
static _Thread_local Ring ring;

static bool open_ring(void) {
  ring.disabled = true;
  if (bober_io_queue() < 0) return false;
  struct io_uring_params p = {0};
  int fd = syscall(SYS_io_uring_setup, RING_SIZE, &p);
  if (fd < 0) return false;
  if (!(p.features & IORING_FEAT_SINGLE_MMAP) || p.sq_entries != RING_SIZE || p.cq_entries < RING_SIZE)
    return close(fd), false;
  size_t size = p.sq_off.array + RING_SIZE * sizeof(unsigned);
  size_t cq = p.cq_off.cqes + p.cq_entries * sizeof *ring.cqes;
  if (cq > size) size = cq;
  char *map = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, IORING_OFF_SQ_RING);
  if (map == MAP_FAILED) return close(fd), false;
  size_t bytes = RING_SIZE * sizeof *ring.sqes;
  struct io_uring_sqe *sqes = mmap(0, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, IORING_OFF_SQES);
  if (sqes == MAP_FAILED) return munmap(map, size), close(fd), false;
  if (bober_os_watch_in(io.q, fd) < 0)
    return munmap(sqes, bytes), munmap(map, size), close(fd), false;
  for (unsigned i = 0; i < RING_SIZE; i++) ((unsigned *)(map + p.sq_off.array))[i] = i;
  ring = (Ring){.features = p.features, .fd = fd, .map = map, .size = size, .sqes = sqes, .cq_mask = p.cq_entries - 1,
                .cqes = (void *)(map + p.cq_off.cqes),
                .sq_head = (void *)(map + p.sq_off.head), .sq_tail = (void *)(map + p.sq_off.tail),
                .cq_head = (void *)(map + p.cq_off.head), .cq_tail = (void *)(map + p.cq_off.tail)};
  for (unsigned i = 0; i < RING_SIZE; i++) ring.slots[i] = i;
  return true;
}

static bool submit_ring(Job *j) {
  // A mapping or a duplicate can keep a flock alive. Unlock and close together on a worker.
  if (j->op == FILE_LIST || (j->op == FILE_CLOSE && j->flags)) return false;
  if (ring.disabled || (!ring.map && !open_ring())) return false;
  j->queued = 0;
  if (ring.last) ring.last->queued = j;
  else ring.first = j;
  ring.last = j;
  return true;
}

static Job *take_ring(void) {
  Job *j = ring.first;
  if (!(ring.first = j->queued)) ring.last = 0;
  j->queued = 0;
  return j;
}

static bool prepare(Job *j, unsigned tail) {
  unsigned slot = ring.slots[ring.busy];
  struct io_uring_sqe sqe = {.fd = j->fd, .user_data = slot};
  switch (j->op) {
  case FILE_SYNC: sqe.opcode = IORING_OP_FSYNC; break;
#ifdef IORING_FEAT_RW_CUR_POS
  case FILE_READ: case FILE_WRITE: case FILE_WRITE_AT:
    if (!(ring.features & IORING_FEAT_RW_CUR_POS)) return false;
    sqe.opcode = j->op == FILE_READ ? IORING_OP_READ : IORING_OP_WRITE;
    sqe.off = j->op == FILE_WRITE_AT ? j->offset : -1;
    sqe.addr = (uintptr_t)j->data;
    sqe.len = j->len;
    break;
  case FILE_OPEN:
    sqe.opcode = IORING_OP_OPENAT;
    sqe.fd = AT_FDCWD, sqe.addr = (uintptr_t)j->path, sqe.open_flags = j->flags, sqe.len = 0666;
    break;
  case FILE_CLASSIFY: case FILE_STAT:
    sqe.opcode = IORING_OP_STATX;
    sqe.off = (uintptr_t)j->info;
    if (j->op == FILE_CLASSIFY) {
      sqe.addr = (uintptr_t)"", sqe.statx_flags = AT_EMPTY_PATH, sqe.len = STATX_TYPE;
    } else {
      sqe.fd = AT_FDCWD, sqe.addr = (uintptr_t)j->path, sqe.statx_flags = j->flags;
      sqe.len = STATX_BASIC_STATS | STATX_BTIME;
    }
    break;
  case FILE_CLOSE:
    if (!(ring.features & IORING_FEAT_RW_CUR_POS)) return false;
    sqe.opcode = IORING_OP_CLOSE;
    break;
#endif
#ifdef IORING_FEAT_CQE_SKIP
  case FILE_MKDIR:
    sqe.opcode = IORING_OP_MKDIRAT;
    sqe.fd = AT_FDCWD, sqe.addr = (uintptr_t)j->path, sqe.len = 0777;
    break;
  case FILE_REMOVE:
    sqe.opcode = IORING_OP_UNLINKAT;
    sqe.fd = AT_FDCWD, sqe.addr = (uintptr_t)j->path, sqe.unlink_flags = j->flags;
    break;
  case FILE_RENAME:
    sqe.opcode = IORING_OP_RENAMEAT;
    sqe.fd = AT_FDCWD, sqe.addr = (uintptr_t)j->path, sqe.len = AT_FDCWD, sqe.off = (uintptr_t)(j->path + j->len);
    break;
#endif
  default: return false;
  }
  ring.sqes[tail % RING_SIZE] = sqe;
  ring.jobs[slot] = j, ring.busy++;
  return true;
}

static Job *release_slot(unsigned slot) {
  Job *j = ring.jobs[slot];
  ring.jobs[slot] = 0, ring.slots[--ring.busy] = slot;
  return j;
}

static void fallback(Job *j) {
  long r = queue_job(j);
  if (r) deliver(j, r);
}

/// Only wait inside enter when no socket, timer, worker, child or spawn can also wake this isolate.
static bool ring_alone(long waiting) {
  return waiting == ring.busy && !io.children && !io.jobs && !bober_spawn_pending();
}

/// Only the isolate publishes SQEs. Without SQPOLL the kernel can advance the head only inside enter.
/// A partial submission leaves a suffix to submit again. Never replay a consumed open, close or write.
static void flush_ring(bool wait) {
  if (!ring.first || ring.busy == RING_SIZE) return;
  unsigned head = *ring.sq_tail, tail = head;
  while (ring.first && ring.busy < RING_SIZE) {
    Job *j = take_ring();
    if (!ring.disabled && prepare(j, tail)) tail++;
    else fallback(j);
  }
  if (head == tail) return;
  __atomic_store_n(ring.sq_tail, tail, __ATOMIC_RELEASE);
  bool only = wait && ring_alone(io.waiting);
  while (head != tail) {
    long n = syscall(SYS_io_uring_enter, ring.fd, tail - head, only, only ? IORING_ENTER_GETEVENTS : 0, 0, 0);
    unsigned taken = __atomic_load_n(ring.sq_head, __ATOMIC_ACQUIRE);
    if (taken != head || (n < 0 && errno == EINTR)) {
      head = taken;
      continue;
    }
    __atomic_store_n(ring.sq_tail, head, __ATOMIC_RELEASE);
    ring.disabled = n < 0 && errno != EAGAIN && errno != EBUSY;
    while (head != tail) fallback(release_slot(ring.sqes[head++ % RING_SIZE].user_data));
    if (ring.disabled) while (ring.first) fallback(take_ring());
    break;
  }
}

static void drain_ring(bool cancel) {
  unsigned head = *ring.cq_head, tail = __atomic_load_n(ring.cq_tail, __ATOMIC_ACQUIRE);
  while (head != tail) {
    struct io_uring_cqe c = ring.cqes[head & ring.cq_mask];
    __atomic_store_n(ring.cq_head, ++head, __ATOMIC_RELEASE);
    Job *j = release_slot(c.user_data);
    // Take ownership before cancellation can discard the result. Never retry a completed close by number.
    if (j->op == FILE_OPEN && c.res >= 0) j->fd = c.res;
    if (j->op == FILE_CLOSE) j->fd = -1;
    if (cancel) {
      free_job(j);
      continue;
    }
    long r = c.res;
    if (j->op == FILE_OPEN && r >= 0) {
      // Classify the opened descriptor, not a path that could have changed since open.
      j->op = FILE_CLASSIFY;
      if (!(r = submit(j))) continue;
    } else if (j->op == FILE_REMOVE && r == -EISDIR && !j->flags) {
      j->flags = AT_REMOVEDIR;
      if (!(r = submit(j))) continue;
    } else if (j->op != FILE_CLOSE && (r == -EOPNOTSUPP || r == -ENOSYS || r == -EINVAL)) {
      if (!(r = queue_job(j))) continue;
    } else if (j->op == FILE_CLASSIFY && !r) j->regular = S_ISREG(((struct statx *)j->info)->stx_mode);
    deliver(j, r == -EINTR || r == -EAGAIN ? BOBER_IO_AGAIN : r);
  }
}

static bool ring_busy(void) { return ring.busy || ring.first; }

static void unmap_ring(void) {
  munmap(ring.sqes, RING_SIZE * sizeof *ring.sqes), munmap(ring.map, ring.size), close(ring.fd);
}

/// Closing the ring alone need not finish kernel accesses to job buffers. Reap any stragglers off the
/// isolate, without following a single pointer into its fibers or its descriptor table.
static void *reap_ring(void *saved) {
  if (saved) ring = *(Ring *)saved, free(saved);
  while (ring.busy) {
    if (syscall(SYS_io_uring_enter, ring.fd, 0, 1, IORING_ENTER_GETEVENTS, 0, 0) < 0 && errno != EINTR)
      perror("cannot wait for I/O"), bober_end();
    drain_ring(true);
  }
  unmap_ring();
  return 0;
}

/// A fork leaves the parent's queue and completions untouched, but the child's copies of waiting fibers
/// must still wake. On reset, discard results without following waits on unwound stacks.
static void close_ring(bool forked) {
  ring.disabled = false;
  if (!ring.map) return;
  while (ring.first) {
    Job *j = take_ring();
    if (forked) deliver(j, -ECANCELED);
    else free_job(j);
  }
  if (!forked) {
    watch(ring.fd, DEL);
    drain_ring(true);
    if (ring.busy) {
      Ring *saved = malloc(sizeof *saved);
      pthread_t thread;
      if (saved) *saved = ring;
      if (saved && !pthread_create(&thread, 0, reap_ring, saved)) pthread_detach(thread);
      else free(saved), reap_ring(0);  // only under resource exhaustion
    } else unmap_ring();
  } else unmap_ring();
  if (forked)
    for (int i = 0; i < RING_SIZE; i++)
      if (ring.jobs[i]) deliver(ring.jobs[i], -ECANCELED);
  ring = (Ring){0};
}

/// Whether an event of fd id is the ring's.
static bool ring_event(int id) { return ring.map && id == ring.fd; }

/// Whether completions are there to be drained with no system call, as those of cached metadata often are inside enter.
static bool ring_ready(void) {
  return ring.busy && *ring.cq_head != __atomic_load_n(ring.cq_tail, __ATOMIC_ACQUIRE);
}
#else
static bool ring_busy(void) { return false; }
static bool ring_ready(void) { return false; }
static bool ring_alone(long waiting) { return false; }
static bool ring_event(int id) { return false; }
static void flush_ring(bool wait) {}
static void drain_ring(bool cancel) {}
static bool submit_ring(Job *j) { return false; }
static void close_ring(bool forked) {}
#endif
