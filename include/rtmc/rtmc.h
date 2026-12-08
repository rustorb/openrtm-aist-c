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
 * - Handles (rtmc_manager, rtmc_component, rtmc_inport, rtmc_outport,
 *   rtmc_corbaport, rtmc_consumer) are owned by the C++ side; the caller
 *   never frees them. rtmc_interface is reference counted
 *   (rtmc_interface_release) and rtmc_call is freed with rtmc_call_free.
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
#define RTMC_ABI_MINOR 3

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
typedef struct rtmc_inport rtmc_inport;   /* since ABI 0.2 */
typedef struct rtmc_outport rtmc_outport; /* since ABI 0.2 */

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
 * NULL); "implementation_id" is required; "type_name" defaults to it and
 * "category" to "Generic". The vtable and the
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


/* ------------------------------------------------------------------ */
/* Data ports (since ABI 0.2)                                          */
/*                                                                     */
/* Data crosses the API as CDR bytes: the encapsulation without its    */
/* byte order octet, aligned from offset 0 (what OpenRTM's connectors  */
/* carry for marshaling_type "cdr"). The language side converts values */
/* to and from CDR itself (rustorb's Rustorb::Cdr / Rustorb.Cdr).      */
/* Connector types, push / pull, subscription types and buffer         */
/* policies are the C++ ones. A librtmc port does not offer the        */
/* in-process "direct" interface type, which needs the C++ data type.  */
/* ------------------------------------------------------------------ */

/* Adds an InPort / OutPort named `name` to the component, as addInPort /
 * addOutPort in C++ (its properties come from the component's
 * port.inport.<name>.* / port.outport.<name>.* configuration). `data_type`
 * is the repository id of the IDL type ("IDL:RTC/TimedLong:1.0"), which
 * becomes dataport.data_type and must match the peer's. Usually called from
 * on_initialize. The port lives as long as the component. Fails with
 * RTMC_BAD_PARAMETER when the component already has a port of that name. */
RTMC_API rtmc_status rtmc_component_add_inport(rtmc_component *c,
                                               const char *name,
                                               const char *data_type,
                                               rtmc_inport **out);
RTMC_API rtmc_status rtmc_component_add_outport(rtmc_component *c,
                                                const char *name,
                                                const char *data_type,
                                                rtmc_outport **out);

/* Number of connectors of the port (0 for a NULL port). */
RTMC_API uint32_t rtmc_inport_connector_count(rtmc_inport *p);
RTMC_API uint32_t rtmc_outport_connector_count(rtmc_outport *p);

/* InPort<T>::isNew() / isEmpty(): whether the buffer of the first
 * connector has unread data. 0 for a NULL port; isNew is 0 and isEmpty is
 * 1 without connectors. As in C++, a pull connector reads 0 / 1. */
RTMC_API int rtmc_inport_is_new(rtmc_inport *p);
RTMC_API int rtmc_inport_is_empty(rtmc_inport *p);

/* Reads one sample, as InPort<T>::read(connector_name): from the connector
 * of that name, or from the first one when connector_name is NULL or "".
 * *out_read is 1 and *data / *len / *little_endian describe the CDR bytes
 * when a sample was read; *out_read is 0 (and *data NULL, *len 0) when
 * there was none (no connector, buffer empty or timed out, pull failed).
 * The bytes belong to the port and stay valid until the next read of the
 * same port; read one port from one thread at a time. data, len and
 * little_endian may be NULL when not wanted; out_read may not. */
RTMC_API rtmc_status rtmc_inport_read(rtmc_inport *p,
                                      const char *connector_name,
                                      const uint8_t **data, size_t *len,
                                      int *little_endian, int *out_read);

/* Where an encode callback puts the CDR bytes of a sample. */
typedef struct rtmc_sink rtmc_sink;

/* Appends len bytes to the sample being encoded. */
RTMC_API rtmc_status rtmc_sink_write(rtmc_sink *sink, const void *data,
                                     size_t len);

/* Encodes the sample in the given byte order into sink (rtmc_sink_write)
 * and returns 0, or non-zero to give up the write. */
typedef int32_t (*rtmc_encode_fn)(void *ctx, int little_endian,
                                  rtmc_sink *sink);

/* Writes one sample to every connector, as OutPort<T>::write(). encode is
 * called on the calling thread, once for each byte order the connectors
 * use (serializer.cdr.endian; usually only little endian), before this
 * returns, and never when the port has no connector. It must not call
 * functions of this port. *out_ok (may be NULL) is 1 when every connector
 * took the sample, 0 when there is no connector or one failed (a connector
 * whose peer is gone is disconnected, as in C++). Returns
 * RTMC_BAD_PARAMETER when encode gave up. */
RTMC_API rtmc_status rtmc_outport_write(rtmc_outport *p, rtmc_encode_fn encode,
                                        void *ctx, int *out_ok);

/* ------------------------------------------------------------------ */
/* Service ports (since ABI 0.3)                                       */
/*                                                                     */
/* A CorbaPort provides and requires interfaces as in C++. The C++     */
/* side never knows the interface types: a provided interface is a     */
/* DSI servant (PortableServer::DynamicImplementation) and a required  */
/* one is called through DII (CORBA::Request), both built from an      */
/* interface description that the language side gives as TypeCodes.   */
/*                                                                     */
/* Values cross the API as anys in CDR: the TypeCode followed by the   */
/* value, from offset 0, in the byte order the call names (the CDR of  */
/* an any, without an encapsulation's byte order octet). TypeCodes are */
/* CDR in the same way. Operations whose parameters, result or         */
/* exceptions hold object references are not supported yet.           */
/* ------------------------------------------------------------------ */

typedef struct rtmc_interface rtmc_interface;
typedef struct rtmc_corbaport rtmc_corbaport;
typedef struct rtmc_consumer rtmc_consumer;
typedef struct rtmc_reply rtmc_reply;
typedef struct rtmc_call rtmc_call;

/* A byte buffer the caller owns (or librtmc owns, where it says so). */
typedef struct rtmc_bytes {
  const uint8_t *data;
  size_t len;
} rtmc_bytes;

/* Parameter modes (CORBA::ARG_IN, ARG_OUT, ARG_INOUT). */
enum { RTMC_PARAM_IN = 1, RTMC_PARAM_OUT = 2, RTMC_PARAM_INOUT = 3 };

typedef struct rtmc_param_desc {
  const char *name;
  int32_t mode;    /* RTMC_PARAM_* */
  rtmc_bytes type; /* TypeCode CDR */
} rtmc_param_desc;

typedef struct rtmc_operation_desc {
  const char *name;
  int32_t oneway;         /* non-zero for a oneway operation */
  rtmc_bytes result_type; /* TypeCode CDR; len 0 means void */
  const rtmc_param_desc *params;
  uint32_t param_count;
  const rtmc_bytes *exceptions; /* TypeCode CDR of each user exception */
  uint32_t exception_count;
} rtmc_operation_desc;

/* Makes an interface description: its repository id, the repository ids
 * of its base interfaces (NULL-terminated, NULL for none), and its
 * operations, including the inherited ones (op_index below is the
 * position in ops). Every TypeCode is CDR in the byte order little_endian
 * names. Everything is copied. Fails with RTMC_BAD_PARAMETER for a
 * TypeCode that cannot be read, a duplicate operation name, or a oneway
 * operation with a result, out / inout parameters or exceptions.
 * Release *out with rtmc_interface_release. */
RTMC_API rtmc_status rtmc_interface_create(const char *repo_id,
                                           const char *const *base_ids,
                                           const rtmc_operation_desc *ops,
                                           uint32_t op_count,
                                           int little_endian,
                                           rtmc_interface **out);

/* Drops the caller's reference; providers and consumers keep their own.
 * NULL is ignored. */
RTMC_API void rtmc_interface_release(rtmc_interface *iface);

/* The position of an operation in the description. */
RTMC_API rtmc_status rtmc_interface_find_operation(rtmc_interface *iface,
                                                   const char *name,
                                                   uint32_t *out_index);

/* Adds a CorbaPort named `name` to the component (addPort in C++).
 * Usually called from on_initialize, then followed by the
 * register_provider / register_consumer calls of the port. The port lives
 * as long as the component. Fails with RTMC_BAD_PARAMETER when the
 * component already has a port of that name. */
RTMC_API rtmc_status rtmc_component_add_corbaport(rtmc_component *c,
                                                  const char *name,
                                                  rtmc_corbaport **out);

/* Called for each request to a provided interface, on an ORB thread (more
 * than one at a time when requests come concurrently). args has one entry
 * per parameter of the operation: the any CDR of an in or inout argument,
 * {NULL, 0} for an out one, in the byte order little_endian names (the
 * host's). args and reply are valid only during the call. The callback
 * gives the result, out / inout values or an exception through the
 * rtmc_reply_* functions and returns 0; a non-zero return without an
 * exception set replies CORBA::UNKNOWN. For a oneway operation the reply
 * is not sent anywhere. */
typedef int32_t (*rtmc_dispatch_fn)(void *user, uint32_t op_index,
                                    const rtmc_bytes *args, uint32_t arg_count,
                                    int little_endian, rtmc_reply *reply);

/* Registers a provided interface (CorbaPort::registerProvider):
 * instance_name and type_name are the port interface's names that
 * connectors match. dispatch serves its requests with `user`; release
 * (may be NULL) is called once with `user` when the servant is destroyed,
 * after its last dispatch, on any thread. */
RTMC_API rtmc_status rtmc_corbaport_register_provider(
    rtmc_corbaport *port, const char *instance_name, const char *type_name,
    rtmc_interface *iface, rtmc_dispatch_fn dispatch, void (*release)(void *),
    void *user);

/* The result (for a non-void operation; required) and the out / inout
 * values (index: the parameter's position; each required) of a normal
 * reply, as any CDR in the byte order little_endian names. The value's
 * type must be the declared one. */
RTMC_API rtmc_status rtmc_reply_set_result(rtmc_reply *reply,
                                           const uint8_t *any, size_t len,
                                           int little_endian);
RTMC_API rtmc_status rtmc_reply_set_out(rtmc_reply *reply, uint32_t index,
                                        const uint8_t *any, size_t len,
                                        int little_endian);

/* Replies a user exception: an any CDR whose TypeCode is a tk_except one
 * of the operation's raises clause. */
RTMC_API rtmc_status rtmc_reply_set_user_exception(rtmc_reply *reply,
                                                   const uint8_t *any,
                                                   size_t len,
                                                   int little_endian);

/* Completion status of a system exception (CORBA::CompletionStatus). */
enum {
  RTMC_COMPLETED_YES = 0,
  RTMC_COMPLETED_NO = 1,
  RTMC_COMPLETED_MAYBE = 2
};

/* Replies a standard system exception, by name ("BAD_PARAM") or
 * repository id ("IDL:omg.org/CORBA/BAD_PARAM:1.0"). An unknown name
 * replies UNKNOWN. */
RTMC_API rtmc_status rtmc_reply_set_system_exception(rtmc_reply *reply,
                                                     const char *name,
                                                     uint32_t minor,
                                                     int32_t completed);

/* Registers a required interface (CorbaPort::registerConsumer). The
 * consumer is connected when a connector gives it a provider's object. */
RTMC_API rtmc_status rtmc_corbaport_register_consumer(
    rtmc_corbaport *port, const char *instance_name, const char *type_name,
    rtmc_interface *iface, rtmc_consumer **out);

/* 1 when the consumer has an object to call, else 0. */
RTMC_API int rtmc_consumer_is_connected(rtmc_consumer *c);

/* Calls operation op_index of the consumer's interface on its object
 * (DII), on the calling thread. args has one entry per parameter: the
 * any CDR of each in and inout argument in the byte order little_endian
 * names (out entries are ignored and may be {NULL, 0}). Returns RTMC_OK
 * with *out set when the call was made, whatever its outcome (a reply, a
 * user exception, a system exception), and RTMC_BAD_STATE when the
 * consumer is not connected. Free *out with rtmc_call_free. */
RTMC_API rtmc_status rtmc_consumer_invoke(rtmc_consumer *c, uint32_t op_index,
                                          const rtmc_bytes *args,
                                          uint32_t arg_count,
                                          int little_endian, rtmc_call **out);

/* Outcome of a call. */
enum {
  RTMC_CALL_OK = 0,
  RTMC_CALL_USER_EXCEPTION = 1,
  RTMC_CALL_SYSTEM_EXCEPTION = 2
};

RTMC_API int32_t rtmc_call_outcome(const rtmc_call *call);

/* The result (len 0 for void and oneway operations) and the out / inout
 * values of RTMC_CALL_OK, and the exception of RTMC_CALL_USER_EXCEPTION,
 * as any CDR in the byte order of the invoke. The bytes belong to the
 * call. RTMC_NOT_FOUND when the call has no such value. */
RTMC_API rtmc_status rtmc_call_result(const rtmc_call *call, rtmc_bytes *out);
RTMC_API rtmc_status rtmc_call_out(const rtmc_call *call, uint32_t index,
                                   rtmc_bytes *out);
RTMC_API rtmc_status rtmc_call_user_exception(const rtmc_call *call,
                                              rtmc_bytes *out);

/* The system exception of RTMC_CALL_SYSTEM_EXCEPTION: its repository id
 * ("IDL:omg.org/CORBA/TRANSIENT:1.0"; belongs to the call), minor code
 * and completion status (RTMC_COMPLETED_*). Each out pointer may be NULL. */
RTMC_API rtmc_status rtmc_call_system_exception(const rtmc_call *call,
                                                const char **repo_id,
                                                uint32_t *minor,
                                                int32_t *completed);

RTMC_API void rtmc_call_free(rtmc_call *call);

#ifdef __cplusplus
}
#endif

#endif /* RTMC_RTMC_H */
