//! The system's own resolver, for std/net/dns: Android's and Apple's, as an app there reads no nameservers from a file, and
//! theirs knows those of each network, as a VPN's, and what the user set, as DNS over TLS. It is asked by a query and answers
//! by a message, both as on the wire, while the calling fiber alone waits.

#include "../../src/rt.h"
#ifdef __APPLE__
#include <dns_sd.h>
#include <arpa/inet.h>
#elif defined(__ANDROID__)
#include <android/multinetwork.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

/// What bober_dns_ask gives where the system has no resolver to ask, and in tests, whose network is simulated.
#define BOBER_DNS_NONE (-0x20000)

/// Parks until fd, a descriptor of the system's, can be read: 0, or a failure once by, a bober_mono time, 0 for never,
/// passes. What is waited on is a duplicate, dup, as the system closes its own and bober_io_close must know of it.
static long bober_dns_wait(int fd, int dup, long by) {
  for (long r;;) {
    struct pollfd p = {fd, POLLIN, 0};
    long left = by - bober_mono();
    if (by && left <= 0) return -ETIMEDOUT;
    if (poll(&p, 1, 0) > 0) return 0;
    if ((r = bober_io_ready(dup, 0, by ? left : 0))) return r;
  }
}

#ifdef __APPLE__
/// The answer being made: the query with the records of its type after it, each owned by the name asked for, as the
/// system has followed the names in between.
typedef struct {
  unsigned char *to;
  unsigned long n, size;
  int type, count, done;
  long err;
} bober_dns;

static long bober_dns_error(DNSServiceErrorType e) {
  switch (e) {
  case kDNSServiceErr_NoError: return 0;
  case kDNSServiceErr_Timeout: return -ETIMEDOUT;
  case kDNSServiceErr_NoMemory: return -ENOMEM;
  case kDNSServiceErr_BadParam: return -EINVAL;
  case kDNSServiceErr_NoRouter: return -ENETUNREACH;
  case kDNSServiceErr_ServiceNotRunning:
  case kDNSServiceErr_DefunctConnection: return -ECONNREFUSED;
  case kDNSServiceErr_PolicyDenied:
  case kDNSServiceErr_NotPermitted:
  case kDNSServiceErr_NoAuth: return -EACCES;
  default: return -EPROTO;
  }
}

static void DNSSD_API bober_dns_reply(DNSServiceRef ref, DNSServiceFlags flags, uint32_t interface, DNSServiceErrorType e,
                                      const char *name, uint16_t type, uint16_t class, uint16_t n, const void *data,
                                      uint32_t ttl, void *to) {
  bober_dns *d = to;
  if (d->done) return;
  if (e) {
    d->done = 1, d->err = e == kDNSServiceErr_NoSuchRecord || e == kDNSServiceErr_NoSuchName ? 0 : bober_dns_error(e);
    return;
  }
  if (flags & kDNSServiceFlagsAdd && type == d->type && d->size - d->n >= 12ul + n) {
    uint16_t head[6] = {htons(0xc00c), htons(type), htons(class), htons(ttl >> 16), htons(ttl), htons(n)};
    memcpy(d->to + d->n, head, 12), memcpy(d->to + d->n + 12, data, n);
    d->n += 12ul + n, d->count++;
  }
  d->done = d->count && !(flags & kDNSServiceFlagsMoreComing);
}
#endif

/// Has the system's resolver answer the n bytes of query, of one question, by by, a bober_mono time, 0 for never: the bytes
/// of its answer in to, of size bytes, which must not move; BOBER_DNS_NONE; or a failure.
static long bober_dns_ask(const unsigned char *query, unsigned long n, unsigned char *to, unsigned long size, long by) {
#if defined(__APPLE__) || defined(__ANDROID__)
  if (bober_logical >= 0) return BOBER_DNS_NONE;
#ifdef __APPLE__
  if (n < 17 || size < n) return -EINVAL;
  // The name as text, absolute, each byte that text has for more than itself as \DDD.
  char name[4 * 256 + 1], *s = name;
  const unsigned char *q = query + 12;
  for (; *q && q + *q < query + n; q += 1 + *q) {
    for (int i = 1; i <= *q; i++) {
      unsigned char c = q[i];
      if (s - name > 4 * 255 - 5) return -EINVAL;
      if (c > 32 && c < 127 && c != '.' && c != '\\') *s++ = c;
      else *s++ = '\\', *s++ = '0' + c / 100, *s++ = '0' + c / 10 % 10, *s++ = '0' + c % 10;
    }
    *s++ = '.';
  }
  *s = 0;
  bober_dns d = {.to = to, .n = n, .size = size, .type = query[n - 4] << 8 | query[n - 3]};
  memcpy(to, query, n);
  DNSServiceRef ref;
  long r = bober_dns_error(DNSServiceQueryRecord(&ref, kDNSServiceFlagsReturnIntermediates, 0, name, d.type,
                                                 kDNSServiceClass_IN, bober_dns_reply, &d));
  if (r) return BOBER_DNS_NONE;  // out of reach, as in a sandbox, where a nameserver may be in it
  int fd = DNSServiceRefSockFD(ref), own = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  if (own < 0) r = -errno;
  while (!r && !d.done)
    if (!(r = bober_dns_wait(fd, own, by))) r = bober_dns_error(DNSServiceProcessResult(ref));
  if (own >= 0) bober_io_close(own);
  DNSServiceRefDeallocate(ref);
  to[2] = 0x81, to[3] = 0x80, to[6] = d.count >> 8, to[7] = d.count;  // a response, of so many answers
  return d.count ? (long)d.n : r ? r : d.err ? d.err : (long)d.n;
#else
  int fd = android_res_nsend(NETWORK_UNSPECIFIED, query, n, 0), rcode;
  if (fd < 0) return fd;
  int own = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  long r = own < 0 ? -errno : bober_dns_wait(fd, own, by);
  if (own >= 0) bober_io_close(own);
  if (r) return android_res_cancel(fd), r;
  return android_res_nresult(fd, &rcode, to, size);
#endif
#else
  return BOBER_DNS_NONE;
#endif
}
