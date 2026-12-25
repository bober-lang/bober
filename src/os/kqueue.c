//! The queue of events of src/os/os.h by kqueue, a part of the file of each kernel that has it.

#include "os.h"
#include <errno.h>
#include <sys/event.h>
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
