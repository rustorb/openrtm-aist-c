/* C unit tests of librtmc's data ports: a component written in C with a
 * type-erased InPort / OutPort talks to a C++ component with
 * InPort<TimedLong> / OutPort<TimedLong> in the same process, over
 * corba_cdr and shared_memory, push and pull, in both byte orders.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "rtmc/rtmc.h"
#include "cxx_peer.h"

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

#define TIMED_LONG "IDL:RTC/TimedLong:1.0"

/* ---- RTC::TimedLong <-> CDR, as the language side does it ---------- */

typedef struct timed_long {
  uint32_t sec, nsec;
  int32_t data;
} timed_long;

static void put_u32(unsigned char *p, uint32_t v, int little) {
  for (int i = 0; i < 4; ++i) {
    p[little ? i : 3 - i] = (unsigned char)(v >> (8 * i));
  }
}

static uint32_t get_u32(const unsigned char *p, int little) {
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i) {
    v |= (uint32_t)p[little ? i : 3 - i] << (8 * i);
  }
  return v;
}

typedef struct encode_ctx {
  timed_long value;
  int calls;
  int calls_le, calls_be;
  int fail;
} encode_ctx;

static int32_t encode_timed_long(void *ctx, int little, rtmc_sink *sink) {
  encode_ctx *e = ctx;
  ++e->calls;
  if (little) { ++e->calls_le; } else { ++e->calls_be; }
  if (e->fail) { return 1; }
  unsigned char b[12];
  put_u32(b, e->value.sec, little);
  put_u32(b + 4, e->value.nsec, little);
  /* written in two pieces: the sink appends */
  if (rtmc_sink_write(sink, b, 8) != RTMC_OK) { return 1; }
  put_u32(b + 8, (uint32_t)e->value.data, little);
  return rtmc_sink_write(sink, b + 8, 4) == RTMC_OK ? 0 : 1;
}

/* Reads one TimedLong from p, waiting up to 5 s. 1 when read. */
static int read_timed_long(rtmc_inport *p, const char *connector,
                           timed_long *v, int *little_out) {
  for (int i = 0; i < 500; ++i) {
    const uint8_t *data = NULL;
    size_t len = 0;
    int little = -1, got = 0;
    if (rtmc_inport_read(p, connector, &data, &len, &little, &got) != RTMC_OK) {
      return 0;
    }
    if (got) {
      if (len != 12) {
        fprintf(stderr, "unexpected CDR length %zu\n", len);
        return 0;
      }
      v->sec = get_u32(data, little);
      v->nsec = get_u32(data + 4, little);
      v->data = (int32_t)get_u32(data + 8, little);
      if (little_out != NULL) { *little_out = little; }
      return 1;
    }
    sleep_ms(10);
  }
  return 0;
}

static int peer_read_wait(const char *comp, timed_long *v) {
  for (int i = 0; i < 500; ++i) {
    int r = peer_read(comp, &v->data, &v->sec, &v->nsec);
    if (r != 0) { return r; }
    sleep_ms(10);
  }
  return 0;
}

/* ---- the C component ---------------------------------------------- */

typedef struct data_comp {
  rtmc_component *handle;
  rtmc_inport *in;
  rtmc_outport *out;
  int dup_name_refused;
} data_comp;

static void *dc_create(void *factory_user, rtmc_component *comp) {
  (void)factory_user;
  data_comp *d = calloc(1, sizeof *d);
  d->handle = comp;
  return d;
}

static void dc_destroy(void *user) { free(user); }

static int32_t dc_on_initialize(void *user) {
  data_comp *d = user;
  if (rtmc_component_add_inport(d->handle, "in", TIMED_LONG, &d->in) !=
          RTMC_OK ||
      rtmc_component_add_outport(d->handle, "out", TIMED_LONG, &d->out) !=
          RTMC_OK) {
    return RTMC_RTC_ERROR_CODE;
  }
  rtmc_inport *dup = NULL;
  d->dup_name_refused =
      rtmc_component_add_inport(d->handle, "in", TIMED_LONG, &dup) ==
          RTMC_BAD_PARAMETER &&
      dup == NULL;
  return RTMC_RTC_OK;
}

static const rtmc_component_vtable k_vtable = {
    .size = sizeof(rtmc_component_vtable),
    .create = dc_create,
    .destroy = dc_destroy,
    .on_initialize = dc_on_initialize,
};

static const char *const k_profile[] = {
    "implementation_id", "CData", "type_name", "CData",
    "max_instance", "4", "language", "C", NULL};

static void module_init(void *ctx, rtmc_manager *m) {
  (void)ctx;
  rtmc_manager_register_factory(m, k_profile, &k_vtable, NULL);
  peer_register();
}

/* ---- one connection setting ------------------------------------- */

typedef struct setting {
  const char *label;
  const char *dataflow;  /* push / pull */
  const char *interface; /* corba_cdr / shared_memory */
  const char *endian;    /* little / big */
} setting;

static int32_t g_next = 1000;

static void exercise(data_comp *d, const setting *s) {
  printf("-- %s\n", s->label);
  const char *props[] = {"dataport.dataflow_type", s->dataflow,
                         "dataport.interface_type", s->interface,
                         "dataport.subscription_type", "flush",
                         "dataport.serializer.cdr.endian", s->endian,
                         NULL};
  const int want_little = strcmp(s->endian, "little") == 0;
  char id[128];

  /* C OutPort -> C++ InPort<TimedLong> */
  int rc = peer_connect("CData0", "out", "CxxPeer0", "in", props, id, sizeof id);
  CHECK(rc == 0);
  if (rc == 0) {
    CHECK(rtmc_outport_connector_count(d->out) == 1);
    encode_ctx e = {{7, 42, g_next++}, 0, 0, 0, 0};
    int ok = -1;
    CHECK_OK(rtmc_outport_write(d->out, encode_timed_long, &e, &ok));
    CHECK(ok == 1);
    CHECK(e.calls == 1 && (want_little ? e.calls_le : e.calls_be) == 1);
    timed_long got = {0, 0, 0};
    CHECK(peer_read_wait("CxxPeer0", &got) == 1);
    CHECK(got.data == e.value.data && got.sec == 7 && got.nsec == 42);
    CHECK(peer_disconnect("CData0", "out", id) == 0);
    CHECK(rtmc_outport_connector_count(d->out) == 0);
  }

  /* C++ OutPort<TimedLong> -> C InPort */
  rc = peer_connect("CxxPeer0", "out", "CData0", "in", props, id, sizeof id);
  CHECK(rc == 0);
  if (rc == 0) {
    CHECK(rtmc_inport_connector_count(d->in) == 1);
    const int32_t value = g_next++;
    CHECK(peer_write("CxxPeer0", value, 9, 99) == 0);
    if (strcmp(s->dataflow, "push") == 0) {
      for (int i = 0; i < 500 && !rtmc_inport_is_new(d->in); ++i) {
        sleep_ms(10);
      }
      CHECK(rtmc_inport_is_new(d->in) == 1);
      CHECK(rtmc_inport_is_empty(d->in) == 0);
    }
    timed_long got = {0, 0, 0};
    int little = -1;
    CHECK(read_timed_long(d->in, NULL, &got, &little) == 1);
    CHECK(got.data == value && got.sec == 9 && got.nsec == 99);
    CHECK(little == want_little);
    if (strcmp(s->dataflow, "push") == 0) {
      CHECK(rtmc_inport_is_new(d->in) == 0);
      CHECK(rtmc_inport_is_empty(d->in) == 1);
      /* reading again follows the buffer's read.empty_policy (by default
       * readback: the last sample again), as InPort<T>::read does */
    }
    CHECK(peer_disconnect("CData0", "in", id) == 0);
    CHECK(rtmc_inport_connector_count(d->in) == 0);
  }

  /* C OutPort -> C InPort (both librtmc) */
  rc = peer_connect("CData1", "out", "CData0", "in", props, id, sizeof id);
  CHECK(rc == 0);
  if (rc == 0) {
    rtmc_component *other = NULL;
    CHECK_OK(rtmc_manager_get_component(rtmc_manager_instance(), "CData1",
                                        &other));
    data_comp *d1 = other != NULL ? rtmc_component_user(other) : NULL;
    if (d1 != NULL) {
      encode_ctx e = {{1, 2, g_next++}, 0, 0, 0, 0};
      int ok = -1;
      CHECK_OK(rtmc_outport_write(d1->out, encode_timed_long, &e, &ok));
      CHECK(ok == 1 && e.calls == 1);
      timed_long got = {0, 0, 0};
      int little = -1;
      CHECK(read_timed_long(d->in, NULL, &got, &little) == 1);
      CHECK(got.data == e.value.data && got.sec == 1 && got.nsec == 2);
      CHECK(little == want_little);
    }
    CHECK(peer_disconnect("CData0", "in", id) == 0);
  }
}

/* Big endian connectors need OpenRTM-aist 2.1: in 2.0, an OutPort's push
 * connector is little endian whatever the profile says (OutPortBase
 * gives createConnector's connector its own m_littleEndian, always true),
 * while the InPort reads the profile's byte order (C++ to C++ as well). */
#ifndef RTMC_TEST_BIG_ENDIAN
#define RTMC_TEST_BIG_ENDIAN 1
#endif
/* Pull over shared_memory with OpenRTM-aist 2.0.2 leaves servants active
 * after their connectors are gone (omniORB: "a servant has been deleted
 * that is still activated"), and the ORB's shutdown then waits for ever. */
#ifndef RTMC_TEST_PULL_SHARED_MEMORY
#define RTMC_TEST_PULL_SHARED_MEMORY 1
#endif

static const setting k_settings[] = {
    {"push corba_cdr little", "push", "corba_cdr", "little"},
    {"push corba_cdr big", "push", "corba_cdr", "big"},
    {"pull corba_cdr little", "pull", "corba_cdr", "little"},
    {"pull corba_cdr big", "pull", "corba_cdr", "big"},
    {"push shared_memory little", "push", "shared_memory", "little"},
    {"push shared_memory big", "push", "shared_memory", "big"},
    {"pull shared_memory little", "pull", "shared_memory", "little"},
};

static int list_has(const char *list, const char *item) {
  /* comma separated, maybe with blanks */
  size_t n = strlen(item);
  const char *p = list;
  while (p != NULL && *p != '\0') {
    while (*p == ' ' || *p == ',') { ++p; }
    if (strncmp(p, item, n) == 0 && (p[n] == '\0' || p[n] == ',' || p[n] == ' ')) {
      return 1;
    }
    p = strchr(p, ',');
  }
  return 0;
}

int main(void) {
  CHECK((rtmc_abi_version() & 0xffffu) >= 2);
  const char *argv[] = {"test_dataport",
                        "-o", "naming.enable:NO",
                        "-o", "manager.corba_servant:" RTMC_TEST_CORBA_SERVANT,
                        "-o", "manager.shutdown_on_nortcs:NO",
                        "-o", "manager.shutdown_auto:NO",
                        "-o", "logger.enable:NO",
                        "-o", "corba.endpoints:127.0.0.1:"};
  int argc = (int)(sizeof argv / sizeof argv[0]);
  rtmc_manager *mgr = NULL;
  CHECK_OK(rtmc_manager_init(argc, argv, RTMC_INIT_KEEP_HOST_SIGNALS, &mgr));
  CHECK_OK(rtmc_manager_set_module_init(mgr, module_init, NULL));
  CHECK_OK(rtmc_manager_activate(mgr));
  CHECK_OK(rtmc_manager_run(mgr, 0));
  printf("OpenRTM-aist %s on %s\n", rtmc_openrtm_version(), rtmc_orb_name());

  rtmc_component *comp = NULL, *comp1 = NULL, *none = NULL;
  CHECK_OK(rtmc_manager_create_component(mgr, "CData", &comp));
  CHECK_OK(rtmc_manager_create_component(mgr, "CData", &comp1));
  CHECK_OK(rtmc_manager_create_component(mgr, "CxxPeer", &none));
  CHECK(none == NULL); /* a C++ component has no librtmc handle */
  CHECK_OK(rtmc_manager_create_component(mgr, "CxxPeer", &none));
  if (comp == NULL || comp1 == NULL) {
    fprintf(stderr, "cannot create the components\n");
    return 1;
  }
  data_comp *d = rtmc_component_user(comp);
  CHECK(d->in != NULL && d->out != NULL);
  CHECK(d->dup_name_refused);

  /* ---- port profiles ---- */
  const char *v = peer_port_property("CData0", "in", "dataport.data_type");
  CHECK(v != NULL && strcmp(v, TIMED_LONG) == 0);
  v = peer_port_property("CxxPeer0", "in", "dataport.data_type");
  CHECK(v != NULL && strcmp(v, TIMED_LONG) == 0); /* the same id as C++ */
  v = peer_port_property("CData0", "out", "port.port_type");
  CHECK(v != NULL && strcmp(v, "DataOutPort") == 0);
  v = peer_port_property("CData0", "in", "port.port_type");
  CHECK(v != NULL && strcmp(v, "DataInPort") == 0);
  v = peer_port_property("CData0", "out", "dataport.marshaling_types");
  CHECK(v != NULL && strcmp(v, "cdr") == 0);
  v = peer_port_property("CxxPeer0", "out", "dataport.interface_type");
  CHECK(v != NULL && list_has(v, "direct")); /* C++ offers it ... */
  v = peer_port_property("CData0", "out", "dataport.interface_type");
  CHECK(v != NULL && list_has(v, "corba_cdr") && list_has(v, "shared_memory") &&
        !list_has(v, "direct")); /* ... a librtmc port does not */
  v = peer_port_property("CData0", "in", "dataport.interface_type");
  CHECK(v != NULL && list_has(v, "corba_cdr") && !list_has(v, "direct"));
  v = peer_port_property("CData0", "in", "dataport.dataflow_type");
  CHECK(v != NULL && list_has(v, "push") && list_has(v, "pull"));

  /* ---- no connector ---- */
  encode_ctx e0 = {{0, 0, 1}, 0, 0, 0, 0};
  int ok = -1;
  CHECK_OK(rtmc_outport_write(d->out, encode_timed_long, &e0, &ok));
  CHECK(ok == 0 && e0.calls == 0);
  int got = -1;
  CHECK_OK(rtmc_inport_read(d->in, NULL, NULL, NULL, NULL, &got));
  CHECK(got == 0);
  CHECK(rtmc_inport_is_new(d->in) == 0);
  CHECK(rtmc_inport_is_empty(d->in) == 1);
  CHECK(rtmc_inport_read(NULL, NULL, NULL, NULL, NULL, &got) ==
        RTMC_BAD_PARAMETER);
  CHECK(rtmc_outport_write(d->out, NULL, NULL, &ok) == RTMC_BAD_PARAMETER);

  /* ---- each connection setting, both directions ---- */
  for (size_t i = 0; i < sizeof k_settings / sizeof k_settings[0]; ++i) {
#if !RTMC_TEST_BIG_ENDIAN
    if (strcmp(k_settings[i].endian, "big") == 0) { continue; }
#endif
#if !RTMC_TEST_PULL_SHARED_MEMORY
    if (strcmp(k_settings[i].dataflow, "pull") == 0 &&
        strcmp(k_settings[i].interface, "shared_memory") == 0) {
      continue;
    }
#endif
    exercise(d, &k_settings[i]);
  }

  /* ---- the "direct" interface type is refused ---- */
  {
    const char *props[] = {"dataport.dataflow_type", "push",
                           "dataport.interface_type", "direct", NULL};
    char id[128];
    CHECK(peer_connect("CxxPeer0", "out", "CData0", "in", props, id,
                       sizeof id) != 0);
    CHECK(rtmc_inport_connector_count(d->in) == 0);
  }

  /* ---- fan-out: one encoding per byte order ---- */
#if RTMC_TEST_BIG_ENDIAN
  {
    const char *little[] = {"dataport.dataflow_type", "push",
                            "dataport.interface_type", "corba_cdr",
                            "dataport.serializer.cdr.endian", "little", NULL};
    const char *big[] = {"dataport.dataflow_type", "push",
                         "dataport.interface_type", "corba_cdr",
                         "dataport.serializer.cdr.endian", "big", NULL};
    char id0[128], id1[128], id2[128];
    CHECK(peer_connect("CData0", "out", "CxxPeer0", "in", little, id0,
                       sizeof id0) == 0);
    CHECK(peer_connect("CData0", "out", "CxxPeer1", "in", little, id1,
                       sizeof id1) == 0);
    encode_ctx e = {{3, 4, g_next++}, 0, 0, 0, 0};
    CHECK_OK(rtmc_outport_write(d->out, encode_timed_long, &e, &ok));
    CHECK(ok == 1 && e.calls == 1 && e.calls_le == 1);
    timed_long r0 = {0, 0, 0}, r1 = {0, 0, 0};
    CHECK(peer_read_wait("CxxPeer0", &r0) == 1 && r0.data == e.value.data);
    CHECK(peer_read_wait("CxxPeer1", &r1) == 1 && r1.data == e.value.data);

    CHECK(peer_disconnect("CData0", "out", id1) == 0);
    CHECK(peer_connect("CData0", "out", "CxxPeer1", "in", big, id2,
                       sizeof id2) == 0);
    CHECK(rtmc_outport_connector_count(d->out) == 2);
    encode_ctx e2 = {{5, 6, g_next++}, 0, 0, 0, 0};
    CHECK_OK(rtmc_outport_write(d->out, encode_timed_long, &e2, &ok));
    CHECK(ok == 1 && e2.calls == 2 && e2.calls_le == 1 && e2.calls_be == 1);
    CHECK(peer_read_wait("CxxPeer0", &r0) == 1 && r0.data == e2.value.data);
    CHECK(peer_read_wait("CxxPeer1", &r1) == 1 && r1.data == e2.value.data &&
          r1.sec == 5 && r1.nsec == 6);

    /* an encode callback that gives up */
    encode_ctx bad = {{0, 0, 0}, 0, 0, 0, 1};
    CHECK(rtmc_outport_write(d->out, encode_timed_long, &bad, &ok) ==
          RTMC_BAD_PARAMETER);
    CHECK(ok == 0 && bad.calls == 1);

    CHECK(peer_disconnect("CData0", "out", id0) == 0);
    CHECK(peer_disconnect("CData0", "out", id2) == 0);
  }
#endif

  /* ---- fan-in: read by connector name ---- */
  {
    const char *props[] = {"dataport.dataflow_type", "push",
                           "dataport.interface_type", "corba_cdr", NULL};
    char id0[128], id1[128];
    CHECK(peer_connect("CxxPeer0", "out", "CData0", "in", props, id0,
                       sizeof id0) == 0);
    CHECK(peer_connect("CxxPeer1", "out", "CData0", "in", props, id1,
                       sizeof id1) == 0);
    CHECK(rtmc_inport_connector_count(d->in) == 2);
    CHECK(peer_write("CxxPeer1", 4711, 0, 0) == 0);
    timed_long r = {0, 0, 0};
    /* both connectors are named "test" by peer_connect */
    CHECK(read_timed_long(d->in, "test", &r, NULL) == 1 && r.data == 4711);
    const uint8_t *data = NULL;
    size_t len = 0;
    int little = 0;
    CHECK(rtmc_inport_read(d->in, "nobody", &data, &len, &little, &got) ==
          RTMC_NOT_FOUND);
    CHECK(got == 0 && data == NULL && len == 0);
    CHECK(peer_disconnect("CData0", "in", id0) == 0);
    CHECK(peer_disconnect("CData0", "in", id1) == 0);
  }

  /* ---- a component with connected ports goes away cleanly ---- */
  {
    const char *props[] = {"dataport.dataflow_type", "push",
                           "dataport.interface_type", "corba_cdr", NULL};
    char id[128];
    CHECK(peer_connect("CData1", "out", "CxxPeer0", "in", props, id,
                       sizeof id) == 0);
    CHECK_OK(rtmc_component_exit(comp1));
    for (int i = 0; i < 500; ++i) {
      rtmc_component *f = NULL;
      if (rtmc_manager_get_component(mgr, "CData1", &f) == RTMC_NOT_FOUND) {
        break;
      }
      sleep_ms(10);
    }
    rtmc_component *f = NULL;
    CHECK(rtmc_manager_get_component(mgr, "CData1", &f) == RTMC_NOT_FOUND);
  }

  rtmc_manager_terminate();
  CHECK_OK(rtmc_manager_join(mgr));

  if (g_failures != 0) {
    fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
