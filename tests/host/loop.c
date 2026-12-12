// A loop of C's hosting the fibers of bober's main thread (src/fiber.c), which tests/host/main.bob runs: it waits on
// their kernel queue alone, for the timeout they give, and steps them one at a time, telling main.bob what it saw. A
// wait a signal interrupts ends as any other, with a step.
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

int bober_host_open(void);
long bober_host_timeout(void);
int bober_host_step(void);
void bober_host_close(void);

void cb_start(void);
void cb_ingress(long timeout);
void cb_saw(int kind, long asked);

enum { READY, EXPIRED, INTERRUPTED, STEPPED, IDLED };

static pthread_t owner;
static int finished, ingress, held;
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;

void host_hold(void) {
  pthread_mutex_lock(&gate);
  held = 1;
}

void wait_for_host(void) {
  pthread_mutex_lock(&gate);
  pthread_mutex_unlock(&gate);
}

/// Whether bober calls it on the thread of the loop.
int host_thread(void) { return pthread_equal(owner, pthread_self()); }

/// Ends the loop once the step running ends.
void host_finish(void) { finished = 1; }

/// Has the loop start work by cb_ingress after the step running.
void host_ingress(void) { ingress = 1; }

/// Runs until host_finish: how many steps ran no fiber though the fibers asked for no wait.
int host_loop(void) {
  owner = pthread_self();
  int queue = bober_host_open(), wasted = 0;
  cb_start();
  while (!finished) {
    long timeout = bober_host_timeout();
    if (timeout) {
      struct pollfd watched = {queue, POLLIN, 0};
      long millis = timeout < 0 ? -1 : (timeout - 1) / 1000000 + 1;
      if (held && timeout < 0) held = 0, pthread_mutex_unlock(&gate);
      int got = poll(&watched, 1, millis > INT_MAX ? INT_MAX : (int)millis);
      if (got < 0 && errno != EINTR) perror("host: poll"), exit(1);
      if (got > 0 && !(watched.revents & POLLIN)) fputs("host: invalid queue\n", stderr), exit(1);
      cb_saw(got > 0 ? READY : got == 0 ? EXPIRED : INTERRUPTED, timeout);
    }
    int ran = bober_host_step();
    if (!host_thread()) fputs("host: stepped off its thread\n", stderr), exit(1);
    cb_saw(ran ? STEPPED : IDLED, timeout);
    wasted += !ran && !timeout;
    if (ingress) ingress = 0, cb_ingress(bober_host_timeout());
  }
  bober_host_close();
  return wasted;
}
