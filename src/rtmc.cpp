// librtmc: an ORB-independent C API over OpenRTM-aist (C++).
//
// Written only against OpenRTM-aist's public C++ API and the standard
// (classic) CORBA C++ mapping, with no ORB-specific branch, so it builds
// against an OpenRTM-aist on omniORB, TAO or rustorb alike.
//
// SPDX-License-Identifier: LGPL-2.1-or-later

#define RTMC_BUILDING 1
#include "rtmc/rtmc.h"

#include <rtm/ConfigurationListener.h>
#include <rtm/DataFlowComponentBase.h>
#include <rtm/Factory.h>
#include <rtm/Manager.h>
#include <rtm/version.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <list>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <signal.h>
#endif

namespace {

// ---------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------

thread_local std::string t_last_error;

rtmc_status fail(rtmc_status st, std::string msg) {
  t_last_error = std::move(msg);
  return st;
}

// Runs f() and turns a C++ or CORBA exception into a status.
template <class F>
rtmc_status guarded(const char* what, F&& f) {
  t_last_error.clear();
  try {
    return f();
  } catch (const CORBA::SystemException& e) {
    return fail(RTMC_CORBA_EXCEPTION,
                std::string(what) + ": CORBA system exception " + e._rep_id());
  } catch (const CORBA::Exception& e) {
    return fail(RTMC_CORBA_EXCEPTION,
                std::string(what) + ": CORBA exception " + e._rep_id());
  } catch (const std::exception& e) {
    return fail(RTMC_INTERNAL_ERROR, std::string(what) + ": " + e.what());
  } catch (...) {
    return fail(RTMC_INTERNAL_ERROR, std::string(what) + ": unknown exception");
  }
}

char* dup_string(const std::string& s) {
  char* p = static_cast<char*>(std::malloc(s.size() + 1));
  if (p != nullptr) { std::memcpy(p, s.c_str(), s.size() + 1); }
  return p;
}

rtmc_status out_string(const std::string& s, char** out) {
  *out = dup_string(s);
  if (*out == nullptr) { return fail(RTMC_NO_RESOURCE, "out of memory"); }
  return RTMC_OK;
}

RTC::ReturnCode_t to_return_code(int32_t rc) {
  switch (rc) {
    case RTMC_RTC_OK: return RTC::RTC_OK;
    case RTMC_RTC_BAD_PARAMETER: return RTC::BAD_PARAMETER;
    case RTMC_RTC_UNSUPPORTED: return RTC::UNSUPPORTED;
    case RTMC_RTC_OUT_OF_RESOURCES: return RTC::OUT_OF_RESOURCES;
    case RTMC_RTC_PRECONDITION_NOT_MET: return RTC::PRECONDITION_NOT_MET;
    default: return RTC::RTC_ERROR;
  }
}

rtmc_status from_return_code(RTC::ReturnCode_t rc, const char* what) {
  if (rc == RTC::RTC_OK) { return RTMC_OK; }
  return fail(RTMC_RTC_ERROR, std::string(what) + " returned ReturnCode_t " +
                                  std::to_string(static_cast<int>(rc)));
}

// Bound parameter strings are written by OpenRTM (on the execution context's
// thread or an ORB upcall thread) and read by rtmc_component_get_parameter
// from any thread. OpenRTM's conversion hook is a plain function pointer, so
// one process-wide lock guards all of them.
std::mutex g_param_mutex;

bool locked_string_to(std::string& var, const char* str) {
  if (str == nullptr) { return false; }
  std::lock_guard<std::mutex> lock(g_param_mutex);
  var = str;
  return true;
}

// ---------------------------------------------------------------------
// The component
// ---------------------------------------------------------------------

class Component;

class ParamListener : public RTC::ConfigurationParamListener {
 public:
  explicit ParamListener(Component* c) : m_comp(c) {}
  // OpenRTM passes (parameter name, new value).
  void operator()(const char* name, const char* value) override;

 private:
  Component* m_comp;
};

class Component : public RTC::DataFlowComponentBase {
 public:
  Component(RTC::Manager* m, const rtmc_component_vtable& vt)
      : RTC::DataFlowComponentBase(m), m_vt(vt) {}

  ~Component() override {
    if (m_vt.destroy != nullptr && m_user != nullptr) {
      void* u = m_user;
      m_user = nullptr;
      m_vt.destroy(u);
    }
  }

  void setUser(void* u) { m_user = u; }
  void* user() const { return m_user; }
  const rtmc_component_vtable& vtable() const { return m_vt; }

  RTC::ReturnCode_t onInitialize() override {
    if (m_user == nullptr) { return RTC::RTC_ERROR; }  // create failed
    return m_vt.on_initialize ? to_return_code(m_vt.on_initialize(m_user))
                              : RTC::RTC_OK;
  }
  RTC::ReturnCode_t onFinalize() override {
    if (m_user == nullptr) { return RTC::RTC_OK; }
    return m_vt.on_finalize ? to_return_code(m_vt.on_finalize(m_user))
                            : RTC::RTC_OK;
  }

#define RTMC_EC_CALLBACK(Cxx, field)                                   \
  RTC::ReturnCode_t Cxx(RTC::UniqueId ec_id) override {                \
    return m_vt.field ? to_return_code(m_vt.field(m_user, ec_id))      \
                      : RTC::RTC_OK;                                   \
  }
  RTMC_EC_CALLBACK(onStartup, on_startup)
  RTMC_EC_CALLBACK(onShutdown, on_shutdown)
  RTMC_EC_CALLBACK(onActivated, on_activated)
  RTMC_EC_CALLBACK(onDeactivated, on_deactivated)
  RTMC_EC_CALLBACK(onExecute, on_execute)
  RTMC_EC_CALLBACK(onAborting, on_aborting)
  RTMC_EC_CALLBACK(onError, on_error)
  RTMC_EC_CALLBACK(onReset, on_reset)
  RTMC_EC_CALLBACK(onStateUpdate, on_state_update)
  RTMC_EC_CALLBACK(onRateChanged, on_rate_changed)
#undef RTMC_EC_CALLBACK

  // rtclog is protected in RTObject_impl, hence these members.
  bool logEnabled(int level) const { return rtclog.isValid(level); }
  void log(int level, const char* msg) {
    if (!rtclog.isValid(level)) { return; }
    rtclog.lock();
    rtclog.write(level, msg);
    rtclog.unlock();
  }

  rtmc_status bindStringParameter(const char* name, const char* def) {
    std::lock_guard<std::mutex> guard(m_bindMutex);
    if (m_params.count(name) != 0) {
      return fail(RTMC_BAD_PARAMETER,
                  std::string("parameter already bound: ") + name);
    }
    if (!m_listenerAdded && m_vt.on_config_update != nullptr) {
      addConfigurationParamListener(
          RTC::ConfigurationParamListenerType::ON_UPDATE_CONFIG_PARAM,
          new ParamListener(this), true);
      m_listenerAdded = true;
    }
    m_values.emplace_back();
    std::string& var = m_values.back();
    if (!bindParameter(name, var, def, &locked_string_to)) {
      m_values.pop_back();
      return fail(RTMC_BAD_PARAMETER,
                  std::string("cannot bind parameter: ") + name);
    }
    m_params.emplace(name, &var);
    return RTMC_OK;
  }

  rtmc_status getParameter(const char* name, char** out) {
    const std::string* var = nullptr;
    {
      std::lock_guard<std::mutex> guard(m_bindMutex);
      auto it = m_params.find(name);
      if (it == m_params.end()) {
        return fail(RTMC_NOT_FOUND, std::string("parameter not bound: ") + name);
      }
      var = it->second;
    }
    std::string copy;
    {
      std::lock_guard<std::mutex> lock(g_param_mutex);
      copy = *var;
    }
    return out_string(copy, out);
  }

  // Every parameter of this component is bound through librtmc. Called
  // inside bindParameter too (m_bindMutex held), so it takes no lock.
  void notifyParam(const char* name, const char* value) {
    if (m_vt.on_config_update == nullptr) { return; }
    m_vt.on_config_update(m_user, name, value != nullptr ? value : "");
  }

 private:
  rtmc_component_vtable m_vt;
  void* m_user{nullptr};
  std::mutex m_bindMutex;
  std::list<std::string> m_values;  // stable addresses for bindParameter
  std::map<std::string, std::string*> m_params;
  bool m_listenerAdded{false};
};

void ParamListener::operator()(const char* name, const char* value) {
  m_comp->notifyParam(name, value);
}

Component* comp_of(rtmc_component* c) { return reinterpret_cast<Component*>(c); }
rtmc_component* handle_of(Component* c) { return reinterpret_cast<rtmc_component*>(c); }

// ---------------------------------------------------------------------
// Factory slots
//
// Manager::registerFactory takes a plain `RTObject_impl* (*)(Manager*)`
// without user data, so each registration takes one slot, and each slot has
// its own generated creation function that knows its index.
// ---------------------------------------------------------------------

constexpr std::size_t kSlots = 256;

struct Slot {
  bool used{false};
  rtmc_component_vtable vt{};
  void* factory_user{nullptr};
};

std::mutex g_slot_mutex;
std::array<Slot, kSlots> g_slots;

RTC::RTObject_impl* create_in(std::size_t index, RTC::Manager* m) {
  Slot slot;
  {
    std::lock_guard<std::mutex> lock(g_slot_mutex);
    slot = g_slots[index];
  }
  if (!slot.used || slot.vt.create == nullptr) { return nullptr; }
  auto* comp = new Component(m, slot.vt);
  // When create returns NULL the component cannot simply be deleted (its
  // constructor has activated CORBA objects already); its onInitialize
  // fails instead, and Manager::createComponent finalizes it as usual.
  comp->setUser(slot.vt.create(slot.factory_user, handle_of(comp)));
  return comp;
}

template <std::size_t I>
RTC::RTObject_impl* create_slot(RTC::Manager* m) {
  return create_in(I, m);
}

template <std::size_t... I>
constexpr std::array<RTC::RtcNewFunc, sizeof...(I)> make_slot_functions(
    std::index_sequence<I...>) {
  return {{&create_slot<I>...}};
}

const std::array<RTC::RtcNewFunc, kSlots> g_slot_functions =
    make_slot_functions(std::make_index_sequence<kSlots>{});

void delete_component(RTC::RTObject_impl* rtc) { RTC::Delete<Component>(rtc); }

// ---------------------------------------------------------------------
// Manager
// ---------------------------------------------------------------------

RTC::Manager* g_manager = nullptr;
std::mutex g_manager_mutex;
rtmc_module_init_fn g_module_init = nullptr;
void* g_module_init_ctx = nullptr;

void module_init_trampoline(RTC::Manager* m) {
  if (g_module_init != nullptr) {
    g_module_init(g_module_init_ctx, reinterpret_cast<rtmc_manager*>(m));
  }
}

RTC::Manager* mgr_of(rtmc_manager* m) {
  auto* p = reinterpret_cast<RTC::Manager*>(m);
  return (p != nullptr && p == g_manager) ? p : nullptr;
}

#define RTMC_REQUIRE_MANAGER(mgr, m)                                   \
  RTC::Manager* mgr = mgr_of(m);                                       \
  if (mgr == nullptr) {                                                \
    return fail(RTMC_BAD_STATE, "manager is not initialised (or the handle is stale)"); \
  }

#define RTMC_REQUIRE(cond, msg) \
  if (!(cond)) { return fail(RTMC_BAD_PARAMETER, msg); }

}  // namespace

// =====================================================================
// C ABI
// =====================================================================

extern "C" {

uint32_t rtmc_abi_version(void) {
  return (static_cast<uint32_t>(RTMC_ABI_MAJOR) << 16) |
         static_cast<uint32_t>(RTMC_ABI_MINOR);
}

const char* rtmc_openrtm_version(void) { return RTM_VERSION; }

const char* rtmc_orb_name(void) {
#if defined(ORB_IS_OMNIORB)
  return "omniORB";
#elif defined(ORB_IS_TAO)
  return "TAO";
#elif defined(ORB_IS_RUSTORB)
  return "rustorb";
#elif defined(ORB_IS_RTORB)
  return "RtORB";
#elif defined(ORB_IS_ORBEXPRESS)
  return "ORBexpress";
#else
  return "unknown";
#endif
}

const char* rtmc_last_error(void) { return t_last_error.c_str(); }

void rtmc_free(void* p) { std::free(p); }

// ---- manager ---------------------------------------------------------

rtmc_status rtmc_manager_init(int argc, const char* const* argv,
                              uint32_t flags, rtmc_manager** out) {
  return guarded("rtmc_manager_init", [&]() -> rtmc_status {
    RTMC_REQUIRE(out != nullptr, "out is NULL");
    RTMC_REQUIRE(argc >= 0 && (argc == 0 || argv != nullptr), "bad argc/argv");
    std::lock_guard<std::mutex> lock(g_manager_mutex);
    if (g_manager == nullptr) {
      // OpenRTM may keep argv's strings: keep our copy for the process.
      static std::vector<std::string> args;
      static std::vector<char*> ptrs;
      args.assign(argv, argv + argc);
      if (args.empty()) { args.emplace_back("rtmc"); }
      ptrs.clear();
      for (auto& a : args) { ptrs.push_back(&a[0]); }
      ptrs.push_back(nullptr);

#if defined(_WIN32)
      void (*host)(int) = nullptr;
      if ((flags & RTMC_INIT_KEEP_HOST_SIGNALS) != 0) {
        host = std::signal(SIGINT, SIG_DFL);
        std::signal(SIGINT, host);
      }
#else
      struct sigaction host {};
      if ((flags & RTMC_INIT_KEEP_HOST_SIGNALS) != 0) {
        sigaction(SIGINT, nullptr, &host);
      }
#endif
      g_manager = RTC::Manager::init(static_cast<int>(args.size()), ptrs.data());
      if ((flags & RTMC_INIT_KEEP_HOST_SIGNALS) != 0) {
#if defined(_WIN32)
        std::signal(SIGINT, host);
#else
        sigaction(SIGINT, &host, nullptr);
#endif
      }
      if (g_manager == nullptr) {
        return fail(RTMC_RTC_ERROR, "Manager::init failed");
      }
    }
    *out = reinterpret_cast<rtmc_manager*>(g_manager);
    return RTMC_OK;
  });
}

rtmc_manager* rtmc_manager_instance(void) {
  std::lock_guard<std::mutex> lock(g_manager_mutex);
  return reinterpret_cast<rtmc_manager*>(g_manager);
}

rtmc_status rtmc_manager_set_module_init(rtmc_manager* m,
                                         rtmc_module_init_fn fn, void* ctx) {
  return guarded("rtmc_manager_set_module_init", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    g_module_init = fn;
    g_module_init_ctx = ctx;
    mgr->setModuleInitProc(fn != nullptr ? &module_init_trampoline : nullptr);
    return RTMC_OK;
  });
}

rtmc_status rtmc_manager_activate(rtmc_manager* m) {
  return guarded("rtmc_manager_activate", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    if (!mgr->activateManager()) {
      return fail(RTMC_RTC_ERROR, "Manager::activateManager failed");
    }
    return RTMC_OK;
  });
}

rtmc_status rtmc_manager_run(rtmc_manager* m, int block) {
  return guarded("rtmc_manager_run", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    mgr->runManager(true);
    if (block != 0) { return rtmc_manager_join(m); }
    return RTMC_OK;
  });
}

void rtmc_manager_terminate(void) { RTC::Manager::terminate(); }

rtmc_status rtmc_manager_join(rtmc_manager* m) {
  return guarded("rtmc_manager_join", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    mgr->join();  // deletes the manager
    std::lock_guard<std::mutex> lock(g_manager_mutex);
    g_manager = nullptr;
    return RTMC_OK;
  });
}

rtmc_status rtmc_manager_get_config(rtmc_manager* m, const char* key,
                                    char** out) {
  return guarded("rtmc_manager_get_config", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    RTMC_REQUIRE(key != nullptr && out != nullptr, "key or out is NULL");
    return out_string(mgr->getConfig().getProperty(key), out);
  });
}

rtmc_status rtmc_manager_register_factory(rtmc_manager* m,
                                          const char* const* profile,
                                          const rtmc_component_vtable* vt,
                                          void* factory_user) {
  return guarded("rtmc_manager_register_factory", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    RTMC_REQUIRE(profile != nullptr, "profile is NULL");
    RTMC_REQUIRE(vt != nullptr && vt->size >= offsetof(rtmc_component_vtable, destroy),
                 "vtable is NULL or too small");
    RTMC_REQUIRE(vt->create != nullptr, "vtable.create is NULL");

    coil::Properties prof;
    for (const char* const* p = profile; *p != nullptr; p += 2) {
      RTMC_REQUIRE(p[1] != nullptr, "profile has a key without a value");
      prof.setProperty(p[0], p[1]);
    }
    RTMC_REQUIRE(!prof.getProperty("implementation_id").empty(),
                 "profile has no implementation_id");

    rtmc_component_vtable copy{};
    std::memcpy(&copy, vt,
                std::min<std::size_t>(vt->size, sizeof(rtmc_component_vtable)));
    copy.size = sizeof(rtmc_component_vtable);

    std::size_t index = kSlots;
    {
      std::lock_guard<std::mutex> lock(g_slot_mutex);
      for (std::size_t i = 0; i < kSlots; ++i) {
        if (!g_slots[i].used) {
          index = i;
          g_slots[i].used = true;
          g_slots[i].vt = copy;
          g_slots[i].factory_user = factory_user;
          break;
        }
      }
    }
    if (index == kSlots) {
      return fail(RTMC_NO_RESOURCE, "all " + std::to_string(kSlots) +
                                        " factory slots are used");
    }
    if (!mgr->registerFactory(prof, g_slot_functions[index], &delete_component)) {
      std::lock_guard<std::mutex> lock(g_slot_mutex);
      g_slots[index] = Slot{};
      return fail(RTMC_RTC_ERROR,
                  "Manager::registerFactory failed (implementation_id " +
                      prof.getProperty("implementation_id") +
                      " already registered?)");
    }
    return RTMC_OK;
  });
}

uint32_t rtmc_manager_free_factory_slots(void) {
  std::lock_guard<std::mutex> lock(g_slot_mutex);
  return static_cast<uint32_t>(std::count_if(
      g_slots.begin(), g_slots.end(), [](const Slot& s) { return !s.used; }));
}

rtmc_status rtmc_manager_create_component(rtmc_manager* m,
                                          const char* comp_args,
                                          rtmc_component** out) {
  return guarded("rtmc_manager_create_component", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    RTMC_REQUIRE(comp_args != nullptr && out != nullptr,
                 "comp_args or out is NULL");
    *out = nullptr;
    RTC::RTObject_impl* rtc = mgr->createComponent(comp_args);
    if (rtc == nullptr) {
      return fail(RTMC_RTC_ERROR,
                  std::string("Manager::createComponent failed: ") + comp_args);
    }
    *out = handle_of(dynamic_cast<Component*>(rtc));
    return RTMC_OK;
  });
}

rtmc_status rtmc_manager_delete_component(rtmc_manager* m,
                                          const char* instance_name) {
  return guarded("rtmc_manager_delete_component", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    RTMC_REQUIRE(instance_name != nullptr, "instance_name is NULL");
    RTC::RTObject_impl* rtc = mgr->getComponent(instance_name);
    if (rtc == nullptr) {
      return fail(RTMC_NOT_FOUND,
                  std::string("no component named ") + instance_name);
    }
    // Manager::deleteComponent only removes an already finalized one;
    // exit() finalizes and then lets the manager delete it.
    return from_return_code(rtc->exit(), "RTObject::exit");
  });
}

rtmc_status rtmc_manager_get_component(rtmc_manager* m,
                                       const char* instance_name,
                                       rtmc_component** out) {
  return guarded("rtmc_manager_get_component", [&]() -> rtmc_status {
    RTMC_REQUIRE_MANAGER(mgr, m);
    RTMC_REQUIRE(instance_name != nullptr && out != nullptr,
                 "instance_name or out is NULL");
    auto* comp = dynamic_cast<Component*>(mgr->getComponent(instance_name));
    *out = handle_of(comp);
    if (comp == nullptr) {
      return fail(RTMC_NOT_FOUND,
                  std::string("no librtmc component named ") + instance_name);
    }
    return RTMC_OK;
  });
}

// ---- component -------------------------------------------------------

#define RTMC_REQUIRE_COMPONENT(c) \
  RTMC_REQUIRE((c) != nullptr, "component is NULL")

void* rtmc_component_user(rtmc_component* c) {
  return c != nullptr ? comp_of(c)->user() : nullptr;
}

rtmc_status rtmc_component_instance_name(rtmc_component* c, char** out) {
  return guarded("rtmc_component_instance_name", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(out != nullptr, "out is NULL");
    return out_string(comp_of(c)->getInstanceName(), out);
  });
}

rtmc_status rtmc_component_ior(rtmc_component* c, char** out) {
  return guarded("rtmc_component_ior", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(out != nullptr, "out is NULL");
    RTC::Manager& mgr = RTC::Manager::instance();
    CORBA::String_var ior = mgr.theORB()->object_to_string(comp_of(c)->getObjRef());
    return out_string(static_cast<const char*>(ior), out);
  });
}

rtmc_status rtmc_component_exit(rtmc_component* c) {
  return guarded("rtmc_component_exit", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    return from_return_code(comp_of(c)->exit(), "RTObject::exit");
  });
}

namespace {
rtmc_status with_context(rtmc_component* c, int32_t ec_id,
                         RTC::ExecutionContext_var& ec) {
  ec = comp_of(c)->getExecutionContext(ec_id);
  if (CORBA::is_nil(ec)) {
    return fail(RTMC_NOT_FOUND,
                "no execution context with id " + std::to_string(ec_id));
  }
  return RTMC_OK;
}
}  // namespace

rtmc_status rtmc_component_activate(rtmc_component* c, int32_t ec_id) {
  return guarded("rtmc_component_activate", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTC::ExecutionContext_var ec;
    if (rtmc_status st = with_context(c, ec_id, ec)) { return st; }
    return from_return_code(ec->activate_component(comp_of(c)->getObjRef()),
                            "ExecutionContext::activate_component");
  });
}

rtmc_status rtmc_component_deactivate(rtmc_component* c, int32_t ec_id) {
  return guarded("rtmc_component_deactivate", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTC::ExecutionContext_var ec;
    if (rtmc_status st = with_context(c, ec_id, ec)) { return st; }
    return from_return_code(ec->deactivate_component(comp_of(c)->getObjRef()),
                            "ExecutionContext::deactivate_component");
  });
}

rtmc_status rtmc_component_state(rtmc_component* c, int32_t ec_id,
                                 int32_t* out) {
  return guarded("rtmc_component_state", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(out != nullptr, "out is NULL");
    RTC::ExecutionContext_var ec;
    if (rtmc_status st = with_context(c, ec_id, ec)) { return st; }
    *out = static_cast<int32_t>(
        ec->get_component_state(comp_of(c)->getObjRef()));
    return RTMC_OK;
  });
}

rtmc_status rtmc_component_get_rate(rtmc_component* c, int32_t ec_id,
                                    double* out_hz) {
  return guarded("rtmc_component_get_rate", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(out_hz != nullptr, "out_hz is NULL");
    RTC::ExecutionContext_var ec;
    if (rtmc_status st = with_context(c, ec_id, ec)) { return st; }
    *out_hz = ec->get_rate();
    return RTMC_OK;
  });
}

rtmc_status rtmc_component_set_rate(rtmc_component* c, int32_t ec_id,
                                    double hz) {
  return guarded("rtmc_component_set_rate", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTC::ExecutionContext_var ec;
    if (rtmc_status st = with_context(c, ec_id, ec)) { return st; }
    return from_return_code(ec->set_rate(hz), "ExecutionContext::set_rate");
  });
}

rtmc_status rtmc_component_log(rtmc_component* c, int32_t level,
                               const char* message) {
  return guarded("rtmc_component_log", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(message != nullptr, "message is NULL");
    RTMC_REQUIRE(level >= RTMC_LOG_FATAL && level <= RTMC_LOG_PARANOID,
                 "bad log level");
    comp_of(c)->log(level, message);
    return RTMC_OK;
  });
}

int rtmc_component_log_enabled(rtmc_component* c, int32_t level) {
  if (c == nullptr || level < RTMC_LOG_FATAL || level > RTMC_LOG_PARANOID) {
    return 0;
  }
  return comp_of(c)->logEnabled(level) ? 1 : 0;
}

rtmc_status rtmc_component_bind_parameter(rtmc_component* c, const char* name,
                                          const char* default_value) {
  return guarded("rtmc_component_bind_parameter", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(name != nullptr && default_value != nullptr,
                 "name or default_value is NULL");
    return comp_of(c)->bindStringParameter(name, default_value);
  });
}

rtmc_status rtmc_component_get_parameter(rtmc_component* c, const char* name,
                                         char** out) {
  return guarded("rtmc_component_get_parameter", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(name != nullptr && out != nullptr, "name or out is NULL");
    return comp_of(c)->getParameter(name, out);
  });
}

rtmc_status rtmc_component_activate_config_set(rtmc_component* c,
                                               const char* set_id) {
  return guarded("rtmc_component_activate_config_set", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(set_id != nullptr, "set_id is NULL");
    if (!comp_of(c)->getConfigService().activateConfigurationSet(set_id)) {
      return fail(RTMC_NOT_FOUND,
                  std::string("no configuration set ") + set_id);
    }
    return RTMC_OK;
  });
}

}  // extern "C"
