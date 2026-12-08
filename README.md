# openrtm-aist-c

`librtmc`: a thin, ORB-independent C API over [OpenRTM-aist](https://github.com/OpenRTM/OpenRTM-aist) (C++).
It lets other languages write RT components on top of the C++ OpenRTM-aist:
the Ruby gem ([openrtm-aist-ruby](https://github.com/rustorb/openrtm-aist-ruby))
and the .NET package ([openrtm-aist-dotnet](https://github.com/rustorb/openrtm-aist-dotnet))
call it.

The API exposes only opaque handles, UTF-8 strings, byte buffers and callback
tables, never a CORBA type. `librtmc` is written against OpenRTM-aist's public
API and the standard C++ mapping only, so it builds against an installed
OpenRTM-aist 2.x on omniORB, or on [rustorb](https://github.com/rustorb/rustorb),
without changing OpenRTM-aist. The design is in rustorb's
[docs/openrtm-ruby-dotnet.md](https://github.com/rustorb/rustorb/blob/main/docs/openrtm-ruby-dotnet.md)
(plan [rustorb#284](https://github.com/rustorb/rustorb/issues/284)).

## Status

| Part | State |
| --- | --- |
| Manager, factories, lifecycle callbacks, `exit`, IOR, execution context rate and activation, logger, string configuration parameters, ABI version | done (rustorb#288) |
| Data ports: InPort / OutPort with CDR bytes, push / pull, `corba_cdr` / `shared_memory`, per-connector byte order, ABI 0.2 | done (rustorb#289) |
| Service ports: CorbaPort with provided interfaces (DSI) and required ones (DII), values as anys in CDR, user / system exceptions, oneway, ABI 0.3 | done (rustorb#290) |
| Ruby gem, .NET package | done (rustorb#291, rustorb#292) |
| Interop across processes: Ruby and .NET RTCs with OpenRTM-aist (C++) and OpenRTM-aist-Python RTCs, rtshell | done (rustorb#293, [`interop/`](#interop)) |

Builds with the released OpenRTM-aist (2.0.2, and 2.1.0, the current
openrtm.org packages) and with its current master. CMake tells them apart by
a feature test (whether `OutPortBase::init` is virtual), since master also
calls itself 2.1.0. Two features of the releases themselves do not work, and
the tests leave them out there: big endian data port connections (an
OutPort's push connector sends little endian whatever the profile says) and
pull over `shared_memory` (servants stay active and the ORB's shutdown waits
for ever). The releases also need the manager's CORBA servant
(`manager.corba_servant: NO` makes `Manager::shutdown` fail). librtmc fills
in a missing `type_name` (the `implementation_id`) and `category`
(`Generic`): 2.1.0 recurses until the stack overflows on an empty one. The
Release workflow ([`release.yml`](.github/workflows/release.yml)) builds
librtmc for the openrtm.org packages on Ubuntu 22.04 / 24.04 (tested) and
Windows (Visual Studio 2022, x64).

Tested with OpenRTM-aist master (a40758c) on omniORB 4.3 (CI, Ubuntu 24.04) and,
locally (and in the interop CI), on rustorb (the `-DCORBA=rustorb` build of
[rustorb/OpenRTM-aist](https://github.com/rustorb/OpenRTM-aist)): the same
source and the same tests. The rustorb build needs rustorb 0.9.0 or later
(the classic C++ mapping; pull connectors also need its fix of `Any <<= char*`).
The tests build a C++ peer from `tests/idl/RtmcTest.idl` with the ORB's IDL
compiler (`omniidl`, or `rustorb-idl` from `pip install rustorb-idl`).

## Building

Install OpenRTM-aist 2.x first (packages, or `ci/build-openrtm.sh <commit> <prefix>`
to build it from source on omniORB), then:

```sh
cmake -B build -DOpenRTM_DIR=<prefix>/lib/cmake/openrtm-2.1
cmake --build build
ctest --test-dir build      # LD_LIBRARY_PATH=<prefix>/lib if it is not on the loader path
cmake --install build --prefix <where>
```

This builds `librtmc.so` (only the `rtmc_*` functions are exported), installs
`include/rtmc/rtmc.h` and a CMake package (`find_package(rtmc)`,
target `rtmc::rtmc`).

## Interop

[`interop/run.py`](interop/run.py) runs the examples of the Ruby gem
([openrtm-aist-ruby](https://github.com/rustorb/openrtm-aist-ruby)) and the
.NET package ([openrtm-aist-dotnet](https://github.com/rustorb/openrtm-aist-dotnet))
across processes with the same examples of OpenRTM-aist (C++) and
OpenRTM-aist-Python, in every pair of languages and both ways:
ConsoleIn / ConsoleOut and SeqOut / SeqIn (data ports), MyServiceProvider /
MyServiceConsumer (service port). Then rtshell (`rtls`, `rtcat`, `rtconf`
with a parameter change, `rtcon`, `rtact`, `rtdeact`, `rtdis`, `rtexit`)
drives Ruby and .NET ConsoleIn / ConsoleOut. The workflow
[`interop.yml`](.github/workflows/interop.yml) runs it with OpenRTM-aist
(under librtmc and the C++ RTCs) built on omniORB and on rustorb; it shows
how to build everything (OpenRTM-aist with `-DEXAMPLES_ENABLE=ON`, librtmc,
the gem, the .NET examples, and `interop/prepare-python.sh` for
OpenRTM-aist-Python and rtshell, which run on rustorb's Python mapping).

## The API in short

See [`include/rtmc/rtmc.h`](include/rtmc/rtmc.h) for the full list, and
[`examples/hello.c`](examples/hello.c) for this example as a file.

```c
#include <rtmc/rtmc.h>

static void *create(void *factory_user, rtmc_component *comp) { return comp; }
static int32_t on_initialize(void *user) {
  rtmc_component_bind_parameter(user, "gain", "1.0");
  return RTMC_RTC_OK;
}
static int32_t on_execute(void *user, int32_t ec_id) { return RTMC_RTC_OK; }

static const rtmc_component_vtable vt = {
  .size = sizeof(rtmc_component_vtable),
  .create = create, .on_initialize = on_initialize, .on_execute = on_execute,
};
static const char *const profile[] = {
  "implementation_id", "Hello", "type_name", "Hello", "max_instance", "1",
  "conf.default.gain", "1.0", NULL };

static void module_init(void *ctx, rtmc_manager *m) {
  rtmc_component *c;
  rtmc_manager_register_factory(m, profile, &vt, NULL);
  rtmc_manager_create_component(m, "Hello", &c);
}

int main(int argc, char **argv) {
  rtmc_manager *m;
  if (rtmc_manager_init(argc, (const char *const *)argv, 0, &m) != RTMC_OK) return 1;
  rtmc_manager_set_module_init(m, module_init, NULL);
  rtmc_manager_activate(m);
  rtmc_manager_run(m, 1);   /* until Ctrl-C or the manager is shut down */
  return 0;
}
```

- **Results**: every function returns an `rtmc_status`; `rtmc_last_error()` describes the last failure on the thread. Strings that `librtmc` returns are freed with `rtmc_free`.
- **Callbacks**: the vtable starts with its `size`, so entries added later read as `NULL` for older callers. A `NULL` lifecycle entry returns `RTC_OK` without calling out. `create` makes the language-side object; `destroy` is called once when the component goes away (after `on_finalize`).
- **Threads**: callbacks run on OpenRTM's threads (execution context, ORB upcalls), never on one the caller created (except `encode`, which runs inside `rtmc_outport_write`).
- **Factories**: `Manager::registerFactory` takes a plain function pointer, so `librtmc` has 256 factory slots, each with its own generated creation function.
- **Configuration**: parameters are bound as strings; the language side converts them. `on_config_update(user, name, value)` reports each new value.
- **Signals**: `RTMC_INIT_KEEP_HOST_SIGNALS` keeps the host's SIGINT handler (Ruby, .NET); the host then calls `rtmc_manager_terminate()`.
- **Data ports**: `rtmc_component_add_inport` / `rtmc_component_add_outport(comp, name, "IDL:RTC/TimedLong:1.0", &port)` add a type-erased port whose `dataport.data_type` is the given repository id. Data crosses as CDR bytes (no byte order octet, aligned from offset 0), which the language side converts with its own IDL types. `rtmc_outport_write(port, encode, ctx, &ok)` calls `encode(ctx, little_endian, sink)` once per byte order the connectors use (`serializer.cdr.endian`) and the sample goes to every connector; `rtmc_inport_read(port, connector_name, &data, &len, &little_endian, &read)` returns the next sample's bytes, valid until the next read. `rtmc_inport_is_new` / `is_empty` are those of `InPort<T>`. Connector types, push / pull and buffer policies are OpenRTM's; the in-process `direct` interface type, which needs the C++ type, is not offered.
- **Service ports**: `rtmc_component_add_corbaport(comp, "port", &port)` adds a `CorbaPort`. An interface is described once with `rtmc_interface_create(repo_id, base_ids, ops, n, little_endian, &iface)`: per operation its name, oneway, result TypeCode, parameters (name, mode, TypeCode) and user exception TypeCodes, each TypeCode as CDR (the language side's IDL compiler output already has them). `rtmc_corbaport_register_provider(port, "calc", "Calc", iface, dispatch, release, user)` serves the interface with a DSI servant: each request calls `dispatch(user, op_index, args, n, little_endian, reply)` on an ORB thread with the in / inout arguments as anys in CDR, and the callback answers with `rtmc_reply_set_result` / `_set_out` / `_set_user_exception` / `_set_system_exception`. `rtmc_corbaport_register_consumer(port, "calc", "Calc", iface, &consumer)` gives a consumer that `rtmc_consumer_invoke(consumer, op_index, args, n, little_endian, &call)` calls through DII; `rtmc_call_outcome` tells a reply from a user or system exception, and `rtmc_call_result` / `_out` / `_user_exception` / `_system_exception` give the values (free the call with `rtmc_call_free`). An any in CDR is its TypeCode followed by its value, aligned from offset 0; a user exception's value starts with its repository id. The C++ side never knows the types, so nothing depends on the ORB: `librtmc` makes a typed `CORBA::Any` from each TypeCode by appending a default value and reading it with OpenRTM's `CORBA_CdrMemoryStream`. Operations with object references are refused for now (`NO_IMPLEMENT` to callers, `RTMC_BAD_PARAMETER` to invoke).
- **ABI**: `rtmc_abi_version()` returns `(major << 16) | minor`. A binding accepts the library when the major matches `RTMC_ABI_MAJOR` and the minor is at least the one it was built with. Adding functions or vtable entries raises the minor; anything incompatible raises the major.

## License

LGPL-2.1-or-later, the same as OpenRTM-aist (see [LICENSE](LICENSE)).
