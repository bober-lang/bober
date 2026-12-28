//! Mbed TLS on a socket of std/net's, for std/tls: a context of its config, session and certificates, whose BIO
//! callbacks wait through the run time's I/O (src/rt.h), parking the fiber inside C. A function that fails returns
//! Mbed TLS's code; a BIO that fails makes it MBEDTLS_ERR_NET_RECV_FAILED or MBEDTLS_ERR_NET_SEND_FAILED, the errno
//! kept for bober_tls_errno.

#include "../../src/rt.h"
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>
#ifdef __APPLE__
#include <dlfcn.h>
#endif
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  mbedtls_ssl_config conf;
  mbedtls_ssl_context ssl;
  // sending while a send is parked in the BIO; broken, the errno of a send that failed, as Mbed TLS would resend the
  // record it left before anything else, so every send after fails the same, as Go's; notified once close_notify is
  // sent, ended once the peer's is read or bober_tls_close has cut the reads, eof once the socket has ended, as
  // mbedtls_ssl_read's 0 is that or empty records (RFC 8446 §5.1)
  int fd, err, nalpn, sending, broken, notified, ended, eof;
  // when the read in flight, the record of the write in flight, which may be at once, or the handshake must be done
  // by, so that a byte at a time does not hold one past its timeout; 0 for never. What a read sends, as the alert
  // refusing a renegotiation, has the read's deadline
  long until[2];
  size_t nip, nearly;
  unsigned char ip[16];  // a client's host if an IP, its nip bytes, checked by bober_tls_verify
  int system;              // whether the system decides whom to trust, not a chain
  char *host;              // a client's, for that
  const unsigned char *early;  // what was read of the socket before, its nearly bytes left, which the BIO gives first
  const char *alpn[9];  // null-ended
} bober_tls;

/// A read into, or if write a write of, the n bytes of buf on t's socket, parking until it is ready if it would block.
static long bober_tls_io(bober_tls *t, int write, void *buf, size_t n) {
  for (long r;;) {
    if ((r = write ? bober_io_write(t->fd, buf, n) : bober_io_read(t->fd, buf, n)) != BOBER_IO_AGAIN) return r;
    long wait = t->until[write] - bober_mono();
    if ((r = bober_io_ready(t->fd, write, !t->until[write] ? 0 : wait < 1 ? 1 : wait))) return r;
  }
}

/// When a call of timeout ns must be done by, and by by, a bober_mono time; either is none if 0.
static long bober_tls_until(long timeout, long by) {
  long now = bober_mono(), end = !timeout ? 0 : timeout > LONG_MAX - now ? LONG_MAX : now + timeout;
  return by && (!end || by < end) ? by : end;
}

static int bober_tls_send(void *ctx, const unsigned char *buf, size_t n) {
  bober_tls *t = ctx;
  // A second send while one is parked, as a read's alert during a write, would flush the parked record's bytes again.
  if (t->sending) return t->err = EPROTO, MBEDTLS_ERR_NET_SEND_FAILED;
  if (t->broken) return t->err = t->broken, MBEDTLS_ERR_NET_SEND_FAILED;
  t->sending = 1;
  long r = bober_tls_io(t, 1, (void *)buf, n);
  t->sending = 0;
  return r < 0 ? (t->err = t->broken = -r, MBEDTLS_ERR_NET_SEND_FAILED) : r;
}

static int bober_tls_recv(void *ctx, unsigned char *buf, size_t n) {
  bober_tls *t = ctx;
  if (t->nearly) {
    if (n > t->nearly) n = t->nearly;
    memcpy(buf, t->early, n), t->early += n, t->nearly -= n;
    return n;
  }
  long r = bober_tls_io(t, 0, buf, n);
  if (!r) t->eof = 1;
  if (!t->sending) t->until[1] = t->until[0];
  return r < 0 ? (t->err = -r, MBEDTLS_ERR_NET_RECV_FAILED) : r;
}

/// A context on the socket fd, a server's if server, that reads the n bytes at early first, or null if out of memory.
static void *bober_tls_new(int fd, int server, const void *early, size_t n) {
  bober_tls *t = calloc(1, sizeof *t + n);
  if (!t) return 0;
  psa_crypto_init();
  mbedtls_ssl_config_init(&t->conf), mbedtls_ssl_init(&t->ssl);
  t->fd = fd, t->early = memcpy(t + 1, early, n), t->nearly = n;
  if (mbedtls_ssl_config_defaults(&t->conf, server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                  MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) return free(t), (void *)0;
  mbedtls_ssl_set_bio(&t->ssl, t, bober_tls_send, bober_tls_recv, 0);
  return t;
}

/// A chain parsed from the n bytes of PEM at pem, its NUL included, into *out; never freed.
static int bober_tls_chain(const unsigned char *pem, size_t n, void **out) {
  mbedtls_x509_crt *c = calloc(1, sizeof *c);
  if (!c) return MBEDTLS_ERR_SSL_ALLOC_FAILED;
  mbedtls_x509_crt_init(c);
  int r = mbedtls_x509_crt_parse(c, pem, n);
  if (r < 0) return mbedtls_x509_crt_free(c), free(c), r;
  return *out = c, 0;
}

/// Checks the peer's certificate against chain, or not at all if chain is null.
static void bober_tls_trust(void *ctx, void *chain) {
  bober_tls *t = ctx;
  mbedtls_ssl_conf_authmode(&t->conf, chain ? MBEDTLS_SSL_VERIFY_REQUIRED : MBEDTLS_SSL_VERIFY_NONE);
  if (chain) mbedtls_ssl_conf_ca_chain(&t->conf, chain, 0);
}

/// Checks the peer's certificate as the system's own programs do, with the roots its user has added or distrusted: 0 where
/// a system has no such check but files of roots.
static int bober_tls_system(void *ctx) {
#ifdef __APPLE__
  static mbedtls_x509_crt none;  // as Mbed TLS insists on a chain; all zeros is an empty one
  bober_tls_trust(ctx, &none);
  return ((bober_tls *)ctx)->system = 1;
#else
  return 0;
#endif
}

#ifdef __APPLE__
/// Whether Security trusts chain, of a server named host. It is loaded here, not linked, so that only programs that need it
/// load it, and none needs Apple's SDK to be linked. The
/// thread waits for its answer, which a process on this machine gives; what the chain lacks it may not fetch, as that takes
/// longer.
static int bober_tls_trusted(const mbedtls_x509_crt *chain, const char *host) {
  void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
  void *sec = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_LAZY);
  if (!cf || !sec) return 0;
  void (*release)(const void *) = dlsym(cf, "CFRelease");
  void *(*data)(void *, const unsigned char *, long) = dlsym(cf, "CFDataCreate");
  void *(*string)(void *, const char *, unsigned) = dlsym(cf, "CFStringCreateWithCString");
  void *(*array)(void *, long, const void *) = dlsym(cf, "CFArrayCreateMutable");
  void (*append)(void *, const void *) = dlsym(cf, "CFArrayAppendValue");
  void *callbacks = dlsym(cf, "kCFTypeArrayCallBacks");
  void *(*certificate)(void *, const void *) = dlsym(sec, "SecCertificateCreateWithData");
  void *(*policy)(unsigned char, const void *) = dlsym(sec, "SecPolicyCreateSSL");
  int (*create)(const void *, const void *, void **) = dlsym(sec, "SecTrustCreateWithCertificates");
  int (*fetch)(void *, unsigned char) = dlsym(sec, "SecTrustSetNetworkFetchAllowed");
  bool (*evaluate)(void *, void **) = dlsym(sec, "SecTrustEvaluateWithError");
  if (!release || !data || !string || !array || !append || !callbacks || !certificate || !policy || !create || !fetch ||
      !evaluate) return 0;
  void *certs = array(0, 0, callbacks), *trust = 0;
  int ok = certs != 0;
  for (; ok && chain; chain = chain->next) {
    void *der = data(0, chain->raw.p, chain->raw.len), *cert = der ? certificate(0, der) : 0;
    if ((ok = cert != 0)) append(certs, cert), release(cert);
    if (der) release(der);
  }
  void *name = string(0, host, 0x08000100), *ssl = name ? policy(1, name) : 0;  // kCFStringEncodingUTF8
  ok = ok && ssl && !create(certs, ssl, &trust) && !fetch(trust, 0) && evaluate(trust, 0);
  if (trust) release(trust);
  if (ssl) release(ssl);
  if (name) release(name);
  if (certs) release(certs);
  return ok;
}
#endif

typedef struct {
  mbedtls_x509_crt chain;
  mbedtls_pk_context key;
} bober_tls_cert;

/// A certificate chain and its key, each as PEM with its NUL, parsed into *out if the key is the first certificate's;
/// never freed.
static int bober_tls_cert_parse(const unsigned char *cert, size_t n, const unsigned char *key, size_t m, void **out) {
  bober_tls_cert *c = calloc(1, sizeof *c);
  if (!c) return MBEDTLS_ERR_SSL_ALLOC_FAILED;
  psa_crypto_init();  // which parsing a key needs, as load parses before any context exists
  mbedtls_x509_crt_init(&c->chain), mbedtls_pk_init(&c->key);
  int r = mbedtls_x509_crt_parse(&c->chain, cert, n);
  if (r > 0) r = MBEDTLS_ERR_X509_INVALID_FORMAT;  // the count of those that did not parse
  if (!r) r = mbedtls_pk_parse_key(&c->key, key, m, 0, 0);
  if (!r) r = mbedtls_pk_check_pair(&c->chain.pk, &c->key);
  if (r) return mbedtls_x509_crt_free(&c->chain), mbedtls_pk_free(&c->key), free(c), r;
  return *out = c, 0;
}

/// Serves cert, of bober_tls_cert_parse.
static int bober_tls_own(void *ctx, void *cert) {
  bober_tls *t = ctx;
  bober_tls_cert *c = cert;
  return mbedtls_ssl_conf_own_cert(&t->conf, &c->chain, &c->key);
}

/// Adds proto to the protocols offered, or accepted, in order; at most 8.
static int bober_tls_alpn(void *ctx, const char *proto) {
  bober_tls *t = ctx;
  if (t->nalpn == 8) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
  t->alpn[t->nalpn++] = strdup(proto);
  return mbedtls_ssl_conf_alpn_protocols(&t->conf, t->alpn);
}

/// Flags the peer's own certificate if no IP address of its names is t's, and if the system decides and does not trust it,
/// whatever Mbed TLS said of the chain, which it calls this for from the root down.
static int bober_tls_verify(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags) {
  bober_tls *t = ctx;
#ifdef __APPLE__
  if (t->system) {
    *flags &= depth ? 0 : MBEDTLS_X509_BADCERT_CN_MISMATCH;
    if (!depth && !bober_tls_trusted(crt, t->host)) *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
  }
#endif
  if (depth || !t->nip) return 0;
  for (const mbedtls_x509_sequence *s = &crt->subject_alt_names; s; s = s->next)
    if ((s->buf.tag & MBEDTLS_ASN1_TAG_VALUE_MASK) == MBEDTLS_X509_SAN_IP_ADDRESS && s->buf.len == t->nip &&
        !memcmp(s->buf.p, t->ip, t->nip)) return 0;
  return *flags |= MBEDTLS_X509_BADCERT_CN_MISMATCH, 0;
}

/// Shakes hands within timeout and by by, a client's with host, checked against the chain and sent as SNI unless an IP; a
/// server's with null.
static int bober_tls_handshake(void *ctx, const char *host, long timeout, long by) {
  bober_tls *t = ctx;
  t->until[0] = t->until[1] = bober_tls_until(timeout, by);
  int r = mbedtls_ssl_setup(&t->ssl, &t->conf);
  if (!r && host) {
    // SNI must not carry an IP, so bober_tls_verify checks one, and the null hostname skips Mbed TLS's check of names.
    t->nip = mbedtls_x509_crt_parse_cn_inet_pton(host, t->ip);
    if (!(t->host = strdup(host))) return MBEDTLS_ERR_SSL_ALLOC_FAILED;
    if (t->nip || t->system) mbedtls_ssl_set_verify(&t->ssl, bober_tls_verify, t);
    r = mbedtls_ssl_set_hostname(&t->ssl, t->nip ? 0 : host);
  }
  while (!r && (r = mbedtls_ssl_handshake(&t->ssl)) == MBEDTLS_ERR_SSL_WANT_READ) {}
  return r;
}

/// Up to n bytes of what the peer sent into buf, which is outside the collector's heap; 0 once the peer has closed or
/// bober_tls_close has cut the reads, and from then on. A socket ended without close_notify is ECONNRESET: the peer may
/// have been cut off. Once by has come it is ETIMEDOUT, though bytes may wait.
static int bober_tls_read(void *ctx, void *buf, size_t n, long timeout, long by) {
  bober_tls *t = ctx;
  t->until[0] = bober_tls_until(timeout, by);
  while (!t->ended) {
    if (by && bober_mono() >= by) return t->err = ETIMEDOUT, MBEDTLS_ERR_NET_RECV_FAILED;
    int r = mbedtls_ssl_read(&t->ssl, buf, n);
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE || (!r && !t->eof)) continue;
    if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) t->ended = 1;
    else if (r || t->ended) return r;
    else return t->err = ECONNRESET, MBEDTLS_ERR_NET_RECV_FAILED;
  }
  return 0;
}

/// Lowers the read in flight's deadline to by, a bober_mono time, from its next wait; nothing for 0.
static void bober_tls_hasten(void *ctx, long by) {
  bober_tls *t = ctx;
  if (by && (!t->until[0] || by < t->until[0])) t->until[0] = by;
}

/// Sends all n bytes at buf: n, or a code; ETIMEDOUT once by has come, though it may not wait.
static int bober_tls_write(void *ctx, const void *buf, size_t n, long timeout, long by) {
  bober_tls *t = ctx;
  // buf may be in the collector's heap, which moves while the BIO parks, so a copy, as src/io.c makes for a write.
  unsigned char *copy = malloc(n + 1);
  if (!copy) return MBEDTLS_ERR_SSL_ALLOC_FAILED;
  memcpy(copy, buf, n);
  int r = 0;
  for (size_t at = 0; at < n;) {
    if (by && bober_mono() >= by) {
      t->err = t->broken = ETIMEDOUT, r = MBEDTLS_ERR_NET_SEND_FAILED;
      break;
    }
    t->until[1] = bober_tls_until(timeout, by);  // a record's, so a long write goes on while it moves, as net's
    r = mbedtls_ssl_write(&t->ssl, copy + at, n - at);
    if (r >= 0) at += r;
    else if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) break;
  }
  free(copy);
  return r < 0 ? r : (int)n;
}

/// Tells the peer the connection is closing, once.
static int bober_tls_shutdown(void *ctx, long timeout, long by) {
  bober_tls *t = ctx;
  if (t->notified) return 0;
  t->notified = 1, t->until[1] = bober_tls_until(timeout, by);
  int r;
  while ((r = mbedtls_ssl_close_notify(&t->ssl)) == MBEDTLS_ERR_SSL_WANT_WRITE) {}
  return r;
}

/// Tells the peer if it can, within a second at most, as a peer that reads nothing could hold it, so that it reads an
/// end rather than a cut; then ends the reads and writes in flight.
static void bober_tls_close(void *ctx, long timeout, long by) {
  bober_tls *t = ctx;
  t->ended = 1;
  bober_tls_shutdown(t, !timeout || timeout > 1000000000 ? 1000000000 : timeout, by);
  bober_io_shutdown(t->fd, 1);
}

/// The protocol agreed on, or null.
static const char *bober_tls_alpn_of(void *ctx) { return mbedtls_ssl_get_alpn_protocol(&((bober_tls *)ctx)->ssl); }

/// The errno of the last BIO failure.
static int bober_tls_errno(void *ctx) { return ((bober_tls *)ctx)->err; }

static void bober_tls_free(void *ctx) {
  bober_tls *t = ctx;
  mbedtls_ssl_free(&t->ssl), mbedtls_ssl_config_free(&t->conf);
  for (int i = 0; i < t->nalpn; i++) free((char *)t->alpn[i]);
  free(t->host), free(t);
}

/// What Mbed TLS's code means, until the next call.
static const char *bober_tls_error(int code) {
  static char buf[128];
  // Mbed TLS 4 names none of PK's codes, -0x3F00 to -0x3980, which bober_tls_cert_parse fails with for a key.
  if (code == MBEDTLS_ERR_PK_TYPE_MISMATCH) return "PK - The key is not the certificate's";
  if (code <= MBEDTLS_ERR_PK_FEATURE_UNAVAILABLE && code > MBEDTLS_ERR_PK_TYPE_MISMATCH) return "PK - The key does not parse";
  mbedtls_strerror(code, buf, sizeof buf);
  return buf;
}
