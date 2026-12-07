// librtmc: an ORB-independent C API over OpenRTM-aist (C++).
//
// Written only against OpenRTM-aist's public C++ API and the standard
// (classic) CORBA C++ mapping, with no ORB-specific branch, so it builds
// against an OpenRTM-aist on omniORB, TAO or rustorb alike.
//
// SPDX-License-Identifier: LGPL-2.1-or-later

#define RTMC_BUILDING 1
#include "rtmc/rtmc.h"
#include "typecode_default.h"

#include <coil/stringutil.h>
#include <rtm/ByteDataStreamBase.h>
#include <rtm/CdrBufferBase.h>
#include <rtm/CORBA_CdrMemoryStream.h>
#include <rtm/ConfigurationListener.h>
#include <rtm/CorbaConsumer.h>
#include <rtm/CorbaPort.h>
#include <rtm/DataFlowComponentBase.h>
#include <rtm/Factory.h>
#include <rtm/InPortBase.h>
#include <rtm/InPortConnector.h>
#include <rtm/InPortConsumer.h>
#include <rtm/InPortProvider.h>
#include <rtm/Manager.h>
#include <rtm/OutPortBase.h>
#include <rtm/OutPortConnector.h>
#include <rtm/OutPortConsumer.h>
#include <rtm/OutPortProvider.h>
#include <rtm/version.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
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
// Data ports
//
// InPort<T> / OutPort<T> are the only parts of OpenRTM's data ports that
// know the data type; the connectors move ByteDataStreamBase bytes. These
// two classes stand in for them with CDR bytes that the language side
// encodes and decodes (docs/openrtm-ruby-dotnet.md in rustorb).
// ---------------------------------------------------------------------

// CDR bytes as OpenRTM's connectors read and write them.
class RawCdrStream : public RTC::ByteDataStreamBase {
 public:
  void writeData(const unsigned char* buffer, unsigned long length) override {
    m_buf.assign(buffer, buffer + length);
  }
  void readData(unsigned char* buffer, unsigned long length) const override {
    std::memcpy(buffer, m_buf.data(),
                std::min<std::size_t>(length, m_buf.size()));
  }
  unsigned long getDataLength() const override {
    return static_cast<unsigned long>(m_buf.size());
  }
  void isLittleEndian(bool little_endian) override { m_little = little_endian; }

  bool little() const { return m_little; }
  std::vector<unsigned char>& bytes() { return m_buf; }

 private:
  std::vector<unsigned char> m_buf;
  bool m_little{true};
};

// The "direct" interface type hands typed values between InPort<T> and
// OutPort<T> of one process, which a type-erased port cannot do: it is
// taken out of the interface types the port offers (the provider_types /
// consumer_types port properties, which OpenRTM already honours).
void without_direct(coil::Properties& prop, const char* key,
                    const coil::vstring& available) {
  std::string current = prop.getProperty(key);
  coil::vstring types;
  if (current.empty() || coil::normalize(current) == "all") {
    types = available;
  } else {
    types = coil::split(current, ",", true);
  }
  std::string joined;
  for (auto& t : types) {
    std::string name = coil::eraseBothEndsBlank(t);
    if (coil::normalize(name) == "direct" || name.empty()) { continue; }
    if (!joined.empty()) { joined += ","; }
    joined += name;
  }
  prop.setProperty(key, joined);
}

class CdrInPort : public RTC::InPortBase {
 public:
  CdrInPort(const char* name, const char* data_type)
      : RTC::InPortBase(name, data_type) {
    addProperty("dataport.marshaling_types", "cdr");
  }

  void init(coil::Properties& prop) override {
    without_direct(prop, "provider_types",
                   RTC::InPortProviderFactory::instance().getIdentifiers());
    without_direct(prop, "consumer_types",
                   RTC::OutPortConsumerFactory::instance().getIdentifiers());
    RTC::InPortBase::init(prop);
  }

  // InPortBase::read: the value lives on the language side, so reading is
  // done by readBytes.
  bool read(std::string /*name*/) override { return false; }

  uint32_t connectorCount() {
    std::lock_guard<std::mutex> guard(m_connectorsMutex);
    return static_cast<uint32_t>(m_connectors.size());
  }

  bool isNew() {
    std::lock_guard<std::mutex> guard(m_connectorsMutex);
    if (m_connectors.empty()) { return false; }
    RTC::CdrBufferBase* buf = m_connectors[0]->getBuffer();
    return buf != nullptr && buf->readable() > 0;
  }

  bool isEmpty() {
    std::lock_guard<std::mutex> guard(m_connectorsMutex);
    if (m_connectors.empty()) { return true; }
    RTC::CdrBufferBase* buf = m_connectors[0]->getBuffer();
    return buf == nullptr || buf->readable() == 0;
  }

  rtmc_status readBytes(const char* connector_name, const uint8_t** data,
                        size_t* len, int* little_endian, int* out_read) {
    *out_read = 0;
    if (data != nullptr) { *data = nullptr; }
    if (len != nullptr) { *len = 0; }
    if (little_endian != nullptr) { *little_endian = 1; }

    std::lock_guard<std::mutex> guard(m_connectorsMutex);
    if (m_connectors.empty()) { return RTMC_OK; }
    RTC::InPortConnector* connector = nullptr;
    if (connector_name == nullptr || connector_name[0] == '\0') {
      connector = m_connectors[0];
    } else {
      for (auto* con : m_connectors) {
        if (std::strcmp(con->name(), connector_name) == 0) { connector = con; }
      }
      if (connector == nullptr) {
        return fail(RTMC_NOT_FOUND,
                    std::string("no connector named ") + connector_name);
      }
    }
    m_sample.isLittleEndian(connector->isLittleEndian());
    RTC::DataPortStatus ret = connector->read(&m_sample);
    if (ret != RTC::DataPortStatus::PORT_OK) { return RTMC_OK; }
    *out_read = 1;
    if (data != nullptr) { *data = m_sample.bytes().data(); }
    if (len != nullptr) { *len = m_sample.bytes().size(); }
    if (little_endian != nullptr) {
      *little_endian = connector->isLittleEndian() ? 1 : 0;
    }
    return RTMC_OK;
  }

 private:
  RawCdrStream m_sample;  // the bytes of the last read
};

}  // namespace

struct rtmc_sink {
  std::vector<unsigned char>* bytes;
};

namespace {

class CdrOutPort : public RTC::OutPortBase {
 public:
  CdrOutPort(const char* name, const char* data_type)
      : RTC::OutPortBase(name, data_type) {
    addProperty("dataport.marshaling_types", "cdr");
  }

  // Takes "direct" out of the interface types in prop (the properties
  // OutPortBase::init gets).
  static void withoutDirect(coil::Properties& prop) {
    without_direct(prop, "provider_types",
                   RTC::OutPortProviderFactory::instance().getIdentifiers());
    without_direct(prop, "consumer_types",
                   RTC::InPortConsumerFactory::instance().getIdentifiers());
  }

#if defined(RTMC_OUTPORT_INIT_VIRTUAL)
  void init(coil::Properties& prop) override {
    withoutDirect(prop);
    RTC::OutPortBase::init(prop);
  }
#endif

  // OutPortBase::write(): there is no C++ value to write.
  bool write() override { return false; }

  uint32_t connectorCount() {
    std::lock_guard<std::mutex> guard(m_connectorsMutex);
    return static_cast<uint32_t>(m_connectors.size());
  }

  rtmc_status writeEncoded(rtmc_encode_fn encode, void* ctx, bool& all_ok) {
    all_ok = true;
    std::vector<std::string> lost;
    {
      std::lock_guard<std::mutex> guard(m_connectorsMutex);
      if (m_connectors.empty()) {
        all_ok = false;
        return RTMC_OK;
      }
      // One encoding per byte order, shared by the connectors that use it.
      RawCdrStream streams[2];
      bool encoded[2] = {false, false};
      for (auto* connector : m_connectors) {
        const bool little = connector->isLittleEndian();
        RawCdrStream& s = streams[little ? 1 : 0];
        if (!encoded[little ? 1 : 0]) {
          s.bytes().clear();
          s.isLittleEndian(little);
          rtmc_sink sink{&s.bytes()};
          if (encode(ctx, little ? 1 : 0, &sink) != 0) {
            all_ok = false;
            return fail(RTMC_BAD_PARAMETER, "the encode callback failed");
          }
          encoded[little ? 1 : 0] = true;
        }
        RTC::DataPortStatus ret = connector->write(&s);
        if (ret == RTC::DataPortStatus::PORT_OK) { continue; }
        all_ok = false;
        if (ret == RTC::DataPortStatus::CONNECTION_LOST) {
          RTC_WARN(("connection_lost id: %s", connector->id()));
          lost.emplace_back(connector->id());
        }
      }
    }
    for (auto& id : lost) { disconnect(id.c_str()); }
    return RTMC_OK;
  }
};


// ---------------------------------------------------------------------
// Service ports
//
// A provided interface is a DSI servant and a required one is called
// through DII, both driven by an interface description whose types are
// CORBA::Any prototypes made from the language side's TypeCode CDR
// (docs/openrtm-ruby-dotnet.md in rustorb). Values cross as any CDR,
// read and written with OpenRTM's CORBA_CdrMemoryStream, so nothing here
// depends on the ORB.
// ---------------------------------------------------------------------

bool host_little_endian() {
  const uint16_t one = 1;
  unsigned char first;
  std::memcpy(&first, &one, 1);
  return first == 1;
}

bool stream_to_any(const uint8_t* data, std::size_t len, bool little,
                   CORBA::Any& out) {
  RTC::CORBA_CdrMemoryStream s;
  s.setEndian(little);
  s.writeCdrData(data, static_cast<unsigned long>(len));
  return s.deserializeCDR(out);
}

bool any_to_stream(const CORBA::Any& a, bool little, std::vector<uint8_t>& out) {
  RTC::CORBA_CdrMemoryStream s;
  s.setEndian(little);
  if (!s.serializeCDR(a)) { return false; }
  out.resize(s.getCdrDataLength());
  if (!out.empty()) {
    s.readCdrData(out.data(), static_cast<unsigned long>(out.size()));
  }
  return true;
}

// Whether the ORB's any CDR starts an exception's value with its repository
// id, as the value of an exception is marshaled in a reply (omniORB 4.3,
// rustorb), or leaves it out (omniORB 4.2). librtmc's any CDR always has
// it. Found by reading an exception with no members and its id, and
// writing it back.
bool orb_exception_value_has_id() {
  static const bool has_id = [] {
    const std::string id = "IDL:rtmc/Probe:1.0";
    std::vector<uint8_t> b;
    auto ulong = [&b](uint32_t v) {
      while (b.size() % 4 != 0) { b.push_back(0); }
      for (int i = 0; i < 4; ++i) { b.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    };
    auto str = [&](const std::string& v) {
      ulong(static_cast<uint32_t>(v.size() + 1));
      b.insert(b.end(), v.begin(), v.end());
      b.push_back(0);
    };
    // The TypeCode's encapsulation (aligned from its own start)...
    b.push_back(1);  // little endian
    str(id);
    str("Probe");
    ulong(0);  // no members
    std::vector<uint8_t> encap;
    encap.swap(b);
    // ...inside the TypeCode.
    ulong(rtmc::tc::tk_except);
    ulong(static_cast<uint32_t>(encap.size()));
    b.insert(b.end(), encap.begin(), encap.end());
    const std::size_t tc_len = b.size();
    str(id);
    CORBA::Any a;
    std::vector<uint8_t> back;
    try {
      if (!stream_to_any(b.data(), b.size(), true, a) ||
          !any_to_stream(a, true, back)) {
        return true;
      }
    } catch (...) {
      return true;
    }
    return back.size() != tc_len;
  }();
  return has_id;
}

bool any_from_cdr(const uint8_t* data, std::size_t len, bool little,
                  CORBA::Any& out) {
  if (!orb_exception_value_has_id()) {
    std::vector<uint8_t> fixed;
    bool changed = false;
    std::string error;
    if (!rtmc::tc::change_exception_id(data, len, little, rtmc::tc::IdChange::drop,
                                       fixed, changed, error)) {
      return false;
    }
    if (changed) { return stream_to_any(fixed.data(), fixed.size(), little, out); }
  }
  return stream_to_any(data, len, little, out);
}

bool any_to_cdr(const CORBA::Any& a, bool little, std::vector<uint8_t>& out) {
  if (!any_to_stream(a, little, out)) { return false; }
  if (!orb_exception_value_has_id()) {
    std::vector<uint8_t> fixed;
    bool changed = false;
    std::string error;
    if (!rtmc::tc::change_exception_id(out.data(), out.size(), little,
                                       rtmc::tc::IdChange::add, fixed, changed,
                                       error)) {
      return false;
    }
    if (changed) { out.swap(fixed); }
  }
  return true;
}

// A CORBA::Any of the type of a TypeCode in CDR (its value a default one).
rtmc_status typed_any(const rtmc_bytes& tc, bool little, const std::string& what,
                      CORBA::Any& out, rtmc::tc::Info& info) {
  if (tc.data == nullptr || tc.len == 0) {
    return fail(RTMC_BAD_PARAMETER, what + ": no TypeCode");
  }
  std::vector<uint8_t> buf(tc.data, tc.data + tc.len);
  std::string error;
  if (!rtmc::tc::append_default_value(tc.data, tc.len, little, buf, info,
                                      error)) {
    return fail(RTMC_BAD_PARAMETER, what + ": " + error);
  }
  if (!any_from_cdr(buf.data(), buf.size(), little, out)) {
    return fail(RTMC_BAD_PARAMETER,
                what + ": the ORB cannot read a value of this TypeCode");
  }
  return RTMC_OK;
}

struct OpParam {
  std::string name;
  CORBA::Flags flags;
  CORBA::Any proto;  // the type; its value is a default one
};

struct Operation {
  std::string name;
  bool oneway{false};
  bool is_void{true};
  bool has_objref{false};  // not supported yet
  CORBA::Any result;       // the type (tk_void too)
  std::vector<OpParam> params;
  std::vector<CORBA::Any> exceptions;
};

class Interface {
 public:
  void ref() { m_refs.fetch_add(1, std::memory_order_relaxed); }
  void unref() {
    if (m_refs.fetch_sub(1, std::memory_order_acq_rel) == 1) { delete this; }
  }

  bool isA(const char* id) const {
    if (id == nullptr) { return false; }
    if (repo_id == id || std::strcmp(id, "IDL:omg.org/CORBA/Object:1.0") == 0) {
      return true;
    }
    return std::find(bases.begin(), bases.end(), id) != bases.end();
  }

  const Operation* find(const char* name, uint32_t* index) const {
    auto it = by_name.find(name);
    if (it == by_name.end()) { return nullptr; }
    if (index != nullptr) { *index = it->second; }
    return &ops[it->second];
  }

  std::string repo_id;
  std::vector<std::string> bases;
  std::vector<Operation> ops;
  std::map<std::string, uint32_t> by_name;

 private:
  std::atomic<int> m_refs{1};
};

Interface* iface_of(rtmc_interface* i) { return reinterpret_cast<Interface*>(i); }

// Throws the standard system exception of that name or repository id.
[[noreturn]] void throw_system(std::string name, CORBA::ULong minor,
                               CORBA::CompletionStatus completed) {
  const std::string prefix = "IDL:omg.org/CORBA/";
  if (name.compare(0, prefix.size(), prefix) == 0) {
    name = name.substr(prefix.size());
    name = name.substr(0, name.find(':'));
  }
#define RTMC_SYSTEM_EXCEPTION(N) \
  if (name == #N) { throw CORBA::N(minor, completed); }
  RTMC_SYSTEM_EXCEPTION(UNKNOWN)
  RTMC_SYSTEM_EXCEPTION(BAD_PARAM)
  RTMC_SYSTEM_EXCEPTION(NO_MEMORY)
  RTMC_SYSTEM_EXCEPTION(IMP_LIMIT)
  RTMC_SYSTEM_EXCEPTION(COMM_FAILURE)
  RTMC_SYSTEM_EXCEPTION(INV_OBJREF)
  RTMC_SYSTEM_EXCEPTION(NO_PERMISSION)
  RTMC_SYSTEM_EXCEPTION(INTERNAL)
  RTMC_SYSTEM_EXCEPTION(MARSHAL)
  RTMC_SYSTEM_EXCEPTION(INITIALIZE)
  RTMC_SYSTEM_EXCEPTION(NO_IMPLEMENT)
  RTMC_SYSTEM_EXCEPTION(BAD_TYPECODE)
  RTMC_SYSTEM_EXCEPTION(BAD_OPERATION)
  RTMC_SYSTEM_EXCEPTION(NO_RESOURCES)
  RTMC_SYSTEM_EXCEPTION(NO_RESPONSE)
  RTMC_SYSTEM_EXCEPTION(PERSIST_STORE)
  RTMC_SYSTEM_EXCEPTION(BAD_INV_ORDER)
  RTMC_SYSTEM_EXCEPTION(TRANSIENT)
  RTMC_SYSTEM_EXCEPTION(FREE_MEM)
  RTMC_SYSTEM_EXCEPTION(INV_IDENT)
  RTMC_SYSTEM_EXCEPTION(INV_FLAG)
  RTMC_SYSTEM_EXCEPTION(INTF_REPOS)
  RTMC_SYSTEM_EXCEPTION(BAD_CONTEXT)
  RTMC_SYSTEM_EXCEPTION(OBJ_ADAPTER)
  RTMC_SYSTEM_EXCEPTION(DATA_CONVERSION)
  RTMC_SYSTEM_EXCEPTION(OBJECT_NOT_EXIST)
  RTMC_SYSTEM_EXCEPTION(TRANSACTION_REQUIRED)
  RTMC_SYSTEM_EXCEPTION(TRANSACTION_ROLLEDBACK)
  RTMC_SYSTEM_EXCEPTION(INVALID_TRANSACTION)
  RTMC_SYSTEM_EXCEPTION(INV_POLICY)
  RTMC_SYSTEM_EXCEPTION(CODESET_INCOMPATIBLE)
  RTMC_SYSTEM_EXCEPTION(REBIND)
  RTMC_SYSTEM_EXCEPTION(TIMEOUT)
  RTMC_SYSTEM_EXCEPTION(TRANSACTION_UNAVAILABLE)
  RTMC_SYSTEM_EXCEPTION(TRANSACTION_MODE)
  RTMC_SYSTEM_EXCEPTION(BAD_QOS)
#undef RTMC_SYSTEM_EXCEPTION
  throw CORBA::UNKNOWN(minor, completed);
}

CORBA::CompletionStatus to_completion(int32_t c) {
  switch (c) {
    case RTMC_COMPLETED_YES: return CORBA::COMPLETED_YES;
    case RTMC_COMPLETED_NO: return CORBA::COMPLETED_NO;
    default: return CORBA::COMPLETED_MAYBE;
  }
}

int32_t from_completion(CORBA::CompletionStatus c) {
  switch (c) {
    case CORBA::COMPLETED_YES: return RTMC_COMPLETED_YES;
    case CORBA::COMPLETED_NO: return RTMC_COMPLETED_NO;
    default: return RTMC_COMPLETED_MAYBE;
  }
}

}  // namespace

// What a provider's dispatch callback replies.
struct rtmc_reply {
  explicit rtmc_reply(const Operation& o)
      : op(o), has_out(o.params.size(), false), outs(o.params.size()) {}
  const Operation& op;
  bool has_result{false};
  CORBA::Any result;
  std::vector<bool> has_out;
  std::vector<CORBA::Any> outs;
  bool user_exception{false};
  CORBA::Any exception;
  bool system_exception{false};
  std::string system_name;
  CORBA::ULong minor{0};
  int32_t completed{RTMC_COMPLETED_MAYBE};
};

// The outcome of a consumer's call.
struct rtmc_call {
  int32_t outcome{RTMC_CALL_OK};
  bool has_result{false};
  std::vector<uint8_t> result;
  std::vector<bool> has_out;
  std::vector<std::vector<uint8_t>> outs;
  std::vector<uint8_t> exception;
  std::string system_id;
  uint32_t minor{0};
  int32_t completed{RTMC_COMPLETED_MAYBE};

  void setSystem(const CORBA::SystemException& e) {
    outcome = RTMC_CALL_SYSTEM_EXCEPTION;
    system_id = e._rep_id();
    minor = e.minor();
    completed = from_completion(e.completed());
  }
};

namespace {

// A provided interface: answers every operation of the description by
// calling the language side.
class BridgeServant : public virtual PortableServer::DynamicImplementation,
                      public virtual PortableServer::RefCountServantBase {
 public:
  BridgeServant(Interface* iface, rtmc_dispatch_fn dispatch,
                void (*release)(void*), void* user)
      : m_iface(iface), m_dispatch(dispatch), m_release(release),
        m_user(user) {
    m_iface->ref();
  }

  ~BridgeServant() override {
    if (m_release != nullptr) { m_release(m_user); }
    m_iface->unref();
  }

  char* _primary_interface(const PortableServer::ObjectId& /*oid*/,
                           PortableServer::POA_ptr /*poa*/) override {
    return CORBA::string_dup(m_iface->repo_id.c_str());
  }

  CORBA::Boolean _is_a(const char* id) override { return m_iface->isA(id); }

  void invoke(CORBA::ServerRequest_ptr request) override {
    const char* name = request->operation();
    uint32_t index = 0;
    const Operation* op = m_iface->find(name, &index);
    if (op == nullptr) {
      if (std::strcmp(name, "_is_a") == 0) { return isA(request); }
      if (std::strcmp(name, "_non_existent") == 0 ||
          std::strcmp(name, "_not_existent") == 0) {
        return nonExistent(request);
      }
      throw CORBA::BAD_OPERATION(0, CORBA::COMPLETED_NO);
    }
    if (op->has_objref) { throw CORBA::NO_IMPLEMENT(0, CORBA::COMPLETED_NO); }

    CORBA::ORB_ptr orb = RTC::Manager::instance().theORB();
    CORBA::NVList_ptr list = CORBA::NVList::_nil();
    orb->create_list(static_cast<CORBA::Long>(op->params.size()), list);
    for (const auto& p : op->params) {
      list->add_value(p.name.c_str(), p.proto, p.flags);
    }
    // The request takes the list, which stays valid until the reply.
    CORBA::NVList_ptr params = list;
    request->arguments(list);

    const bool little = host_little_endian();
    const std::size_t n = op->params.size();
    std::vector<std::vector<uint8_t>> bufs(n);
    std::vector<rtmc_bytes> args(n, rtmc_bytes{nullptr, 0});
    for (std::size_t i = 0; i < n; ++i) {
      if (op->params[i].flags == CORBA::ARG_OUT) { continue; }
      CORBA::NamedValue_ptr nv = params->item(static_cast<CORBA::ULong>(i));
      if (!any_to_cdr(*nv->value(), little, bufs[i])) {
        throw CORBA::MARSHAL(0, CORBA::COMPLETED_NO);
      }
      args[i] = rtmc_bytes{bufs[i].data(), bufs[i].size()};
    }

    rtmc_reply reply(*op);
    int32_t rc = m_dispatch(m_user, index, args.data(),
                            static_cast<uint32_t>(n), little ? 1 : 0, &reply);
    if (op->oneway) { return; }
    if (reply.system_exception) {
      throw_system(reply.system_name, reply.minor,
                   to_completion(reply.completed));
    }
    if (reply.user_exception) {
      request->set_exception(reply.exception);
      return;
    }
    if (rc != 0) { throw CORBA::UNKNOWN(0, CORBA::COMPLETED_MAYBE); }
    // A reply without a value it must have is the servant's mistake.
    if (!op->is_void && !reply.has_result) {
      throw CORBA::BAD_PARAM(0, CORBA::COMPLETED_YES);
    }
    for (std::size_t i = 0; i < n; ++i) {
      if (op->params[i].flags == CORBA::ARG_IN) { continue; }
      if (!reply.has_out[i]) { throw CORBA::BAD_PARAM(0, CORBA::COMPLETED_YES); }
      *params->item(static_cast<CORBA::ULong>(i))->value() = reply.outs[i];
    }
    if (!op->is_void) { request->set_result(reply.result); }
  }

 private:
  // Object's _is_a, when the ORB leaves it to the servant.
  void isA(CORBA::ServerRequest_ptr request) {
    CORBA::ORB_ptr orb = RTC::Manager::instance().theORB();
    CORBA::NVList_ptr list = CORBA::NVList::_nil();
    orb->create_list(1, list);
    CORBA::Any proto;
    proto <<= "";
    list->add_value("logical_type_id", proto, CORBA::ARG_IN);
    CORBA::NVList_ptr params = list;
    request->arguments(list);
    const char* id = nullptr;
    CORBA::Boolean yes = false;
    if (*params->item(0)->value() >>= id) { yes = m_iface->isA(id); }
    CORBA::Any result;
    result <<= CORBA::Any::from_boolean(yes);
    request->set_result(result);
  }

  void nonExistent(CORBA::ServerRequest_ptr request) {
    CORBA::ORB_ptr orb = RTC::Manager::instance().theORB();
    CORBA::NVList_ptr list = CORBA::NVList::_nil();
    orb->create_list(0, list);
    request->arguments(list);
    CORBA::Any result;
    result <<= CORBA::Any::from_boolean(false);
    request->set_result(result);
  }

  Interface* m_iface;
  rtmc_dispatch_fn m_dispatch;
  void (*m_release)(void*);
  void* m_user;
};

// A required interface: holds the provider's object that a connector
// gives it and calls it through DII.
class BridgeConsumer : public RTC::CorbaConsumerBase {
 public:
  explicit BridgeConsumer(Interface* iface) : m_iface(iface) { m_iface->ref(); }
  ~BridgeConsumer() override {
    releaseObject();
    m_iface->unref();
  }

  // Set and released by the CorbaPort on an ORB thread while the language
  // side may be calling: guarded.
  bool setObject(CORBA::Object_ptr obj) override {
    if (CORBA::is_nil(obj)) { return false; }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_objref = CORBA::Object::_duplicate(obj);
    return true;
  }
  CORBA::Object_ptr getObject() override {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_objref.in();
  }
  void releaseObject() override {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_objref = CORBA::Object::_nil();
  }

  CORBA::Object_ptr object() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return CORBA::Object::_duplicate(m_objref.in());
  }

  rtmc_status invoke(uint32_t index, const rtmc_bytes* args, uint32_t count,
                     bool little, rtmc_call** out) {
    if (index >= m_iface->ops.size()) {
      return fail(RTMC_BAD_PARAMETER,
                  "no operation " + std::to_string(index) + " in " +
                      m_iface->repo_id);
    }
    const Operation& op = m_iface->ops[index];
    if (op.has_objref) {
      return fail(RTMC_BAD_PARAMETER,
                  "operation " + op.name +
                      " has object references (not supported yet)");
    }
    if (count != op.params.size() || (count != 0 && args == nullptr)) {
      return fail(RTMC_BAD_PARAMETER,
                  "operation " + op.name + " takes " +
                      std::to_string(op.params.size()) + " arguments, not " +
                      std::to_string(count));
    }
    CORBA::Object_var obj = object();
    if (CORBA::is_nil(obj)) {
      return fail(RTMC_BAD_STATE, "the consumer is not connected");
    }

    CORBA::Request_var req = obj->_request(op.name.c_str());
    CORBA::NVList_ptr list = req->arguments();
    for (std::size_t i = 0; i < op.params.size(); ++i) {
      const OpParam& p = op.params[i];
      if (p.flags == CORBA::ARG_OUT) {
        list->add_value(p.name.c_str(), p.proto, p.flags);
        continue;
      }
      CORBA::Any value;
      if (args[i].data == nullptr ||
          !any_from_cdr(args[i].data, args[i].len, little, value)) {
        return fail(RTMC_BAD_PARAMETER, "argument " + std::to_string(i) +
                                            " (" + p.name + ") of " + op.name +
                                            " is not an any in CDR");
      }
      list->add_value(p.name.c_str(), value, p.flags);
    }
    CORBA::TypeCode_var result_type = op.result.type();
    req->set_return_type(result_type.in());
    for (const auto& e : op.exceptions) {
      CORBA::TypeCode_var tc = e.type();
      req->exceptions()->add(tc.in());
    }

    auto call = std::make_unique<rtmc_call>();
    bool raised = false;
    // ORBs report a DII call's exception in env() or throw it: both.
    try {
      if (op.oneway) {
        req->send_oneway();
      } else {
        req->invoke();
      }
    } catch (const CORBA::SystemException& e) {
      call->setSystem(e);
      raised = true;
    } catch (CORBA::UnknownUserException& e) {
      call->outcome = RTMC_CALL_USER_EXCEPTION;
      if (!any_to_cdr(e.exception(), little, call->exception)) {
        return fail(RTMC_CORBA_EXCEPTION, "cannot encode the user exception");
      }
      raised = true;
    }
    if (!raised) {
      CORBA::Exception* ex = req->env()->exception();
      if (ex != nullptr) {
        if (auto* sys = CORBA::SystemException::_downcast(ex)) {
          call->setSystem(*sys);
        } else if (auto* user = CORBA::UnknownUserException::_downcast(ex)) {
          call->outcome = RTMC_CALL_USER_EXCEPTION;
          if (!any_to_cdr(user->exception(), little, call->exception)) {
            return fail(RTMC_CORBA_EXCEPTION,
                        "cannot encode the user exception");
          }
        } else {
          call->outcome = RTMC_CALL_SYSTEM_EXCEPTION;
          call->system_id = "IDL:omg.org/CORBA/UNKNOWN:1.0";
        }
        raised = true;
      }
    }
    if (!raised && !op.oneway) {
      if (!op.is_void) {
        if (!any_to_cdr(req->return_value(), little, call->result)) {
          return fail(RTMC_CORBA_EXCEPTION, "cannot encode the result");
        }
        call->has_result = true;
      }
      call->has_out.assign(op.params.size(), false);
      call->outs.resize(op.params.size());
      for (std::size_t i = 0; i < op.params.size(); ++i) {
        if (op.params[i].flags == CORBA::ARG_IN) { continue; }
        CORBA::NamedValue_ptr nv = list->item(static_cast<CORBA::ULong>(i));
        if (!any_to_cdr(*nv->value(), little, call->outs[i])) {
          return fail(RTMC_CORBA_EXCEPTION, "cannot encode out argument " +
                                                std::to_string(i));
        }
        call->has_out[i] = true;
      }
    }
    *out = call.release();
    return RTMC_OK;
  }

 private:
  Interface* m_iface;
  std::mutex m_mutex;
};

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

// The stringified IOR ior with the repository id (type_id) repo_id, when
// its type_id is empty; false (and out unchanged) otherwise. An IOR is
// "IOR:" and the hex digits of a CDR encapsulation: the byte order octet,
// the type_id (string), then the profiles, which only need to stay 4-byte
// aligned (their own data are encapsulations).
bool ior_with_type_id(const char* ior, const std::string& repo_id,
                      std::string& out) {
  if (ior == nullptr || std::strncmp(ior, "IOR:", 4) != 0) { return false; }
  const char* hex = ior + 4;
  const std::size_t digits = std::strlen(hex);
  if (digits % 2 != 0) { return false; }
  std::vector<uint8_t> in(digits / 2);
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
  };
  for (std::size_t i = 0; i < in.size(); ++i) {
    const int hi = nibble(hex[2 * i]);
    const int lo = nibble(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) { return false; }
    in[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  if (in.size() < 8 || in[0] > 1) { return false; }
  const bool little = in[0] == 1;
  auto get_ulong = [&](std::size_t at) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      v |= static_cast<uint32_t>(in[at + i]) << (little ? 8 * i : 24 - 8 * i);
    }
    return v;
  };
  const uint32_t len = get_ulong(4);  // with the terminating NUL
  if (len > 1 || 8 + static_cast<std::size_t>(len) > in.size()) { return false; }
  const std::size_t rest = (8 + len + 3) & ~static_cast<std::size_t>(3);
  if (rest > in.size()) { return false; }

  std::vector<uint8_t> b(in.begin(), in.begin() + 4);  // byte order, padding
  const uint32_t n = static_cast<uint32_t>(repo_id.size() + 1);
  for (int i = 0; i < 4; ++i) {
    b.push_back(static_cast<uint8_t>(n >> (little ? 8 * i : 24 - 8 * i)));
  }
  b.insert(b.end(), repo_id.begin(), repo_id.end());
  b.push_back(0);
  while (b.size() % 4 != 0) { b.push_back(0); }
  b.insert(b.end(), in.begin() + static_cast<std::ptrdiff_t>(rest), in.end());

  static const char digit[] = "0123456789abcdef";
  out = "IOR:";
  out.reserve(4 + 2 * b.size());
  for (uint8_t v : b) {
    out.push_back(digit[v >> 4]);
    out.push_back(digit[v & 15]);
  }
  return true;
}

// A CorbaPort that knows its component (rtmc_corbaport).
class BridgePort : public RTC::CorbaPort {
 public:
  BridgePort(const char* name, Component* owner)
      : RTC::CorbaPort(name), m_owner(owner) {}
  Component* owner() const { return m_owner; }

  // A provider registered with CorbaPort::registerProvider, of the
  // interface with repository id repo_id.
  void addProvider(const std::string& type, const std::string& instance,
                   const std::string& repo_id) {
    m_providers.emplace_back("." + type + "." + instance, repo_id);
  }

 protected:
  // The references of the providers go into the connector profile with
  // their repository id. Some ORBs make the reference of a DSI servant
  // (which CorbaPort makes while the servant is active, then deactivates
  // it until the component is activated) with an empty type_id; a
  // consumer's _narrow then asks the provider (_is_a), which does not
  // answer while it is deactivated, and the connection fails.
  RTC::ReturnCode_t publishInterfaces(
      RTC::ConnectorProfile& connector_profile) override {
    RTC::ReturnCode_t rc = RTC::CorbaPort::publishInterfaces(connector_profile);
    if (rc != RTC::RTC_OK) { return rc; }
    SDOPackage::NVList& props = connector_profile.properties;
    for (CORBA::ULong i = 0; i < props.length(); ++i) {
      const std::string name(props[i].name);
      for (const auto& p : m_providers) {
        if (name.size() < p.first.size() ||
            name.compare(name.size() - p.first.size(), p.first.size(), p.first) != 0) {
          continue;
        }
        const char* ior = nullptr;
        std::string fixed;
        if ((props[i].value >>= ior) && ior_with_type_id(ior, p.second, fixed)) {
          props[i].value <<= fixed.c_str();
        }
        break;
      }
    }
    return RTC::RTC_OK;
  }

 private:
  Component* m_owner;
  // (".<type>.<instance>", repository id)
  std::vector<std::pair<std::string, std::string>> m_providers;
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
    // The ports first (a CorbaPort deactivates its providers), then the
    // servants (the POA may still hold them: reference counted) and the
    // consumers the ports referred to.
    m_ports.clear();
    for (BridgeServant* s : m_servants) { s->_remove_ref(); }
    m_servants.clear();
    m_consumers.clear();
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
    // ConfigAdmin keeps the name and default pointers it is given (not
    // copies), so they must live as long as the component: the caller's
    // strings may be gone after this call.
    m_values.emplace_back();
    std::string& var = m_values.back();
    m_names.emplace_back(name);
    m_names.emplace_back(def);
    const std::string& def_copy = m_names.back();
    const std::string& name_copy = *std::prev(m_names.end(), 2);
    if (!bindParameter(name_copy.c_str(), var, def_copy.c_str(),
                       &locked_string_to)) {
      m_values.pop_back();
      m_names.pop_back();
      m_names.pop_back();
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

  template <class Port>
  rtmc_status addDataPort(const char* name, const char* data_type,
                          Port** out) {
    auto port = std::make_unique<Port>(name, data_type);
    bool added;
    if constexpr (std::is_base_of<RTC::InPortBase, Port>::value) {
      added = addInPort(name, *port);
    } else {
#if !defined(RTMC_OUTPORT_INIT_VIRTUAL)
      // OpenRTM-aist 2.0: OutPortBase::init is not virtual, so the
      // properties addOutPort gives it (port.outport.<name>, merged with
      // port.outport.dataport) lose "direct" here first.
      CdrOutPort::withoutDirect(m_properties.getNode("port.outport.dataport"));
      CdrOutPort::withoutDirect(
          m_properties.getNode(std::string("port.outport.") + name));
#endif
      added = addOutPort(name, *port);
    }
    if (!added) {
      return fail(RTMC_BAD_PARAMETER,
                  std::string("cannot add port (name already used?): ") + name);
    }
    std::lock_guard<std::mutex> guard(m_portMutex);
    *out = port.get();
    m_ports.emplace_back(std::move(port));
    return RTMC_OK;
  }

  rtmc_status addCorbaPort(const char* name, BridgePort** out) {
    auto port = std::make_unique<BridgePort>(name, this);
    if (!addPort(static_cast<RTC::CorbaPort&>(*port))) {
      return fail(RTMC_BAD_PARAMETER,
                  std::string("cannot add port (name already used?): ") + name);
    }
    std::lock_guard<std::mutex> guard(m_portMutex);
    *out = port.get();
    m_ports.emplace_back(std::move(port));
    return RTMC_OK;
  }

  rtmc_status registerProvider(BridgePort* port, const char* instance,
                               const char* type, Interface* iface,
                               rtmc_dispatch_fn dispatch,
                               void (*release)(void*), void* user) {
    auto* servant = new BridgeServant(iface, dispatch, release, user);
    {
      // Kept even when registration fails: the port may hold it already.
      std::lock_guard<std::mutex> guard(m_portMutex);
      m_servants.push_back(servant);
    }
    if (!port->registerProvider(instance, type, *servant)) {
      return fail(RTMC_BAD_PARAMETER,
                  std::string("CorbaPort::registerProvider failed for ") +
                      type + "." + instance + " (name already used?)");
    }
    port->addProvider(type, instance, iface->repo_id);
    return RTMC_OK;
  }

  rtmc_status registerConsumer(BridgePort* port, const char* instance,
                               const char* type, Interface* iface,
                               BridgeConsumer** out) {
    auto consumer = std::make_unique<BridgeConsumer>(iface);
    if (!port->registerConsumer(instance, type, *consumer)) {
      return fail(RTMC_BAD_PARAMETER,
                  std::string("CorbaPort::registerConsumer failed for ") +
                      type + "." + instance + " (name already used?)");
    }
    std::lock_guard<std::mutex> guard(m_portMutex);
    *out = consumer.get();
    m_consumers.emplace_back(std::move(consumer));
    return RTMC_OK;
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
  std::list<std::string> m_names;   // names and defaults ConfigAdmin points to
  std::map<std::string, std::string*> m_params;
  bool m_listenerAdded{false};
  // Data ports: deleted with the component, after RTObject_impl::finalize
  // has removed them, as member ports of a C++ component are.
  std::mutex m_portMutex;
  std::vector<std::unique_ptr<RTC::PortBase>> m_ports;
  std::vector<BridgeServant*> m_servants;
  std::vector<std::unique_ptr<BridgeConsumer>> m_consumers;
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
    // OpenRTM builds "<category>.<type_name>.config_file" keys from these;
    // 2.1.0 recurses forever on a key with an empty segment.
    if (prof.getProperty("type_name").empty()) {
      prof.setProperty("type_name", prof.getProperty("implementation_id"));
    }
    if (prof.getProperty("category").empty()) {
      prof.setProperty("category", "Generic");
    }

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

// ---- data ports --------------------------------------------------------

namespace {
CdrInPort* in_of(rtmc_inport* p) { return reinterpret_cast<CdrInPort*>(p); }
CdrOutPort* out_of(rtmc_outport* p) { return reinterpret_cast<CdrOutPort*>(p); }
}  // namespace

rtmc_status rtmc_component_add_inport(rtmc_component* c, const char* name,
                                      const char* data_type,
                                      rtmc_inport** out) {
  return guarded("rtmc_component_add_inport", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(name != nullptr && name[0] != '\0' && data_type != nullptr &&
                     data_type[0] != '\0' && out != nullptr,
                 "name, data_type or out is NULL or empty");
    *out = nullptr;
    CdrInPort* port = nullptr;
    rtmc_status st = comp_of(c)->addDataPort(name, data_type, &port);
    *out = reinterpret_cast<rtmc_inport*>(port);
    return st;
  });
}

rtmc_status rtmc_component_add_outport(rtmc_component* c, const char* name,
                                       const char* data_type,
                                       rtmc_outport** out) {
  return guarded("rtmc_component_add_outport", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(name != nullptr && name[0] != '\0' && data_type != nullptr &&
                     data_type[0] != '\0' && out != nullptr,
                 "name, data_type or out is NULL or empty");
    *out = nullptr;
    CdrOutPort* port = nullptr;
    rtmc_status st = comp_of(c)->addDataPort(name, data_type, &port);
    *out = reinterpret_cast<rtmc_outport*>(port);
    return st;
  });
}

uint32_t rtmc_inport_connector_count(rtmc_inport* p) {
  return p != nullptr ? in_of(p)->connectorCount() : 0;
}

uint32_t rtmc_outport_connector_count(rtmc_outport* p) {
  return p != nullptr ? out_of(p)->connectorCount() : 0;
}

int rtmc_inport_is_new(rtmc_inport* p) {
  if (p == nullptr) { return 0; }
  try {
    return in_of(p)->isNew() ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

int rtmc_inport_is_empty(rtmc_inport* p) {
  if (p == nullptr) { return 0; }
  try {
    return in_of(p)->isEmpty() ? 1 : 0;
  } catch (...) {
    return 1;
  }
}

rtmc_status rtmc_inport_read(rtmc_inport* p, const char* connector_name,
                             const uint8_t** data, size_t* len,
                             int* little_endian, int* out_read) {
  return guarded("rtmc_inport_read", [&]() -> rtmc_status {
    RTMC_REQUIRE(p != nullptr && out_read != nullptr, "port or out_read is NULL");
    return in_of(p)->readBytes(connector_name, data, len, little_endian,
                               out_read);
  });
}

rtmc_status rtmc_sink_write(rtmc_sink* sink, const void* data, size_t len) {
  return guarded("rtmc_sink_write", [&]() -> rtmc_status {
    RTMC_REQUIRE(sink != nullptr && sink->bytes != nullptr, "sink is NULL");
    RTMC_REQUIRE(data != nullptr || len == 0, "data is NULL");
    const auto* b = static_cast<const unsigned char*>(data);
    sink->bytes->insert(sink->bytes->end(), b, b + len);
    return RTMC_OK;
  });
}

rtmc_status rtmc_outport_write(rtmc_outport* p, rtmc_encode_fn encode,
                               void* ctx, int* out_ok) {
  if (out_ok != nullptr) { *out_ok = 0; }
  return guarded("rtmc_outport_write", [&]() -> rtmc_status {
    RTMC_REQUIRE(p != nullptr && encode != nullptr, "port or encode is NULL");
    bool ok = false;
    rtmc_status st = out_of(p)->writeEncoded(encode, ctx, ok);
    if (out_ok != nullptr) { *out_ok = ok ? 1 : 0; }
    return st;
  });
}


// ---- service ports -------------------------------------------------------

rtmc_status rtmc_interface_create(const char* repo_id,
                                  const char* const* base_ids,
                                  const rtmc_operation_desc* ops,
                                  uint32_t op_count, int little_endian,
                                  rtmc_interface** out) {
  return guarded("rtmc_interface_create", [&]() -> rtmc_status {
    RTMC_REQUIRE(repo_id != nullptr && repo_id[0] != '\0' && out != nullptr,
                 "repo_id or out is NULL or empty");
    RTMC_REQUIRE(op_count == 0 || ops != nullptr, "ops is NULL");
    *out = nullptr;
    const bool little = little_endian != 0;
    std::unique_ptr<Interface, void (*)(Interface*)> iface(
        new Interface, [](Interface* i) { i->unref(); });
    iface->repo_id = repo_id;
    for (const char* const* b = base_ids; b != nullptr && *b != nullptr; ++b) {
      iface->bases.emplace_back(*b);
    }
    for (uint32_t k = 0; k < op_count; ++k) {
      const rtmc_operation_desc& d = ops[k];
      RTMC_REQUIRE(d.name != nullptr && d.name[0] != '\0',
                   "operation " + std::to_string(k) + " has no name");
      RTMC_REQUIRE(d.param_count == 0 || d.params != nullptr,
                   std::string("params of ") + d.name + " is NULL");
      RTMC_REQUIRE(d.exception_count == 0 || d.exceptions != nullptr,
                   std::string("exceptions of ") + d.name + " is NULL");
      Operation op;
      op.name = d.name;
      op.oneway = d.oneway != 0;
      rtmc::tc::Info info;
      if (d.result_type.len == 0) {
        static const uint8_t void_le[4] = {rtmc::tc::tk_void, 0, 0, 0};
        static const uint8_t void_be[4] = {0, 0, 0, rtmc::tc::tk_void};
        rtmc_bytes v{little ? void_le : void_be, 4};
        if (rtmc_status st = typed_any(v, little, op.name + " result", op.result, info)) {
          return st;
        }
      } else if (rtmc_status st = typed_any(d.result_type, little,
                                            op.name + " result", op.result,
                                            info)) {
        return st;
      }
      op.is_void = info.resolved_kind == rtmc::tc::tk_void;
      op.has_objref = info.has_objref;
      for (uint32_t i = 0; i < d.param_count; ++i) {
        const rtmc_param_desc& pd = d.params[i];
        OpParam p;
        p.name = pd.name != nullptr ? pd.name : "";
        switch (pd.mode) {
          case RTMC_PARAM_IN: p.flags = CORBA::ARG_IN; break;
          case RTMC_PARAM_OUT: p.flags = CORBA::ARG_OUT; break;
          case RTMC_PARAM_INOUT: p.flags = CORBA::ARG_INOUT; break;
          default:
            return fail(RTMC_BAD_PARAMETER, "parameter " + std::to_string(i) +
                                                " of " + op.name +
                                                " has a bad mode");
        }
        rtmc::tc::Info pinfo;
        if (rtmc_status st = typed_any(pd.type, little,
                                       op.name + " parameter " + std::to_string(i),
                                       p.proto, pinfo)) {
          return st;
        }
        if (pinfo.resolved_kind == rtmc::tc::tk_void) {
          return fail(RTMC_BAD_PARAMETER, "parameter " + std::to_string(i) +
                                              " of " + op.name + " is void");
        }
        if (pinfo.has_objref) { op.has_objref = true; }
        if (op.oneway && p.flags != CORBA::ARG_IN) {
          return fail(RTMC_BAD_PARAMETER,
                      "oneway " + op.name + " has an out or inout parameter");
        }
        op.params.push_back(std::move(p));
      }
      for (uint32_t i = 0; i < d.exception_count; ++i) {
        rtmc::tc::Info einfo;
        CORBA::Any e;
        if (rtmc_status st = typed_any(d.exceptions[i], little,
                                       op.name + " exception " + std::to_string(i),
                                       e, einfo)) {
          return st;
        }
        if (einfo.kind != rtmc::tc::tk_except) {
          return fail(RTMC_BAD_PARAMETER, "exception " + std::to_string(i) +
                                              " of " + op.name +
                                              " is not a tk_except TypeCode");
        }
        if (einfo.has_objref) { op.has_objref = true; }
        op.exceptions.push_back(e);
      }
      if (op.oneway && (!op.is_void || !op.exceptions.empty())) {
        return fail(RTMC_BAD_PARAMETER,
                    "oneway " + op.name + " has a result or exceptions");
      }
      if (iface->by_name.count(op.name) != 0) {
        return fail(RTMC_BAD_PARAMETER, "operation " + op.name + " twice");
      }
      iface->by_name.emplace(op.name, k);
      iface->ops.push_back(std::move(op));
    }
    *out = reinterpret_cast<rtmc_interface*>(iface.release());
    return RTMC_OK;
  });
}

void rtmc_interface_release(rtmc_interface* iface) {
  if (iface != nullptr) { iface_of(iface)->unref(); }
}

rtmc_status rtmc_interface_find_operation(rtmc_interface* iface,
                                          const char* name,
                                          uint32_t* out_index) {
  return guarded("rtmc_interface_find_operation", [&]() -> rtmc_status {
    RTMC_REQUIRE(iface != nullptr && name != nullptr && out_index != nullptr,
                 "iface, name or out_index is NULL");
    if (iface_of(iface)->find(name, out_index) == nullptr) {
      return fail(RTMC_NOT_FOUND, std::string("no operation ") + name + " in " +
                                      iface_of(iface)->repo_id);
    }
    return RTMC_OK;
  });
}

rtmc_status rtmc_component_add_corbaport(rtmc_component* c, const char* name,
                                         rtmc_corbaport** out) {
  return guarded("rtmc_component_add_corbaport", [&]() -> rtmc_status {
    RTMC_REQUIRE_COMPONENT(c);
    RTMC_REQUIRE(name != nullptr && name[0] != '\0' && out != nullptr,
                 "name or out is NULL or empty");
    *out = nullptr;
    BridgePort* port = nullptr;
    rtmc_status st = comp_of(c)->addCorbaPort(name, &port);
    *out = reinterpret_cast<rtmc_corbaport*>(port);
    return st;
  });
}

namespace {
BridgePort* port_of(rtmc_corbaport* p) { return reinterpret_cast<BridgePort*>(p); }
BridgeConsumer* consumer_of(rtmc_consumer* c) {
  return reinterpret_cast<BridgeConsumer*>(c);
}
rtmc_status reply_any(const uint8_t* any, std::size_t len, int little_endian,
                      CORBA::Any& out) {
  RTMC_REQUIRE(any != nullptr && len != 0, "any is NULL or empty");
  if (!any_from_cdr(any, len, little_endian != 0, out)) {
    return fail(RTMC_BAD_PARAMETER, "not an any in CDR");
  }
  return RTMC_OK;
}
// Whether a value's type is the declared one.
bool same_type(const CORBA::Any& value, const CORBA::Any& proto) {
  CORBA::TypeCode_var a = value.type();
  CORBA::TypeCode_var b = proto.type();
  return a->equivalent(b.in());
}
}  // namespace

rtmc_status rtmc_corbaport_register_provider(rtmc_corbaport* port,
                                             const char* instance_name,
                                             const char* type_name,
                                             rtmc_interface* iface,
                                             rtmc_dispatch_fn dispatch,
                                             void (*release)(void*),
                                             void* user) {
  return guarded("rtmc_corbaport_register_provider", [&]() -> rtmc_status {
    RTMC_REQUIRE(port != nullptr && iface != nullptr && dispatch != nullptr,
                 "port, iface or dispatch is NULL");
    RTMC_REQUIRE(instance_name != nullptr && instance_name[0] != '\0' &&
                     type_name != nullptr && type_name[0] != '\0',
                 "instance_name or type_name is NULL or empty");
    BridgePort* p = port_of(port);
    return p->owner()->registerProvider(p, instance_name, type_name,
                                        iface_of(iface), dispatch, release,
                                        user);
  });
}

rtmc_status rtmc_reply_set_result(rtmc_reply* reply, const uint8_t* any,
                                  size_t len, int little_endian) {
  return guarded("rtmc_reply_set_result", [&]() -> rtmc_status {
    RTMC_REQUIRE(reply != nullptr, "reply is NULL");
    if (reply->op.is_void) {
      return fail(RTMC_BAD_PARAMETER, "operation " + reply->op.name + " is void");
    }
    CORBA::Any value;
    if (rtmc_status st = reply_any(any, len, little_endian, value)) { return st; }
    if (!same_type(value, reply->op.result)) {
      return fail(RTMC_BAD_PARAMETER,
                  "the result of " + reply->op.name + " has another type");
    }
    reply->result = value;
    reply->has_result = true;
    return RTMC_OK;
  });
}

rtmc_status rtmc_reply_set_out(rtmc_reply* reply, uint32_t index,
                               const uint8_t* any, size_t len,
                               int little_endian) {
  return guarded("rtmc_reply_set_out", [&]() -> rtmc_status {
    RTMC_REQUIRE(reply != nullptr, "reply is NULL");
    const auto& params = reply->op.params;
    if (index >= params.size() || params[index].flags == CORBA::ARG_IN) {
      return fail(RTMC_BAD_PARAMETER, "parameter " + std::to_string(index) +
                                          " of " + reply->op.name +
                                          " is not out or inout");
    }
    CORBA::Any value;
    if (rtmc_status st = reply_any(any, len, little_endian, value)) { return st; }
    if (!same_type(value, params[index].proto)) {
      return fail(RTMC_BAD_PARAMETER, "parameter " + std::to_string(index) +
                                          " of " + reply->op.name +
                                          " has another type");
    }
    reply->outs[index] = value;
    reply->has_out[index] = true;
    return RTMC_OK;
  });
}

rtmc_status rtmc_reply_set_user_exception(rtmc_reply* reply, const uint8_t* any,
                                          size_t len, int little_endian) {
  return guarded("rtmc_reply_set_user_exception", [&]() -> rtmc_status {
    RTMC_REQUIRE(reply != nullptr, "reply is NULL");
    CORBA::Any value;
    if (rtmc_status st = reply_any(any, len, little_endian, value)) { return st; }
    bool declared = false;
    for (const auto& e : reply->op.exceptions) {
      if (same_type(value, e)) { declared = true; }
    }
    if (!declared) {
      return fail(RTMC_BAD_PARAMETER,
                  "not an exception that " + reply->op.name + " raises");
    }
    reply->exception = value;
    reply->user_exception = true;
    return RTMC_OK;
  });
}

rtmc_status rtmc_reply_set_system_exception(rtmc_reply* reply, const char* name,
                                            uint32_t minor, int32_t completed) {
  return guarded("rtmc_reply_set_system_exception", [&]() -> rtmc_status {
    RTMC_REQUIRE(reply != nullptr && name != nullptr, "reply or name is NULL");
    reply->system_exception = true;
    reply->system_name = name;
    reply->minor = minor;
    reply->completed = completed;
    return RTMC_OK;
  });
}

rtmc_status rtmc_corbaport_register_consumer(rtmc_corbaport* port,
                                             const char* instance_name,
                                             const char* type_name,
                                             rtmc_interface* iface,
                                             rtmc_consumer** out) {
  return guarded("rtmc_corbaport_register_consumer", [&]() -> rtmc_status {
    RTMC_REQUIRE(port != nullptr && iface != nullptr && out != nullptr,
                 "port, iface or out is NULL");
    RTMC_REQUIRE(instance_name != nullptr && instance_name[0] != '\0' &&
                     type_name != nullptr && type_name[0] != '\0',
                 "instance_name or type_name is NULL or empty");
    *out = nullptr;
    BridgePort* p = port_of(port);
    BridgeConsumer* consumer = nullptr;
    rtmc_status st = p->owner()->registerConsumer(
        p, instance_name, type_name, iface_of(iface), &consumer);
    *out = reinterpret_cast<rtmc_consumer*>(consumer);
    return st;
  });
}

int rtmc_consumer_is_connected(rtmc_consumer* c) {
  if (c == nullptr) { return 0; }
  CORBA::Object_var obj = consumer_of(c)->object();
  return CORBA::is_nil(obj) ? 0 : 1;
}

rtmc_status rtmc_consumer_invoke(rtmc_consumer* c, uint32_t op_index,
                                 const rtmc_bytes* args, uint32_t arg_count,
                                 int little_endian, rtmc_call** out) {
  return guarded("rtmc_consumer_invoke", [&]() -> rtmc_status {
    RTMC_REQUIRE(c != nullptr && out != nullptr, "consumer or out is NULL");
    *out = nullptr;
    return consumer_of(c)->invoke(op_index, args, arg_count,
                                  little_endian != 0, out);
  });
}

int32_t rtmc_call_outcome(const rtmc_call* call) {
  return call != nullptr ? call->outcome : RTMC_CALL_SYSTEM_EXCEPTION;
}

rtmc_status rtmc_call_result(const rtmc_call* call, rtmc_bytes* out) {
  return guarded("rtmc_call_result", [&]() -> rtmc_status {
    RTMC_REQUIRE(call != nullptr && out != nullptr, "call or out is NULL");
    *out = rtmc_bytes{nullptr, 0};
    if (call->outcome != RTMC_CALL_OK) {
      return fail(RTMC_NOT_FOUND, "the call raised an exception");
    }
    if (call->has_result) {
      *out = rtmc_bytes{call->result.data(), call->result.size()};
    }
    return RTMC_OK;
  });
}

rtmc_status rtmc_call_out(const rtmc_call* call, uint32_t index,
                          rtmc_bytes* out) {
  return guarded("rtmc_call_out", [&]() -> rtmc_status {
    RTMC_REQUIRE(call != nullptr && out != nullptr, "call or out is NULL");
    *out = rtmc_bytes{nullptr, 0};
    if (call->outcome != RTMC_CALL_OK || index >= call->has_out.size() ||
        !call->has_out[index]) {
      return fail(RTMC_NOT_FOUND, "no out value " + std::to_string(index));
    }
    *out = rtmc_bytes{call->outs[index].data(), call->outs[index].size()};
    return RTMC_OK;
  });
}

rtmc_status rtmc_call_user_exception(const rtmc_call* call, rtmc_bytes* out) {
  return guarded("rtmc_call_user_exception", [&]() -> rtmc_status {
    RTMC_REQUIRE(call != nullptr && out != nullptr, "call or out is NULL");
    *out = rtmc_bytes{nullptr, 0};
    if (call->outcome != RTMC_CALL_USER_EXCEPTION) {
      return fail(RTMC_NOT_FOUND, "the call raised no user exception");
    }
    *out = rtmc_bytes{call->exception.data(), call->exception.size()};
    return RTMC_OK;
  });
}

rtmc_status rtmc_call_system_exception(const rtmc_call* call,
                                       const char** repo_id, uint32_t* minor,
                                       int32_t* completed) {
  return guarded("rtmc_call_system_exception", [&]() -> rtmc_status {
    RTMC_REQUIRE(call != nullptr, "call is NULL");
    if (call->outcome != RTMC_CALL_SYSTEM_EXCEPTION) {
      return fail(RTMC_NOT_FOUND, "the call raised no system exception");
    }
    if (repo_id != nullptr) { *repo_id = call->system_id.c_str(); }
    if (minor != nullptr) { *minor = call->minor; }
    if (completed != nullptr) { *completed = call->completed; }
    return RTMC_OK;
  });
}

void rtmc_call_free(rtmc_call* call) { delete call; }

}  // extern "C"

