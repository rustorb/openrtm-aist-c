// The C++ side of the data port tests: a plain OpenRTM component with
// InPort<TimedLong> "in" and OutPort<TimedLong> "out", and helpers that
// connect ports by component and port name. Used only by test_dataport.c.
//
// SPDX-License-Identifier: LGPL-2.1-or-later
#include "cxx_peer.h"

#include <rtm/idl/BasicDataTypeSkel.h>
#include <rtm/CorbaNaming.h>
#include <rtm/DataFlowComponentBase.h>
#include <rtm/InPort.h>
#include <rtm/Manager.h>
#include <rtm/NVUtil.h>
#include <rtm/OutPort.h>

#include <cstring>
#include <string>

namespace {

class CxxPeer : public RTC::DataFlowComponentBase {
 public:
  explicit CxxPeer(RTC::Manager* m)
      : RTC::DataFlowComponentBase(m), m_in("in", m_inData),
        m_out("out", m_outData) {}

  RTC::ReturnCode_t onInitialize() override {
    addInPort("in", m_in);
    addOutPort("out", m_out);
    return RTC::RTC_OK;
  }

  bool write(int32_t data, uint32_t sec, uint32_t nsec) {
    m_outData.tm.sec = sec;
    m_outData.tm.nsec = nsec;
    m_outData.data = data;
    return m_out.write();
  }

  bool read(int32_t* data, uint32_t* sec, uint32_t* nsec) {
    if (!m_in.isNew()) {
      // a pull connector never reports new data: just try to read
      if (m_in.connectors().empty() ||
          m_in.connectors()[0]->profile().properties.getProperty("dataflow_type") != "pull") {
        return false;
      }
    }
    if (!m_in.read()) { return false; }
    *data = m_inData.data;
    *sec = m_inData.tm.sec;
    *nsec = m_inData.tm.nsec;
    return true;
  }

 private:
  RTC::TimedLong m_inData{};
  RTC::TimedLong m_outData{};
  RTC::InPort<RTC::TimedLong> m_in;
  RTC::OutPort<RTC::TimedLong> m_out;
};

RTC::RTObject_impl* create_peer(RTC::Manager* m) { return new CxxPeer(m); }
void delete_peer(RTC::RTObject_impl* rtc) { RTC::Delete<CxxPeer>(rtc); }

RTC::PortService_ptr find_port(const char* comp, const char* port) {
  RTC::RTObject_impl* rtc = RTC::Manager::instance().getComponent(comp);
  if (rtc == nullptr) { return RTC::PortService::_nil(); }
  std::string full = std::string(comp) + "." + port;
  RTC::PortServiceList_var ports = rtc->get_ports();
  for (CORBA::ULong i = 0; i < ports->length(); ++i) {
    RTC::PortProfile_var prof = ports[i]->get_port_profile();
    if (full == static_cast<const char*>(prof->name)) {
      return RTC::PortService::_duplicate(ports[i]);
    }
  }
  return RTC::PortService::_nil();
}

std::string g_property;

}  // namespace

extern "C" {

int peer_register(void) {
  static const char* const spec[] = {
      "implementation_id", "CxxPeer", "type_name", "CxxPeer",
      "description", "C++ data port peer", "version", "1.0.0",
      "vendor", "rtmc", "category", "test", "activity_type", "PERIODIC",
      "kind", "DataFlowComponent", "max_instance", "4", "language", "C++",
      "lang_type", "compile", ""};
  coil::Properties profile(spec);
  return RTC::Manager::instance().registerFactory(profile, create_peer,
                                                  delete_peer)
             ? 0
             : -1;
}

int peer_write(const char* comp, int32_t data, uint32_t sec, uint32_t nsec) {
  auto* peer = dynamic_cast<CxxPeer*>(RTC::Manager::instance().getComponent(comp));
  if (peer == nullptr) { return -1; }
  return peer->write(data, sec, nsec) ? 0 : 1;
}

int peer_read(const char* comp, int32_t* data, uint32_t* sec, uint32_t* nsec) {
  auto* peer = dynamic_cast<CxxPeer*>(RTC::Manager::instance().getComponent(comp));
  if (peer == nullptr) { return -1; }
  return peer->read(data, sec, nsec) ? 1 : 0;
}

int peer_connect(const char* comp_a, const char* port_a, const char* comp_b,
                 const char* port_b, const char* const* props, char* id_out,
                 size_t id_size) {
  try {
    RTC::PortService_var a = find_port(comp_a, port_a);
    RTC::PortService_var b = find_port(comp_b, port_b);
    if (CORBA::is_nil(a) || CORBA::is_nil(b)) { return -1; }
    RTC::ConnectorProfile prof;
    prof.name = CORBA::string_dup("test");
    prof.connector_id = CORBA::string_dup("");
    prof.ports.length(2);
    prof.ports[0] = RTC::PortService::_duplicate(a);
    prof.ports[1] = RTC::PortService::_duplicate(b);
    for (const char* const* p = props; p != nullptr && *p != nullptr; p += 2) {
      CORBA_SeqUtil::push_back(prof.properties, NVUtil::newNV(p[0], p[1]));
    }
    RTC::ReturnCode_t rc = a->connect(prof);
    if (rc != RTC::RTC_OK) { return static_cast<int>(rc); }
    if (id_out != nullptr && id_size > 0) {
      std::strncpy(id_out, prof.connector_id, id_size - 1);
      id_out[id_size - 1] = '\0';
    }
    return 0;
  } catch (...) {
    return -2;
  }
}

int peer_disconnect(const char* comp, const char* port, const char* id) {
  try {
    RTC::PortService_var p = find_port(comp, port);
    if (CORBA::is_nil(p)) { return -1; }
    return static_cast<int>(p->disconnect(id));
  } catch (...) {
    return -2;
  }
}

const char* peer_port_property(const char* comp, const char* port,
                               const char* key) {
  g_property.clear();
  try {
    RTC::PortService_var p = find_port(comp, port);
    if (CORBA::is_nil(p)) { return nullptr; }
    RTC::PortProfile_var prof = p->get_port_profile();
    coil::Properties props;
    NVUtil::copyToProperties(props, prof->properties);
    g_property = props.getProperty(key);
  } catch (...) {
    return nullptr;
  }
  return g_property.c_str();
}

}  // extern "C"
