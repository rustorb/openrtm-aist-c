/* C unit tests of the librtmc core: manager, factories, lifecycle callbacks,
 * execution context rate, logging and configuration parameters.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#define _POSIX_C_SOURCE 200809L
#include "rtmc/rtmc.h"

#include <signal.h>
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

/* Waits up to 5 s for cond. */
#define WAIT_FOR(cond)                                                  \
  do {                                                                  \
    for (int i_ = 0; i_ < 500 && !(cond); ++i_) { sleep_ms(10); }       \
    CHECK(cond);                                                        \
  } while (0)

/* ---- a component written in C ------------------------------------- */

enum {
  CB_INITIALIZE, CB_FINALIZE, CB_STARTUP, CB_SHUTDOWN, CB_ACTIVATED,
  CB_DEACTIVATED, CB_EXECUTE, CB_ABORTING, CB_ERROR, CB_RESET,
  CB_STATE_UPDATE, CB_RATE_CHANGED, CB_COUNT
};

typedef struct factory_info {
  int id;
} factory_info;

typedef struct test_comp {
  rtmc_component *handle;
  const factory_info *factory;
  atomic_int calls[CB_COUNT];
  atomic_int config_updates;
  char last_gain[64];
  atomic_int gain_seen; /* bumps when last_gain changes */
} test_comp;

static atomic_int g_created = 0;
static atomic_int g_destroyed = 0;
static test_comp *g_last_comp = NULL;

static void *tc_create(void *factory_user, rtmc_component *comp) {
  test_comp *t = calloc(1, sizeof *t);
  t->handle = comp;
  t->factory = factory_user;
  g_last_comp = t;
  atomic_fetch_add(&g_created, 1);
  return t;
}

static void tc_destroy(void *user) {
  atomic_fetch_add(&g_destroyed, 1);
  free(user);
}

static int32_t tc_on_initialize(void *user) {
  test_comp *t = user;
  atomic_fetch_add(&t->calls[CB_INITIALIZE], 1);
  if (rtmc_component_bind_parameter(t->handle, "gain", "0.5") != RTMC_OK) {
    return RTMC_RTC_ERROR_CODE;
  }
  /* OpenRTM keeps pointers to the name and the default: librtmc must copy
   * them, as a binding's strings may not outlive the call. */
  {
    char name[16], def[16];
    snprintf(name, sizeof name, "offset");
    snprintf(def, sizeof def, "0");
    if (rtmc_component_bind_parameter(t->handle, name, def) != RTMC_OK) {
      return RTMC_RTC_ERROR_CODE;
    }
    snprintf(name, sizeof name, "scale");
    snprintf(def, sizeof def, "9");
    if (rtmc_component_bind_parameter(t->handle, name, def) != RTMC_OK) {
      return RTMC_RTC_ERROR_CODE;
    }
    memset(name, 'x', sizeof name - 1);
    memset(def, 'y', sizeof def - 1);
  }
  /* binding the same name again is refused */
  if (rtmc_component_bind_parameter(t->handle, "gain", "0.5") !=
      RTMC_BAD_PARAMETER) {
    return RTMC_RTC_ERROR_CODE;
  }
  return RTMC_RTC_OK;
}

#define TC_EC_CB(name, idx)                                     \
  static int32_t tc_##name(void *user, int32_t ec_id) {         \
    (void)ec_id;                                                \
    atomic_fetch_add(&((test_comp *)user)->calls[idx], 1);      \
    return RTMC_RTC_OK;                                         \
  }
TC_EC_CB(on_activated, CB_ACTIVATED)
TC_EC_CB(on_deactivated, CB_DEACTIVATED)
TC_EC_CB(on_execute, CB_EXECUTE)
TC_EC_CB(on_rate_changed, CB_RATE_CHANGED)
TC_EC_CB(on_startup, CB_STARTUP)

static int32_t tc_on_finalize(void *user) {
  atomic_fetch_add(&((test_comp *)user)->calls[CB_FINALIZE], 1);
  return RTMC_RTC_OK;
}

static void tc_on_config_update(void *user, const char *name,
                                const char *value) {
  test_comp *t = user;
  atomic_fetch_add(&t->config_updates, 1);
  if (strcmp(name, "gain") == 0) {
    snprintf(t->last_gain, sizeof t->last_gain, "%s", value);
    atomic_fetch_add(&t->gain_seen, 1);
  }
}

static const rtmc_component_vtable k_vtable = {
    .size = sizeof(rtmc_component_vtable),
    .create = tc_create,
    .destroy = tc_destroy,
    .on_initialize = tc_on_initialize,
    .on_finalize = tc_on_finalize,
    .on_startup = tc_on_startup,
    .on_activated = tc_on_activated,
    .on_deactivated = tc_on_deactivated,
    .on_execute = tc_on_execute,
    .on_rate_changed = tc_on_rate_changed,
    /* the others stay NULL: the C++ side answers RTC_OK */
    .on_config_update = tc_on_config_update,
};

static void *null_create(void *factory_user, rtmc_component *comp) {
  (void)factory_user;
  (void)comp;
  return NULL;
}

static const char *const k_profile[] = {
    "implementation_id", "TestComp",
    "type_name", "TestComp",
    "description", "librtmc test component",
    "version", "1.0.0",
    "vendor", "rustorb",
    "category", "test",
    "activity_type", "PERIODIC",
    "kind", "DataFlowComponent",
    "max_instance", "4",
    "language", "C",
    "lang_type", "compile",
    "conf.default.gain", "1.5",
    "conf.default.offset", "4",
    "conf.alt.gain", "2.5",
    NULL};

static factory_info g_main_factory = {0};
static factory_info g_extra_factories[8];
static int g_module_init_calls = 0;

static void module_init(void *ctx, rtmc_manager *m) {
  CHECK(ctx == &g_module_init_calls);
  ++g_module_init_calls;

  CHECK_OK(rtmc_manager_register_factory(m, k_profile, &k_vtable,
                                         &g_main_factory));
  /* the same implementation_id twice */
  CHECK(rtmc_manager_register_factory(m, k_profile, &k_vtable,
                                      &g_main_factory) == RTMC_RTC_ERROR);
  CHECK(rtmc_last_error()[0] != '\0');

  /* vtable without create, and a profile without implementation_id */
  rtmc_component_vtable bad = k_vtable;
  bad.create = NULL;
  CHECK(rtmc_manager_register_factory(m, k_profile, &bad, NULL) ==
        RTMC_BAD_PARAMETER);
  const char *const no_id[] = {"type_name", "X", NULL};
  CHECK(rtmc_manager_register_factory(m, no_id, &k_vtable, NULL) ==
        RTMC_BAD_PARAMETER);

  /* an older caller's smaller vtable: entries past its size read as NULL */
  rtmc_component_vtable old = k_vtable;
  old.size = (uint32_t)offsetof(rtmc_component_vtable, on_config_update);
  const char *const old_profile[] = {"implementation_id", "OldComp",
                                     "type_name", "OldComp", NULL};
  CHECK_OK(rtmc_manager_register_factory(m, old_profile, &old,
                                         &g_main_factory));

  /* a factory whose create fails */
  rtmc_component_vtable nul = k_vtable;
  nul.create = null_create;
  const char *const null_profile[] = {"implementation_id", "NullComp",
                                      "type_name", "NullComp", NULL};
  CHECK_OK(rtmc_manager_register_factory(m, null_profile, &nul, NULL));

  /* several factories: each slot must hand its own factory_user */
  for (int i = 0; i < 8; ++i) {
    char id[32];
    snprintf(id, sizeof id, "Extra%d", i);
    g_extra_factories[i].id = i + 1;
    const char *const prof[] = {"implementation_id", id, "type_name", id,
                                NULL};
    CHECK_OK(rtmc_manager_register_factory(m, prof, &k_vtable,
                                           &g_extra_factories[i]));
  }
}

#ifndef _WIN32
static void host_sigint(int sig) { (void)sig; }
#endif

int main(void) {
  /* ---- ABI ---- */
  uint32_t abi = rtmc_abi_version();
  CHECK((abi >> 16) == RTMC_ABI_MAJOR);
  CHECK((abi & 0xffffu) >= RTMC_ABI_MINOR);
  printf("librtmc ABI %u.%u, OpenRTM-aist %s on %s\n", abi >> 16,
         abi & 0xffffu, rtmc_openrtm_version(), rtmc_orb_name());

  /* ---- no manager yet ---- */
  CHECK(rtmc_manager_instance() == NULL);
  CHECK(rtmc_manager_activate(NULL) == RTMC_BAD_STATE);
  rtmc_manager *mgr = NULL;
  CHECK(rtmc_manager_init(0, NULL, 0, NULL) == RTMC_BAD_PARAMETER);

#ifndef _WIN32
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = host_sigint;
  sigaction(SIGINT, &sa, NULL);
#endif

  const char *argv[] = {"test_core",
                        "-o", "naming.enable:NO",
                        "-o", "manager.corba_servant:" RTMC_TEST_CORBA_SERVANT,
                        "-o", "manager.shutdown_on_nortcs:NO",
                        "-o", "manager.shutdown_auto:NO",
                        "-o", "logger.enable:NO",
                        "-o", "exec_cxt.periodic.rate:100",
                        "-o", "corba.endpoints:127.0.0.1:"};
  int argc = (int)(sizeof argv / sizeof argv[0]);
  CHECK_OK(rtmc_manager_init(argc, argv, RTMC_INIT_KEEP_HOST_SIGNALS, &mgr));
  CHECK(mgr != NULL);
  CHECK(rtmc_manager_instance() == mgr);
  rtmc_manager *again = NULL;
  CHECK_OK(rtmc_manager_init(argc, argv, 0, &again));
  CHECK(again == mgr);

#ifndef _WIN32
  struct sigaction now;
  sigaction(SIGINT, NULL, &now);
  CHECK(now.sa_handler == host_sigint); /* host handler kept */
#endif

  char *value = NULL;
  CHECK_OK(rtmc_manager_get_config(mgr, "naming.enable", &value));
  CHECK(value != NULL && strcmp(value, "NO") == 0);
  rtmc_free(value);
  CHECK_OK(rtmc_manager_get_config(mgr, "no.such.key", &value));
  CHECK(value != NULL && value[0] == '\0');
  rtmc_free(value);

  uint32_t slots_before = rtmc_manager_free_factory_slots();
  CHECK_OK(rtmc_manager_set_module_init(mgr, module_init,
                                        &g_module_init_calls));
  CHECK_OK(rtmc_manager_activate(mgr));
  CHECK(g_module_init_calls == 1);
  CHECK(rtmc_manager_free_factory_slots() == slots_before - 11);
  CHECK_OK(rtmc_manager_run(mgr, 0));

  /* ---- create ---- */
  rtmc_component *comp = NULL;
  CHECK_OK(rtmc_manager_create_component(mgr, "TestComp", &comp));
  CHECK(comp != NULL);
  test_comp *tc = rtmc_component_user(comp);
  CHECK(tc != NULL && tc == g_last_comp && tc->handle == comp);
  CHECK(tc->factory == &g_main_factory);
  CHECK(atomic_load(&tc->calls[CB_INITIALIZE]) == 1);

  char *name = NULL;
  CHECK_OK(rtmc_component_instance_name(comp, &name));
  CHECK(name != NULL && strcmp(name, "TestComp0") == 0);
  rtmc_component *found = NULL;
  CHECK_OK(rtmc_manager_get_component(mgr, name, &found));
  CHECK(found == comp);
  rtmc_free(name);
  CHECK(rtmc_manager_get_component(mgr, "Nobody0", &found) == RTMC_NOT_FOUND);

  char *ior = NULL;
  CHECK_OK(rtmc_component_ior(comp, &ior));
  CHECK(ior != NULL && strncmp(ior, "IOR:", 4) == 0);
  rtmc_free(ior);

  /* ---- configuration ---- */
  /* bound with conf.default.gain, notified once while binding */
  CHECK_OK(rtmc_component_get_parameter(comp, "gain", &value));
  CHECK(value != NULL && strcmp(value, "1.5") == 0);
  rtmc_free(value);
  CHECK(atomic_load(&tc->gain_seen) >= 1 && strcmp(tc->last_gain, "1.5") == 0);
  /* bound from strings the binding overwrote afterwards */
  CHECK_OK(rtmc_component_get_parameter(comp, "offset", &value));
  CHECK(value != NULL && strcmp(value, "4") == 0);
  rtmc_free(value);
  CHECK_OK(rtmc_component_get_parameter(comp, "scale", &value));
  CHECK(value != NULL && strcmp(value, "9") == 0);
  rtmc_free(value);
  CHECK(rtmc_component_get_parameter(comp, "nope", &value) == RTMC_NOT_FOUND);
  CHECK(rtmc_component_activate_config_set(comp, "nope") == RTMC_NOT_FOUND);

  /* ---- execution context ---- */
  double hz = 0;
  CHECK_OK(rtmc_component_get_rate(comp, 0, &hz));
  CHECK(hz > 99.9 && hz < 100.1);
  CHECK_OK(rtmc_component_set_rate(comp, 0, 200.0));
  CHECK_OK(rtmc_component_get_rate(comp, 0, &hz));
  CHECK(hz > 199.9 && hz < 200.1);
  WAIT_FOR(atomic_load(&tc->calls[CB_RATE_CHANGED]) >= 1);
  CHECK(rtmc_component_get_rate(comp, 7, &hz) == RTMC_NOT_FOUND);

  int32_t state = -1;
  CHECK_OK(rtmc_component_state(comp, 0, &state));
  CHECK(state == 1); /* INACTIVE */
  CHECK(atomic_load(&tc->calls[CB_STARTUP]) >= 1);

  CHECK_OK(rtmc_component_activate(comp, 0));
  WAIT_FOR(atomic_load(&tc->calls[CB_ACTIVATED]) == 1);
  WAIT_FOR(atomic_load(&tc->calls[CB_EXECUTE]) >= 5);
  CHECK_OK(rtmc_component_state(comp, 0, &state));
  CHECK(state == 2); /* ACTIVE */

  /* switching the configuration set updates the bound value in the EC */
  int seen = atomic_load(&tc->gain_seen);
  CHECK_OK(rtmc_component_activate_config_set(comp, "alt"));
  WAIT_FOR(atomic_load(&tc->gain_seen) > seen);
  CHECK(strcmp(tc->last_gain, "2.5") == 0);
  CHECK_OK(rtmc_component_get_parameter(comp, "gain", &value));
  CHECK(value != NULL && strcmp(value, "2.5") == 0);
  rtmc_free(value);

  /* ---- logging ---- */
  CHECK_OK(rtmc_component_log(comp, RTMC_LOG_INFO, "hello from C"));
  CHECK(rtmc_component_log(comp, 0, "bad level") == RTMC_BAD_PARAMETER);
  CHECK(rtmc_component_log_enabled(comp, 42) == 0);

  CHECK_OK(rtmc_component_deactivate(comp, 0));
  WAIT_FOR(atomic_load(&tc->calls[CB_DEACTIVATED]) == 1);
  CHECK_OK(rtmc_component_state(comp, 0, &state));
  CHECK(state == 1);

  /* ---- several factories ---- */
  for (int i = 0; i < 8; ++i) {
    char id[32];
    snprintf(id, sizeof id, "Extra%d", i);
    rtmc_component *x = NULL;
    CHECK_OK(rtmc_manager_create_component(mgr, id, &x));
    test_comp *xt = x != NULL ? rtmc_component_user(x) : NULL;
    CHECK(xt != NULL && xt->factory == &g_extra_factories[i]);
  }

  /* an older vtable: no config notification, everything else works */
  rtmc_component *old = NULL;
  CHECK_OK(rtmc_manager_create_component(mgr, "OldComp", &old));
  test_comp *ot = old != NULL ? rtmc_component_user(old) : NULL;
  CHECK(ot != NULL && atomic_load(&ot->config_updates) == 0);

  /* create returning NULL fails the creation */
  rtmc_component *none = NULL;
  int created = atomic_load(&g_created);
  CHECK(rtmc_manager_create_component(mgr, "NullComp", &none) ==
        RTMC_RTC_ERROR);
  CHECK(none == NULL);
  CHECK(atomic_load(&g_created) == created);

  /* ---- delete and exit ---- */
  int destroyed = atomic_load(&g_destroyed);
  CHECK_OK(rtmc_manager_delete_component(mgr, "Extra00"));
  WAIT_FOR(atomic_load(&g_destroyed) == destroyed + 1);
  CHECK(rtmc_manager_delete_component(mgr, "Extra00") == RTMC_NOT_FOUND);

  int fin_before = atomic_load(&tc->calls[CB_FINALIZE]);
  CHECK(fin_before == 0);
  destroyed = atomic_load(&g_destroyed);
  CHECK_OK(rtmc_component_exit(comp)); /* tc is freed after this */
  WAIT_FOR(atomic_load(&g_destroyed) == destroyed + 1);
  CHECK(rtmc_manager_get_component(mgr, "TestComp0", &found) ==
        RTMC_NOT_FOUND);

  /* ---- shutdown: the remaining components are destroyed ---- */
  rtmc_manager_terminate();
  CHECK_OK(rtmc_manager_join(mgr));
  CHECK(rtmc_manager_instance() == NULL);
  CHECK(atomic_load(&g_destroyed) == atomic_load(&g_created));
  printf("created %d, destroyed %d components\n", atomic_load(&g_created),
         atomic_load(&g_destroyed));

  if (g_failures != 0) {
    fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  printf("all checks passed\n");
  return 0;
}
