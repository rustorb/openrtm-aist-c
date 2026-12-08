/* C unit tests of librtmc's service ports: components written in C provide
 * and require RtmcTest::Calc (tests/idl/RtmcTest.idl) through
 * rtmc_corbaport_*, and talk to a C++ component with a typed provider and
 * CorbaConsumer<RtmcTest::Calc> in the same process, and to each other.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "rtmc/rtmc.h"
#include "cdr_util.h"
#include "cxx_peer.h"
#include "service_peer.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failures = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      fprintf(stderr, "%s:%d: CHECK failed: %s (last error: %s)\n",     \
              __FILE__, __LINE__, #cond, rtmc_last_error());            \
      ++g_failures;                                                     \
    }                                                                   \
  } while (0)

#define CHECK_OK(expr) CHECK((expr) == RTMC_OK)

static void sleep_ms(long ms) {
  struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

/* ---- the interface description ------------------------------------- */

enum {
  OP_NAME, OP_ADD, OP_ECHO, OP_SWAP, OP_MIRROR, OP_REVERSE, OP_DIVIDE,
  OP_NOTIFY, OP_NOTIFIED, OP_FAIL_SYSTEM, OP_COUNT
};

#define CALC_ID "IDL:RtmcTest/Calc:1.0"
#define BASE_ID "IDL:RtmcTest/Base:1.0"

/* The TypeCodes of the description, kept until rtmc_interface_create. */
typedef struct tcs {
  cdr_out lng, str, dbl, point, seq, failure;
} tcs;

static rtmc_bytes bytes_of(const cdr_out *o) {
  rtmc_bytes b = {o->b, o->len};
  return b;
}

static rtmc_interface *make_calc(int little) {
  tcs t;
  co_init(&t.lng, little);
  tc_long(&t.lng);
  co_init(&t.str, little);
  tc_string(&t.str);
  co_init(&t.dbl, little);
  tc_double(&t.dbl);
  co_init(&t.point, little);
  tc_point(&t.point);
  co_init(&t.seq, little);
  tc_longseq(&t.seq);
  co_init(&t.failure, little);
  tc_failure(&t.failure);

  rtmc_param_desc add_p[] = {{"a", RTMC_PARAM_IN, bytes_of(&t.lng)},
                             {"b", RTMC_PARAM_IN, bytes_of(&t.lng)}};
  rtmc_param_desc echo_p[] = {{"s", RTMC_PARAM_IN, bytes_of(&t.str)}};
  rtmc_param_desc swap_p[] = {{"s", RTMC_PARAM_INOUT, bytes_of(&t.str)},
                              {"len", RTMC_PARAM_OUT, bytes_of(&t.lng)}};
  rtmc_param_desc mirror_p[] = {{"p", RTMC_PARAM_IN, bytes_of(&t.point)},
                                {"q", RTMC_PARAM_OUT, bytes_of(&t.point)}};
  rtmc_param_desc reverse_p[] = {{"s", RTMC_PARAM_IN, bytes_of(&t.seq)}};
  rtmc_param_desc divide_p[] = {{"a", RTMC_PARAM_IN, bytes_of(&t.dbl)},
                                {"b", RTMC_PARAM_IN, bytes_of(&t.dbl)}};
  rtmc_param_desc notify_p[] = {{"msg", RTMC_PARAM_IN, bytes_of(&t.str)}};
  rtmc_bytes divide_e[] = {bytes_of(&t.failure)};
  rtmc_bytes none = {NULL, 0};

  rtmc_operation_desc ops[OP_COUNT] = {
      [OP_NAME] = {"name", 0, bytes_of(&t.str), NULL, 0, NULL, 0},
      [OP_ADD] = {"add", 0, bytes_of(&t.lng), add_p, 2, NULL, 0},
      [OP_ECHO] = {"echo", 0, bytes_of(&t.str), echo_p, 1, NULL, 0},
      [OP_SWAP] = {"swap", 0, none, swap_p, 2, NULL, 0},
      [OP_MIRROR] = {"mirror", 0, bytes_of(&t.point), mirror_p, 2, NULL, 0},
      [OP_REVERSE] = {"reverse", 0, bytes_of(&t.seq), reverse_p, 1, NULL, 0},
      [OP_DIVIDE] = {"divide", 0, bytes_of(&t.dbl), divide_p, 2, divide_e, 1},
      [OP_NOTIFY] = {"notify", 1, none, notify_p, 1, NULL, 0},
      [OP_NOTIFIED] = {"notified", 0, bytes_of(&t.lng), NULL, 0, NULL, 0},
      [OP_FAIL_SYSTEM] = {"fail_system", 0, none, NULL, 0, NULL, 0},
  };
  const char *bases[] = {BASE_ID, NULL};
  rtmc_interface *iface = NULL;
  CHECK_OK(rtmc_interface_create(CALC_ID, bases, ops, OP_COUNT, little,
                                 &iface));
  co_free(&t.lng);
  co_free(&t.str);
  co_free(&t.dbl);
  co_free(&t.point);
  co_free(&t.seq);
  co_free(&t.failure);
  return iface;
}

static void check_bad_descriptions(void) {
  cdr_out lng, str, bad;
  co_init(&lng, 1);
  tc_long(&lng);
  co_init(&str, 1);
  tc_string(&str);
  co_init(&bad, 1);
  tc_point(&bad);
  bad.len -= 5; /* truncated */
  rtmc_param_desc in_p[] = {{"a", RTMC_PARAM_IN, bytes_of(&lng)}};
  rtmc_param_desc out_p[] = {{"a", RTMC_PARAM_OUT, bytes_of(&lng)}};
  rtmc_param_desc bad_mode[] = {{"a", 7, bytes_of(&lng)}};
  rtmc_bytes none = {NULL, 0};
  rtmc_interface *iface = NULL;

  rtmc_operation_desc truncated = {"f", 0, bytes_of(&bad), NULL, 0, NULL, 0};
  CHECK(rtmc_interface_create(CALC_ID, NULL, &truncated, 1, 1, &iface) ==
        RTMC_BAD_PARAMETER);
  CHECK(iface == NULL);
  rtmc_operation_desc oneway_result = {"f", 1, bytes_of(&lng), NULL, 0, NULL, 0};
  CHECK(rtmc_interface_create(CALC_ID, NULL, &oneway_result, 1, 1, &iface) ==
        RTMC_BAD_PARAMETER);
  rtmc_operation_desc oneway_out = {"f", 1, none, out_p, 1, NULL, 0};
  CHECK(rtmc_interface_create(CALC_ID, NULL, &oneway_out, 1, 1, &iface) ==
        RTMC_BAD_PARAMETER);
  rtmc_operation_desc mode = {"f", 0, none, bad_mode, 1, NULL, 0};
  CHECK(rtmc_interface_create(CALC_ID, NULL, &mode, 1, 1, &iface) ==
        RTMC_BAD_PARAMETER);
  rtmc_bytes not_exc[] = {bytes_of(&str)};
  rtmc_operation_desc exc = {"f", 0, none, NULL, 0, not_exc, 1};
  CHECK(rtmc_interface_create(CALC_ID, NULL, &exc, 1, 1, &iface) ==
        RTMC_BAD_PARAMETER);
  rtmc_operation_desc twice[] = {{"f", 0, none, in_p, 1, NULL, 0},
                                 {"f", 0, none, NULL, 0, NULL, 0}};
  CHECK(rtmc_interface_create(CALC_ID, NULL, twice, 2, 1, &iface) ==
        RTMC_BAD_PARAMETER);
  CHECK(rtmc_interface_create(NULL, NULL, NULL, 0, 1, &iface) ==
        RTMC_BAD_PARAMETER);
  /* an interface without operations is fine */
  CHECK_OK(rtmc_interface_create(CALC_ID, NULL, NULL, 0, 1, &iface));
  uint32_t index = 0;
  CHECK(rtmc_interface_find_operation(iface, "f", &index) == RTMC_NOT_FOUND);
  rtmc_interface_release(iface);
  co_free(&lng);
  co_free(&str);
  co_free(&bad);
}

/* ---- the C provider -------------------------------------------------- */

typedef struct provider {
  atomic_int notified;
  atomic_int calls;
  atomic_int released;
  atomic_int misuse_refused; /* wrong replies that librtmc refused */
} provider;

static provider g_providers[2];

static int reply_any(rtmc_reply *reply, int index, cdr_out *o) {
  rtmc_status st =
      index < 0 ? rtmc_reply_set_result(reply, o->b, o->len, o->little)
                : rtmc_reply_set_out(reply, (uint32_t)index, o->b, o->len,
                                     o->little);
  co_free(o);
  return st == RTMC_OK ? 0 : 1;
}

static int32_t calc_dispatch(void *user, uint32_t op, const rtmc_bytes *args,
                             uint32_t n, int little, rtmc_reply *reply) {
  provider *p = user;
  atomic_fetch_add(&p->calls, 1);
  /* Reply in the other byte order: librtmc takes either. */
  cdr_out o;
  co_init(&o, !little);
  cdr_in a, b;
  switch (op) {
    case OP_NAME:
      if (n != 0) { return 1; }
      any_string(&o, "c");
      return reply_any(reply, -1, &o);
    case OP_ADD: {
      if (n != 2) { return 1; }
      ci_init(&a, args[0].data, args[0].len, little);
      ci_init(&b, args[1].data, args[1].len, little);
      if (ci_typecode(&a) != TK_LONG || ci_typecode(&b) != TK_LONG) { return 1; }
      int32_t x = ci_i32(&a), y = ci_i32(&b);
      /* wrong replies are refused */
      cdr_out wrong;
      co_init(&wrong, little);
      any_string(&wrong, "not a long");
      if (rtmc_reply_set_result(reply, wrong.b, wrong.len, little) ==
              RTMC_BAD_PARAMETER &&
          rtmc_reply_set_out(reply, 0, wrong.b, wrong.len, little) ==
              RTMC_BAD_PARAMETER &&
          rtmc_reply_set_result(reply, wrong.b, 3, little) ==
              RTMC_BAD_PARAMETER) {
        atomic_fetch_add(&p->misuse_refused, 1);
      }
      co_free(&wrong);
      any_long(&o, x + y);
      return reply_any(reply, -1, &o);
    }
    case OP_ECHO: {
      ci_init(&a, args[0].data, args[0].len, little);
      if (ci_typecode(&a) != TK_STRING) { return 1; }
      any_string(&o, ci_str(&a));
      return a.err ? 1 : reply_any(reply, -1, &o);
    }
    case OP_SWAP: {
      if (n != 2 || args[1].data != NULL) { return 1; }
      ci_init(&a, args[0].data, args[0].len, little);
      ci_typecode(&a);
      const char *s = ci_str(&a);
      size_t len = strlen(s);
      char *r = malloc(len + 1);
      for (size_t i = 0; i < len; ++i) { r[i] = s[len - 1 - i]; }
      r[len] = '\0';
      any_string(&o, r);
      free(r);
      int rc = reply_any(reply, 0, &o);
      co_init(&o, little);
      any_long(&o, (int32_t)len);
      return rc | reply_any(reply, 1, &o);
    }
    case OP_MIRROR: {
      ci_init(&a, args[0].data, args[0].len, little);
      if (ci_typecode(&a) != TK_STRUCT) { return 1; }
      double x = ci_f64(&a), y = ci_f64(&a);
      any_point(&o, y, x);
      int rc = reply_any(reply, -1, &o);
      co_init(&o, little);
      any_point(&o, -x, -y);
      return rc | reply_any(reply, 1, &o);
    }
    case OP_REVERSE: {
      ci_init(&a, args[0].data, args[0].len, little);
      uint32_t kind = ci_typecode(&a);
      if (kind != TK_ALIAS && kind != TK_SEQUENCE) { return 1; }
      uint32_t len = ci_u32(&a);
      if (a.err || len > 1000) { return 1; }
      int32_t *v = calloc(len + 1, sizeof *v);
      for (uint32_t i = 0; i < len; ++i) { v[len - 1 - i] = ci_i32(&a); }
      any_longseq(&o, v, len);
      free(v);
      return reply_any(reply, -1, &o);
    }
    case OP_DIVIDE: {
      ci_init(&a, args[0].data, args[0].len, little);
      ci_init(&b, args[1].data, args[1].len, little);
      ci_typecode(&a);
      ci_typecode(&b);
      double x = ci_f64(&a), y = ci_f64(&b);
      if (y == 0.0) {
        any_failure(&o, "divide by zero", 7);
        rtmc_status st = rtmc_reply_set_user_exception(reply, o.b, o.len, o.little);
        co_free(&o);
        return st == RTMC_OK ? 0 : 1;
      }
      any_double(&o, x / y);
      return reply_any(reply, -1, &o);
    }
    case OP_NOTIFY:
      atomic_fetch_add(&p->notified, 1);
      return 0;
    case OP_NOTIFIED:
      any_long(&o, atomic_load(&p->notified));
      return reply_any(reply, -1, &o);
    case OP_FAIL_SYSTEM:
      return rtmc_reply_set_system_exception(
                 reply, "IDL:omg.org/CORBA/BAD_PARAM:1.0", 42,
                 RTMC_COMPLETED_NO) == RTMC_OK
                 ? 0
                 : 1;
    default:
      return 1;
  }
}

static void calc_release(void *user) {
  provider *p = user;
  atomic_fetch_add(&p->released, 1);
}

/* ---- the C component ---------------------------------------------- */

typedef struct svc_comp {
  rtmc_component *handle;
  rtmc_consumer *consumer;
  int index;
  int dup_port_refused;
} svc_comp;

static rtmc_interface *g_calc_le, *g_calc_be;
static atomic_int g_created;

static void *sc_create(void *factory_user, rtmc_component *comp) {
  (void)factory_user;
  svc_comp *s = calloc(1, sizeof *s);
  s->handle = comp;
  s->index = atomic_fetch_add(&g_created, 1);
  return s;
}

static void sc_destroy(void *user) { free(user); }

static int32_t sc_on_initialize(void *user) {
  svc_comp *s = user;
  /* The second component describes Calc in big endian. */
  rtmc_interface *iface = s->index == 0 ? g_calc_le : g_calc_be;
  rtmc_corbaport *provide = NULL, *use = NULL;
  if (rtmc_component_add_corbaport(s->handle, "provide", &provide) != RTMC_OK ||
      rtmc_corbaport_register_provider(provide, "calc", "Calc", iface,
                                       calc_dispatch, calc_release,
                                       &g_providers[s->index]) != RTMC_OK ||
      rtmc_component_add_corbaport(s->handle, "use", &use) != RTMC_OK ||
      rtmc_corbaport_register_consumer(use, "calc", "Calc", iface,
                                       &s->consumer) != RTMC_OK) {
    fprintf(stderr, "on_initialize: %s\n", rtmc_last_error());
    return RTMC_RTC_ERROR_CODE;
  }
  rtmc_corbaport *dup = NULL;
  s->dup_port_refused =
      rtmc_component_add_corbaport(s->handle, "use", &dup) ==
          RTMC_BAD_PARAMETER &&
      dup == NULL;
  return RTMC_RTC_OK;
}

static const rtmc_component_vtable k_vtable = {
    .size = sizeof(rtmc_component_vtable),
    .create = sc_create,
    .destroy = sc_destroy,
    .on_initialize = sc_on_initialize,
};

static const char *const k_profile[] = {
    "implementation_id", "CService", "type_name", "CService",
    "max_instance", "2", "language", "C", NULL};

static void module_init(void *ctx, rtmc_manager *m) {
  (void)ctx;
  rtmc_manager_register_factory(m, k_profile, &k_vtable, NULL);
  svc_peer_register();
}

/* ---- the C consumer ------------------------------------------------- */

/* Calls op with args (cdr_out in `little`), freeing them. */
static rtmc_call *call(rtmc_consumer *c, uint32_t op, cdr_out *args,
                       uint32_t n, int little) {
  rtmc_bytes b[4] = {{NULL, 0}};
  for (uint32_t i = 0; i < n; ++i) { b[i] = bytes_of(&args[i]); }
  rtmc_call *r = NULL;
  rtmc_status st = rtmc_consumer_invoke(c, op, b, n, little, &r);
  for (uint32_t i = 0; i < n; ++i) { co_free(&args[i]); }
  CHECK(st == RTMC_OK && r != NULL);
  return r;
}

/* The result (index -1) or an out value of an OK call, to read. */
static int value_of(rtmc_call *r, int index, int little, cdr_in *in,
                    uint32_t *kind) {
  rtmc_bytes v = {NULL, 0};
  if (r == NULL || rtmc_call_outcome(r) != RTMC_CALL_OK) { return 0; }
  rtmc_status st = index < 0 ? rtmc_call_result(r, &v)
                             : rtmc_call_out(r, (uint32_t)index, &v);
  if (st != RTMC_OK || v.data == NULL) { return 0; }
  ci_init(in, v.data, v.len, little);
  *kind = ci_typecode(in);
  return 1;
}

static void check_consumer(rtmc_consumer *c, const char *name, int little,
                           int (*notified)(void)) {
  cdr_out a[2];
  cdr_in in;
  uint32_t kind = 0;
  rtmc_call *r;

  r = call(c, OP_NAME, NULL, 0, little);
  CHECK(value_of(r, -1, little, &in, &kind) && kind == TK_STRING &&
        strcmp(ci_str(&in), name) == 0 && !in.err);
  rtmc_call_free(r);

  co_init(&a[0], little);
  any_long(&a[0], 40);
  co_init(&a[1], little);
  any_long(&a[1], 2);
  r = call(c, OP_ADD, a, 2, little);
  CHECK(value_of(r, -1, little, &in, &kind) && kind == TK_LONG &&
        ci_i32(&in) == 42);
  rtmc_bytes none;
  CHECK(rtmc_call_out(r, 0, &none) == RTMC_NOT_FOUND); /* an in parameter */
  CHECK(rtmc_call_user_exception(r, &none) == RTMC_NOT_FOUND);
  CHECK(rtmc_call_system_exception(r, NULL, NULL, NULL) == RTMC_NOT_FOUND);
  rtmc_call_free(r);

  co_init(&a[0], little);
  any_string(&a[0], "hello, world");
  r = call(c, OP_ECHO, a, 1, little);
  CHECK(value_of(r, -1, little, &in, &kind) &&
        strcmp(ci_str(&in), "hello, world") == 0);
  rtmc_call_free(r);

  co_init(&a[0], little);
  any_string(&a[0], "abcde");
  r = call(c, OP_SWAP, a, 2, little); /* a[1] is an empty out entry */
  rtmc_bytes result = {NULL, 1};
  CHECK(r != NULL && rtmc_call_result(r, &result) == RTMC_OK &&
        result.len == 0); /* void */
  CHECK(value_of(r, 0, little, &in, &kind) && kind == TK_STRING &&
        strcmp(ci_str(&in), "edcba") == 0);
  CHECK(value_of(r, 1, little, &in, &kind) && kind == TK_LONG &&
        ci_i32(&in) == 5);
  rtmc_call_free(r);

  co_init(&a[0], little);
  any_point(&a[0], 1.5, -2.25);
  r = call(c, OP_MIRROR, a, 2, little);
  CHECK(value_of(r, -1, little, &in, &kind) && kind == TK_STRUCT &&
        ci_f64(&in) == -2.25 && ci_f64(&in) == 1.5);
  CHECK(value_of(r, 1, little, &in, &kind) && kind == TK_STRUCT &&
        ci_f64(&in) == -1.5 && ci_f64(&in) == 2.25);
  rtmc_call_free(r);

  int32_t seq[] = {1, 11, 21, 31};
  co_init(&a[0], little);
  any_longseq(&a[0], seq, 4);
  r = call(c, OP_REVERSE, a, 1, little);
  CHECK(value_of(r, -1, little, &in, &kind) &&
        (kind == TK_ALIAS || kind == TK_SEQUENCE));
  CHECK(ci_u32(&in) == 4 && ci_i32(&in) == 31 && ci_i32(&in) == 21 &&
        ci_i32(&in) == 11 && ci_i32(&in) == 1 && !in.err);
  rtmc_call_free(r);

  co_init(&a[0], little);
  any_double(&a[0], 7.0);
  co_init(&a[1], little);
  any_double(&a[1], 2.0);
  r = call(c, OP_DIVIDE, a, 2, little);
  CHECK(value_of(r, -1, little, &in, &kind) && kind == TK_DOUBLE &&
        fabs(ci_f64(&in) - 3.5) < 1e-12);
  rtmc_call_free(r);

  /* a user exception */
  co_init(&a[0], little);
  any_double(&a[0], 1.0);
  co_init(&a[1], little);
  any_double(&a[1], 0.0);
  r = call(c, OP_DIVIDE, a, 2, little);
  CHECK(rtmc_call_outcome(r) == RTMC_CALL_USER_EXCEPTION);
  rtmc_bytes e = {NULL, 0};
  CHECK(rtmc_call_result(r, &e) == RTMC_NOT_FOUND);
  CHECK_OK(rtmc_call_user_exception(r, &e));
  ci_init(&in, e.data, e.len, little);
  CHECK(ci_typecode(&in) == TK_EXCEPT);
  CHECK(strcmp(ci_str(&in), "IDL:RtmcTest/Failure:1.0") == 0);
  CHECK(strcmp(ci_str(&in), "divide by zero") == 0 && ci_i32(&in) == 7 &&
        !in.err);
  rtmc_call_free(r);

  /* a system exception */
  r = call(c, OP_FAIL_SYSTEM, NULL, 0, little);
  CHECK(rtmc_call_outcome(r) == RTMC_CALL_SYSTEM_EXCEPTION);
  const char *id = NULL;
  uint32_t minor = 0;
  int32_t completed = -1;
  CHECK_OK(rtmc_call_system_exception(r, &id, &minor, &completed));
  CHECK(id != NULL && strcmp(id, "IDL:omg.org/CORBA/BAD_PARAM:1.0") == 0);
  CHECK(minor == 42 && completed == RTMC_COMPLETED_NO);
  rtmc_call_free(r);

  /* oneway */
  int before = notified();
  for (int i = 0; i < 3; ++i) {
    co_init(&a[0], little);
    any_string(&a[0], "hey");
    r = call(c, OP_NOTIFY, a, 1, little);
    CHECK(rtmc_call_outcome(r) == RTMC_CALL_OK);
    CHECK(rtmc_call_result(r, &result) == RTMC_OK && result.len == 0);
    rtmc_call_free(r);
  }
  int after = before;
  for (int i = 0; i < 500 && after < before + 3; ++i) {
    sleep_ms(10);
    after = notified();
  }
  CHECK(after == before + 3);
  /* ... and the provider's count, through a call */
  r = call(c, OP_NOTIFIED, NULL, 0, little);
  CHECK(value_of(r, -1, little, &in, &kind) && ci_i32(&in) == after);
  rtmc_call_free(r);

  /* the caller's mistakes */
  rtmc_call *none_call = NULL;
  co_init(&a[0], little);
  any_long(&a[0], 1);
  rtmc_bytes one = bytes_of(&a[0]);
  CHECK(rtmc_consumer_invoke(c, OP_ADD, &one, 1, little, &none_call) ==
        RTMC_BAD_PARAMETER); /* too few */
  CHECK(rtmc_consumer_invoke(c, OP_COUNT, NULL, 0, little, &none_call) ==
        RTMC_BAD_PARAMETER); /* no such operation */
  rtmc_bytes garbage[2] = {{one.data, 2}, one};
  CHECK(rtmc_consumer_invoke(c, OP_ADD, garbage, 2, little, &none_call) ==
        RTMC_BAD_PARAMETER); /* not an any */
  CHECK(none_call == NULL);
  co_free(&a[0]);
}

static atomic_int g_adder_failures;

/* One of the threads calling add concurrently. */
static void *adder(void *arg) {
  rtmc_consumer *c = arg;
  for (int32_t i = 0; i < 100; ++i) {
    cdr_out a[2];
    co_init(&a[0], 1);
    any_long(&a[0], i);
    co_init(&a[1], 1);
    any_long(&a[1], 1000);
    rtmc_bytes b[2] = {bytes_of(&a[0]), bytes_of(&a[1])};
    rtmc_call *r = NULL;
    cdr_in in;
    uint32_t kind = 0;
    if (rtmc_consumer_invoke(c, OP_ADD, b, 2, 1, &r) != RTMC_OK ||
        !value_of(r, -1, 1, &in, &kind) || ci_i32(&in) != i + 1000) {
      atomic_fetch_add(&g_adder_failures, 1);
    }
    rtmc_call_free(r);
    co_free(&a[0]);
    co_free(&a[1]);
  }
  return NULL;
}

static int cxx_notified(void) { return svc_peer_notified("CxxService0"); }
static int c0_notified(void) { return atomic_load(&g_providers[0].notified); }

static void activate(rtmc_component *c) {
  CHECK_OK(rtmc_component_activate(c, 0));
  int32_t state = 0;
  for (int i = 0; i < 500; ++i) {
    if (rtmc_component_state(c, 0, &state) == RTMC_OK && state == 2) { break; }
    sleep_ms(10);
  }
  CHECK(state == 2);
}

int main(void) {
  CHECK((rtmc_abi_version() & 0xffffu) >= 3);
  const char *argv[] = {"test_service",
                        "-o", "naming.enable:NO",
                        "-o", "manager.corba_servant:" RTMC_TEST_CORBA_SERVANT,
                        "-o", "manager.shutdown_on_nortcs:NO",
                        "-o", "manager.shutdown_auto:NO",
                        "-o", "logger.enable:NO",
                        "-o", "corba.endpoints:127.0.0.1:"};
  int argc = (int)(sizeof argv / sizeof argv[0]);
  rtmc_manager *mgr = NULL;
  CHECK_OK(rtmc_manager_init(argc, argv, RTMC_INIT_KEEP_HOST_SIGNALS, &mgr));
  printf("OpenRTM-aist %s on %s\n", rtmc_openrtm_version(), rtmc_orb_name());

  /* After Manager::init: the TypeCodes are read by the ORB. */
  check_bad_descriptions();
  g_calc_le = make_calc(1);
  g_calc_be = make_calc(0);
  if (g_calc_le == NULL || g_calc_be == NULL) { return 1; }
  uint32_t index = 99;
  CHECK_OK(rtmc_interface_find_operation(g_calc_le, "divide", &index));
  CHECK(index == OP_DIVIDE);

  CHECK_OK(rtmc_manager_set_module_init(mgr, module_init, NULL));
  CHECK_OK(rtmc_manager_activate(mgr));
  CHECK_OK(rtmc_manager_run(mgr, 0));

  rtmc_component *c0 = NULL, *c1 = NULL, *none = NULL;
  CHECK_OK(rtmc_manager_create_component(mgr, "CService", &c0));
  CHECK_OK(rtmc_manager_create_component(mgr, "CService", &c1));
  CHECK_OK(rtmc_manager_create_component(mgr, "CxxService", &none));
  if (c0 == NULL || c1 == NULL) {
    fprintf(stderr, "cannot create the components\n");
    return 1;
  }
  /* The components keep their own references. */
  rtmc_interface_release(g_calc_le);
  rtmc_interface_release(g_calc_be);
  svc_comp *s0 = rtmc_component_user(c0);
  svc_comp *s1 = rtmc_component_user(c1);
  CHECK(s0->dup_port_refused);
  const char *v = peer_port_property("CService0", "provide", "port.port_type");
  CHECK(v != NULL && strcmp(v, "CorbaPort") == 0);

  char id[128];
  /* ---- C++ consumer -> C provider while the provider's component is
   * inactive: its reference carries the repository id, so the consumer's
   * _narrow need not ask the (deactivated) provider ---- */
  CHECK(peer_connect("CxxService0", "use", "CService0", "provide", NULL, id,
                     sizeof id) == 0);
  CHECK(peer_disconnect("CxxService0", "use", id) == 0);

  activate(c0);
  activate(c1);
  CHECK(svc_peer_activate("CxxService0") == 0);

  /* ---- not connected ---- */
  CHECK(rtmc_consumer_is_connected(s0->consumer) == 0);
  rtmc_call *r = NULL;
  CHECK(rtmc_consumer_invoke(s0->consumer, OP_NAME, NULL, 0, 1, &r) ==
        RTMC_BAD_STATE);
  CHECK(r == NULL);

  /* ---- C++ consumer -> C provider (DSI) ---- */
  CHECK(peer_connect("CxxService0", "use", "CService0", "provide", NULL, id,
                     sizeof id) == 0);
  CHECK(svc_peer_check_consumer("CxxService0", "c") == 0);
  CHECK(atomic_load(&g_providers[0].misuse_refused) >= 1);
  CHECK(peer_disconnect("CxxService0", "use", id) == 0);

  /* ---- C consumer (DII) -> C++ provider, both byte orders ---- */
  CHECK(peer_connect("CService0", "use", "CxxService0", "provide", NULL, id,
                     sizeof id) == 0);
  CHECK(rtmc_consumer_is_connected(s0->consumer) == 1);
  check_consumer(s0->consumer, "cxx", 1, cxx_notified);
  check_consumer(s0->consumer, "cxx", 0, cxx_notified);
  CHECK(peer_disconnect("CService0", "use", id) == 0);
  CHECK(rtmc_consumer_is_connected(s0->consumer) == 0);

  /* ---- C consumer -> C provider (described in the other byte order) ---- */
  CHECK(peer_connect("CService1", "use", "CService0", "provide", NULL, id,
                     sizeof id) == 0);
  check_consumer(s1->consumer, "c", 1, c0_notified);
  check_consumer(s1->consumer, "c", 0, c0_notified);
  CHECK(peer_disconnect("CService1", "use", id) == 0);

  /* ---- concurrent calls ---- */
  CHECK(peer_connect("CService1", "use", "CService0", "provide", NULL, id,
                     sizeof id) == 0);
  pthread_t threads[4];
  for (int i = 0; i < 4; ++i) {
    pthread_create(&threads[i], NULL, adder, s1->consumer);
  }
  for (int i = 0; i < 4; ++i) { pthread_join(threads[i], NULL); }
  CHECK(atomic_load(&g_adder_failures) == 0);
  CHECK(peer_disconnect("CService1", "use", id) == 0);

  rtmc_manager_terminate();
  CHECK_OK(rtmc_manager_join(mgr));
  /* every provider's user was released once, after its last call */
  CHECK(atomic_load(&g_providers[0].released) == 1);
  CHECK(atomic_load(&g_providers[1].released) == 1);
  CHECK(atomic_load(&g_providers[0].calls) > 0);

  if (g_failures != 0) {
    fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
