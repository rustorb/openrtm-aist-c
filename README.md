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
| Service ports (DSI / DII bridge) | next (rustorb#290) |

Tested with OpenRTM-aist 2.1.0 (a40758c) on omniORB 4.3 (CI, Ubuntu 24.04) and,
locally, on rustorb (the `-DCORBA=rustorb` build of
[rustorb/OpenRTM-aist](https://github.com/rustorb/OpenRTM-aist)): the same
source and the same tests. Pull connectors on rustorb need rustorb after
0.8.2 (rustorb's classic C++ `Any` took ownership of an inserted `char*`).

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
- **ABI**: `rtmc_abi_version()` returns `(major << 16) | minor`. A binding accepts the library when the major matches `RTMC_ABI_MAJOR` and the minor is at least the one it was built with. Adding functions or vtable entries raises the minor; anything incompatible raises the major.

## License

LGPL-2.1-or-later, the same as OpenRTM-aist (see [LICENSE](LICENSE)).
