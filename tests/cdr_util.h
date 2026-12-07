/* A little CDR for the service port tests: what the language side's
 * runtime (rustorb's Rustorb::Cdr / Rustorb.Cdr) does for real, enough
 * for RtmcTest.idl's types and their TypeCodes.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef RTMC_TESTS_CDR_UTIL_H
#define RTMC_TESTS_CDR_UTIL_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ---- writing ---- */

typedef struct cdr_out {
  uint8_t *b;
  size_t len, cap;
  int little;
} cdr_out;

static void co_init(cdr_out *o, int little) {
  o->b = NULL;
  o->len = o->cap = 0;
  o->little = little;
}

static void co_free(cdr_out *o) {
  free(o->b);
  o->b = NULL;
  o->len = o->cap = 0;
}

static void co_raw(cdr_out *o, const void *p, size_t n) {
  if (o->len + n > o->cap) {
    size_t cap = o->cap ? o->cap * 2 : 64;
    while (cap < o->len + n) { cap *= 2; }
    o->b = realloc(o->b, cap);
    o->cap = cap;
  }
  memcpy(o->b + o->len, p, n);
  o->len += n;
}

static void co_uint(cdr_out *o, uint64_t v, size_t n) {
  static const uint8_t zero[8] = {0};
  if (o->len % n != 0) { co_raw(o, zero, n - o->len % n); }
  uint8_t b[8];
  for (size_t i = 0; i < n; ++i) {
    b[o->little ? i : n - 1 - i] = (uint8_t)(v >> (8 * i));
  }
  co_raw(o, b, n);
}

static void co_u8(cdr_out *o, uint8_t v) { co_uint(o, v, 1); }
static void co_u32(cdr_out *o, uint32_t v) { co_uint(o, v, 4); }
static void co_f64(cdr_out *o, double d) {
  uint64_t v;
  memcpy(&v, &d, 8);
  co_uint(o, v, 8);
}
static void co_str(cdr_out *o, const char *s) {
  size_t n = strlen(s) + 1;
  co_u32(o, (uint32_t)n);
  co_raw(o, s, n);
}

/* An encapsulation (TypeCode parameters): starts with its byte order. */
static void co_encap_begin(cdr_out *e, int little) {
  co_init(e, little);
  co_u8(e, (uint8_t)(little ? 1 : 0));
}
static void co_encap_end(cdr_out *o, cdr_out *e) {
  co_u32(o, (uint32_t)e->len);
  co_raw(o, e->b, e->len);
  co_free(e);
}

/* ---- TypeCodes ---- */

enum {
  TK_VOID = 1, TK_LONG = 3, TK_DOUBLE = 7, TK_STRUCT = 15, TK_STRING = 18,
  TK_SEQUENCE = 19, TK_ALIAS = 21, TK_EXCEPT = 22
};

static void tc_simple(cdr_out *o, uint32_t kind) { co_u32(o, kind); }
static void tc_long(cdr_out *o) { tc_simple(o, TK_LONG); }
static void tc_double(cdr_out *o) { tc_simple(o, TK_DOUBLE); }
static void tc_string(cdr_out *o) {
  co_u32(o, TK_STRING);
  co_u32(o, 0);
}

/* The encapsulations here use the other byte order than the outer
 * stream, as an ORB may: librtmc must follow each one's own. */
static void tc_point(cdr_out *o) {
  cdr_out e;
  co_u32(o, TK_STRUCT);
  co_encap_begin(&e, !o->little);
  co_str(&e, "IDL:RtmcTest/Point:1.0");
  co_str(&e, "Point");
  co_u32(&e, 2);
  co_str(&e, "x");
  tc_double(&e);
  co_str(&e, "y");
  tc_double(&e);
  co_encap_end(o, &e);
}

static void tc_longseq(cdr_out *o) {
  cdr_out e, s;
  co_u32(o, TK_ALIAS);
  co_encap_begin(&e, o->little);
  co_str(&e, "IDL:RtmcTest/LongSeq:1.0");
  co_str(&e, "LongSeq");
  co_u32(&e, TK_SEQUENCE);
  co_encap_begin(&s, !o->little);
  tc_long(&s);
  co_u32(&s, 0);
  co_encap_end(&e, &s);
  co_encap_end(o, &e);
}

static void tc_failure(cdr_out *o) {
  cdr_out e;
  co_u32(o, TK_EXCEPT);
  co_encap_begin(&e, o->little);
  co_str(&e, "IDL:RtmcTest/Failure:1.0");
  co_str(&e, "Failure");
  co_u32(&e, 2);
  co_str(&e, "reason");
  tc_string(&e);
  co_str(&e, "code");
  tc_long(&e);
  co_encap_end(o, &e);
}

/* ---- anys (TypeCode, then value) ---- */

static void any_long(cdr_out *o, int32_t v) {
  tc_long(o);
  co_u32(o, (uint32_t)v);
}
static void any_double(cdr_out *o, double v) {
  tc_double(o);
  co_f64(o, v);
}
static void any_string(cdr_out *o, const char *s) {
  tc_string(o);
  co_str(o, s);
}
static void any_point(cdr_out *o, double x, double y) {
  tc_point(o);
  co_f64(o, x);
  co_f64(o, y);
}
static void any_longseq(cdr_out *o, const int32_t *v, uint32_t n) {
  tc_longseq(o);
  co_u32(o, n);
  for (uint32_t i = 0; i < n; ++i) { co_u32(o, (uint32_t)v[i]); }
}
static void any_failure(cdr_out *o, const char *reason, int32_t code) {
  tc_failure(o);
  co_str(o, "IDL:RtmcTest/Failure:1.0"); /* an exception starts with its id */
  co_str(o, reason);
  co_u32(o, (uint32_t)code);
}

/* ---- reading ---- */

typedef struct cdr_in {
  const uint8_t *b;
  size_t len, pos;
  int little;
  int err;
} cdr_in;

static void ci_init(cdr_in *i, const uint8_t *b, size_t len, int little) {
  i->b = b;
  i->len = len;
  i->pos = 0;
  i->little = little;
  i->err = 0;
}

static uint64_t ci_uint(cdr_in *i, size_t n) {
  if (i->pos % n != 0) { i->pos += n - i->pos % n; }
  if (i->err || i->pos + n > i->len) {
    i->err = 1;
    return 0;
  }
  uint64_t v = 0;
  for (size_t k = 0; k < n; ++k) {
    v |= (uint64_t)i->b[i->pos + k] << (8 * (i->little ? k : n - 1 - k));
  }
  i->pos += n;
  return v;
}

static uint32_t ci_u32(cdr_in *i) { return (uint32_t)ci_uint(i, 4); }
static int32_t ci_i32(cdr_in *i) { return (int32_t)ci_uint(i, 4); }
static double ci_f64(cdr_in *i) {
  uint64_t v = ci_uint(i, 8);
  double d;
  memcpy(&d, &v, 8);
  return d;
}
/* Points into the buffer (CDR strings end with NUL). */
static const char *ci_str(cdr_in *i) {
  uint32_t n = ci_u32(i);
  if (i->err || n == 0 || i->pos + n > i->len || i->b[i->pos + n - 1] != 0) {
    i->err = 1;
    return "";
  }
  const char *s = (const char *)i->b + i->pos;
  i->pos += n;
  return s;
}

/* Reads an any's TypeCode and returns its kind. */
static uint32_t ci_typecode(cdr_in *i) {
  uint32_t kind = ci_u32(i);
  switch (kind) {
    case TK_STRING: case 27: /* wstring */
      ci_u32(i);
      break;
    case 0xffffffffu:
      ci_u32(i);
      break;
    case 14: case 15: case 16: case 17: case 19: case 20: case 21: case 22:
    case 29: case 30: case 31: case 32: case 33: {
      uint32_t n = ci_u32(i);
      if (i->pos + n > i->len) {
        i->err = 1;
      } else {
        i->pos += n;
      }
      break;
    }
    default:
      break;
  }
  return kind;
}

#endif
