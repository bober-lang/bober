// A Bober array holds the exponent, digit count, sign and base-10^19 words, least
// significant first. Both views borrow the array only until the native call returns.
#pragma once
#include "../../vendor/mpdecimal/mpdecimal.h"
#include <string.h>

enum { DEC_EXACT = -1 };
enum { DEC_ADD, DEC_SUB, DEC_MUL, DEC_DIV, DEC_ROUND };
enum { DEC_OK, DEC_ZERO_DIVISOR, DEC_INVALID, DEC_RANGE, DEC_INEXACT, DEC_OOM };

static inline mpd_t decimal_view(uint64_t *a) {
  mpd_ssize_t n = (a[1] + MPD_RDIGITS - 1) / MPD_RDIGITS;
  return (mpd_t){MPD_STATIC | MPD_CONST_DATA | a[2], (int64_t)a[0], a[1], n, n, a + 3};
}

static inline mpd_t decimal_output(uint64_t *out, int n) {
  return (mpd_t){MPD_STATIC | MPD_STATIC_DATA, 0, 0, 0, n, out + 3};
}

// libmpdec can replace even a sufficiently large buffer, e.g. for a wide
// product. Only the rounded coefficient has to fit. Release any temporary
// storage before returning to Bober, including on an arithmetic error.
static inline int decimal_finish(mpd_t *z, uint64_t *out, int n, uint32_t status, int exact) {
  int rc = DEC_OK;
  if (status & MPD_Malloc_error) rc = DEC_OOM;
  else if (status & MPD_Division_by_zero) rc = DEC_ZERO_DIVISOR;
  else if (status & MPD_Division_undefined) rc = DEC_INVALID;
  else if ((status & ~(MPD_Inexact | MPD_Rounded | MPD_Subnormal)) || !mpd_isfinite(z) || z->len > n)
    rc = DEC_RANGE;
  else if (exact && (status & MPD_Inexact)) rc = DEC_INEXACT;
  else {
    out[0] = z->exp;
    out[1] = z->digits;
    out[2] = z->flags & MPD_NEG;
    if (z->data != out + 3) memcpy(out + 3, z->data, z->len * sizeof(*out));
  }
  mpd_del(z);
  return rc;
}

static inline int decimal_parse(const char *s, uint64_t *out, int n) {
  mpd_t z = decimal_output(out, n);
  uint32_t status = 0;
  mpd_qset_string_exact(&z, s, &status);
  return decimal_finish(&z, out, n, status, 1);
}

static inline int decimal_int(uint64_t bits, int negative, uint64_t *out) {
  mpd_t z = decimal_output(out, 2);
  uint32_t status = 0;
  if (negative) mpd_qset_i64_exact(&z, (int64_t)bits, &status);
  else mpd_qset_u64_exact(&z, bits, &status);
  return decimal_finish(&z, out, 2, status, 1);
}

static inline int decimal_compute(int op, uint64_t *a, uint64_t *b, int prec, int mode, int places,
                                  uint64_t *out, int n) {
  mpd_context_t ctx;
  mpd_maxcontext(&ctx);
  ctx.prec = prec;
  ctx.round = mode == DEC_EXACT ? MPD_ROUND_HALF_EVEN : mode;
  ctx.traps = 0;
  uint32_t status = 0;
  mpd_t x = decimal_view(a), y = decimal_view(b), z = decimal_output(out, n);
  switch (op) {
    case DEC_ADD: mpd_qadd(&z, &x, &y, &ctx, &status); break;
    case DEC_SUB: mpd_qsub(&z, &x, &y, &ctx, &status); break;
    case DEC_MUL: mpd_qmul(&z, &x, &y, &ctx, &status); break;
    case DEC_DIV: mpd_qdiv(&z, &x, &y, &ctx, &status); break;
    case DEC_ROUND:
      y.exp = -(int64_t)places;
      mpd_qquantize(&z, &x, &y, &ctx, &status);
      break;
    default: return DEC_INVALID;
  }
  return decimal_finish(&z, out, n, status, mode == DEC_EXACT);
}

static inline int decimal_compare(uint64_t *a, uint64_t *b) {
  mpd_t x = decimal_view(a), y = decimal_view(b);
  uint32_t status = 0;
  return mpd_qcmp(&x, &y, &status);
}

static inline char *decimal_string(uint64_t *a) {
  mpd_t x = decimal_view(a);
  return mpd_to_sci(&x, 1);
}

static inline void decimal_free(char *s) { mpd_free(s); }
