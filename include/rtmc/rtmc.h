/*
 * librtmc: an ORB-independent C API over OpenRTM-aist (C++).
 *
 * The API exposes only opaque handles, UTF-8 strings, byte buffers and
 * callback tables. No CORBA type crosses it, so the same header works with
 * an OpenRTM-aist built on omniORB, TAO or rustorb.
 *
 * Conventions
 * - Functions return an rtmc_status and give their results through out
 *   parameters. On failure rtmc_last_error() describes the error on the
 *   calling thread.
 * - Strings that librtmc returns are allocated by librtmc and must be
 *   released with rtmc_free().
 * - Handles (rtmc_manager, rtmc_component) are owned by the C++ side; the
 *   caller never frees them.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef RTMC_RTMC_H
#define RTMC_RTMC_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  if defined(RTMC_BUILDING)
#    define RTMC_API __declspec(dllexport)
#  else
#    define RTMC_API __declspec(dllimport)
#  endif
#else
#  define RTMC_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* ABI version                                                         */
/* ------------------------------------------------------------------ */

/* Incompatible change: MAJOR goes up. New functions or new vtable entries
 * appended at the end: MINOR goes up. */
#define RTMC_ABI_MAJOR 0
#define RTMC_ABI_MINOR 1

/* (major << 16) | minor of the loaded library. A binding accepts the library
 * when the major matches and the minor is at least the one it was built for. */
RTMC_API uint32_t rtmc_abi_version(void);

/* "2.1.0": the OpenRTM-aist version librtmc was built against. Static. */
RTMC_API const char *rtmc_openrtm_version(void);

/* "omniORB", "TAO", "rustorb", ...: the ORB of that OpenRTM-aist. Static. */
RTMC_API const char *rtmc_orb_name(void);

/* ------------------------------------------------------------------ */
/* Status, errors and memory                                           */
/* ------------------------------------------------------------------ */

typedef enum rtmc_status {
  RTMC_OK = 0,
  RTMC_BAD_PARAMETER = 1,   /* a NULL handle, a NULL out pointer, ... */
  RTMC_BAD_STATE = 2,       /* e.g. manager not initialised yet */
  RTMC_NOT_FOUND = 3,       /* no such component, parameter, context, ... */
  RTMC_NO_RESOURCE = 4,     /* e.g. all factory slots are used */
  RTMC_RTC_ERROR = 5,       /* OpenRTM returned an error */
  RTMC_CORBA_EXCEPTION = 6, /* a CORBA exception was raised */
  RTMC_INTERNAL_ERROR = 7   /* any other C++ exception */
} rtmc_status;

/* Message of the last failed call on this thread ("" when none). The
 * pointer stays valid until the next librtmc call on the same thread. */
RTMC_API const char *rtmc_last_error(void);

/* Releases a string or buffer that librtmc returned. NULL is ignored. */
RTMC_API void rtmc_free(void *p);

/* ------------------------------------------------------------------ */
/* RTC return codes (RTC::ReturnCode_t)                                */
/* ------------------------------------------------------------------ */

enum {
  RTMC_RTC_OK = 0,
  RTMC_RTC_ERROR_CODE = 1,
  RTMC_RTC_BAD_PARAMETER = 2,
  RTMC_RTC_UNSUPPORTED = 3,
  RTMC_RTC_OUT_OF_RESOURCES = 4,
  RTMC_RTC_PRECONDITION_NOT_MET = 5
};

/* ------------------------------------------------------------------ */
/* Handles                                                             */
/* ------------------------------------------------------------------ */

typedef struct rtmc_manager rtmc_manager;
typedef struct rtmc_component rtmc_component;

/* ------------------------------------------------------------------ */
/* Component callbacks                                                 */
/* ------------------------------------------------------------------ */

/* A callback table registered with a factory. `size` must be
 * sizeof(rtmc_component_vtable) as the caller knows it, so entries added in
 * later minor versions read as NULL for older callers. A NULL lifecycle
 * entry returns RTMC_RTC_OK on the C++ side without calling out.
 *
 * Threads: create/destroy/on_initialize/on_finalize run on the thread that
 * creates or deletes the component (or an ORB upcall thread for exit());
 * on_startup..on_rate_changed run on the execution context's thread;
 * on_config_update runs on the execution context's thread or an ORB upcall
 * thread. None of them is a thread the caller created. */
typedef struct rtmc_component_vtable {
  uint32_t size;

  /* Makes the language-side object for a new component and returns its
   * user pointer. Returning NULL makes the creation fail (no other
   * callback is called, destroy included). Required. */
  void *(*create)(void *factory_user, rtmc_component *comp);
  /* Called exactly once when the component is destroyed (after
   * on_finalize). Optional. */
  void (*destroy)(void *user);

  int32_t (*on_initialize)(void *user);
  int32_t (*on_finalize)(void *user);
  int32_t (*on_startup)(void *user, int32_t ec_id);
  int32_t (*on_shutdown)(void *user, int32_t ec_id);
  int32_t (*on_activated)(void *user, int32_t ec_id);
  int32_t (*on_deactivated)(void *user, int32_t ec_id);
  int32_t (*on_execute)(void *user, int32_t ec_id);
  int32_t (*on_aborting)(void *user, int32_t ec_id);
  int32_t (*on_error)(void *user, int32_t ec_id);
  int32_t (*on_reset)(void *user, int32_t ec_id);
  int32_t (*on_state_update)(void *user, int32_t ec_id);
  int32_t (*on_rate_changed)(void *user, int32_t ec_id);

  /* A bound configuration parameter got a new value (see
   * rtmc_component_bind_parameter), including its first value while it is
   * bound. `value` is only valid during the call. Optional. */
  void (*on_config_update)(void *user, const char *param_name,
                           const char *value);
} rtmc_component_vtable;

/* ------------------------------------------------------------------ */
/* Manager                                                             */
/* ------------------------------------------------------------------ */

enum {
  /* Keep the host's SIGINT handler instead of OpenRTM's. The host then
   * calls rtmc_manager_terminate() itself (Ruby's Interrupt, .NET's
   * Console.CancelKeyPress). */
  RTMC_INIT_KEEP_HOST_SIGNALS = 1u << 0
};

/* Manager::init(argc, argv). There is one manager per process; a second
 * call returns the same handle. argv may be NULL when argc is 0. */
RTMC_API rtmc_status rtmc_manager_init(int argc, const char *const *argv,
                                       uint32_t flags, rtmc_manager **out);

/* The manager after rtmc_manager_init, or NULL. */
RTMC_API rtmc_manager *rtmc_manager_instance(void);

/* Called once from rtmc_manager_activate(), on its thread, typically to
 * register factories and create components. Replaces an earlier proc. */
typedef void (*rtmc_module_init_fn)(void *ctx, rtmc_manager *m);
RTMC_API rtmc_status rtmc_manager_set_module_init(rtmc_manager *m,
                                                  rtmc_module_init_fn fn,
                                                  void *ctx);

RTMC_API rtmc_status rtmc_manager_activate(rtmc_manager *m);

/* Runs the manager. With block != 0 it returns after the manager stopped
 * (as rtmc_manager_join). The handle is invalid after that. */
RTMC_API rtmc_status rtmc_manager_run(rtmc_manager *m, int block);

/* Asks the manager to stop (Manager::terminate). Async-signal-safe; may be
 * called from any thread. */
RTMC_API void rtmc_manager_terminate(void);

/* Waits until a manager started with rtmc_manager_run(m, 0) has stopped,
 * then releases it. All components are destroyed (their vtable's destroy
 * has run) when this returns. */
RTMC_API rtmc_status rtmc_manager_join(rtmc_manager *m);

/* Value of a manager configuration key (e.g. "logger.log_level"); "" when
 * the key is unset. Free *out with rtmc_free. */
RTMC_API rtmc_status rtmc_manager_get_config(rtmc_manager *m, const char *key,
                                             char **out);

/* Registers a component type. `profile` is a NULL-terminated array of
 * key/value strings ("implementation_id", "MyComp", "type_name", ...,
 * NULL); "implementation_id" is required. The vtable and the
 * strings are copied. factory_user is passed to vt->create. */
RTMC_API rtmc_status rtmc_manager_register_factory(
    rtmc_manager *m, const char *const *profile,
    const rtmc_component_vtable *vt, void *factory_user);

/* Number of factories rtmc_manager_register_factory can still register. */
RTMC_API uint32_t rtmc_manager_free_factory_slots(void);

/* Manager::createComponent("MyComp?instance_name=c0&exec_cxt.periodic.rate=100").
 * *out is NULL when the component was created but is not a librtmc one
 * (e.g. a C++ component from a loaded module). */
RTMC_API rtmc_status rtmc_manager_create_component(rtmc_manager *m,
                                                   const char *comp_args,
                                                   rtmc_component **out);

/* Finalizes and deletes a component by its instance name, as
 * RTObject::exit() (on_finalize and destroy follow). */
RTMC_API rtmc_status rtmc_manager_delete_component(rtmc_manager *m,
                                                   const char *instance_name);

/* A component created through librtmc, by its instance name. */
RTMC_API rtmc_status rtmc_manager_get_component(rtmc_manager *m,
                                                const char *instance_name,
                                                rtmc_component **out);

/* ------------------------------------------------------------------ */
/* Component                                                           */
/* ------------------------------------------------------------------ */

/* The user pointer vt->create returned. */
RTMC_API void *rtmc_component_user(rtmc_component *c);

/* Instance name (e.g. "MyComp0"). Free with rtmc_free. */
RTMC_API rtmc_status rtmc_component_instance_name(rtmc_component *c,
                                                  char **out);

/* Stringified object reference ("IOR:..."). Free with rtmc_free. */
RTMC_API rtmc_status rtmc_component_ior(rtmc_component *c, char **out);

/* RTObject::exit(): finalizes the component; on_finalize and destroy follow. */
RTMC_API rtmc_status rtmc_component_exit(rtmc_component *c);

/* Activates / deactivates the component in one of its execution contexts
 * (ec_id 0 is the context it owns). */
RTMC_API rtmc_status rtmc_component_activate(rtmc_component *c, int32_t ec_id);
RTMC_API rtmc_status rtmc_component_deactivate(rtmc_component *c,
                                               int32_t ec_id);

/* Lifecycle state of the component in an execution context:
 * 0 CREATED, 1 INACTIVE, 2 ACTIVE, 3 ERROR. */
RTMC_API rtmc_status rtmc_component_state(rtmc_component *c, int32_t ec_id,
                                          int32_t *out);

RTMC_API rtmc_status rtmc_component_get_rate(rtmc_component *c, int32_t ec_id,
                                             double *out_hz);
RTMC_API rtmc_status rtmc_component_set_rate(rtmc_component *c, int32_t ec_id,
                                             double hz);

/* Log levels of the component logger (RTC::Logger). */
enum {
  RTMC_LOG_FATAL = 1,
  RTMC_LOG_ERROR = 2,
  RTMC_LOG_WARN = 3,
  RTMC_LOG_INFO = 4,
  RTMC_LOG_DEBUG = 5,
  RTMC_LOG_TRACE = 6,
  RTMC_LOG_VERBOSE = 7,
  RTMC_LOG_PARANOID = 8
};

/* Writes one message to the component's logger (written only when the
 * manager's logger.log_level allows `level`). */
RTMC_API rtmc_status rtmc_component_log(rtmc_component *c, int32_t level,
                                        const char *message);

/* Non-zero when a message at `level` would be written. */
RTMC_API int rtmc_component_log_enabled(rtmc_component *c, int32_t level);

/* Binds a configuration parameter as a string (bindParameter<std::string>).
 * Call it from on_initialize, as in C++. The language side converts the
 * string to its own type. Fails with RTMC_BAD_PARAMETER when the name is
 * already bound. */
RTMC_API rtmc_status rtmc_component_bind_parameter(rtmc_component *c,
                                                   const char *name,
                                                   const char *default_value);

/* Current value of a bound parameter. Free with rtmc_free. */
RTMC_API rtmc_status rtmc_component_get_parameter(rtmc_component *c,
                                                  const char *name,
                                                  char **out);

/* Makes a configuration set active (ConfigAdmin::activateConfigurationSet).
 * As in C++, bound values change, and on_config_update is called, at the
 * next update OpenRTM makes (before on_activated, after on_execute or
 * on_state_update). */
RTMC_API rtmc_status rtmc_component_activate_config_set(rtmc_component *c,
                                                        const char *set_id);

#ifdef __cplusplus
}
#endif

#endif /* RTMC_RTMC_H */
