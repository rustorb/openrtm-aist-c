// The C++ side of the service port tests: a plain OpenRTM component with a
// typed RtmcTest::Calc provider and consumer, built from RtmcTest.idl by
// the ORB's IDL compiler. Used only by test_service.c.
//
// SPDX-License-Identifier: LGPL-2.1-or-later
#include "service_peer.h"

#include <rtm/RTC.h>  // ORB_IS_*

#if defined(ORB_IS_RUSTORB)
#include "RtmcTestRC.h"
#else
#include "RtmcTest.hh"
#endif

#include <rtm/CorbaConsumer.h>
#include <rtm/CorbaPort.h>
#include <rtm/DataFlowComponentBase.h>
#include <rtm/Manager.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

class CalcImpl : public virtual POA_RtmcTest::Calc,
                 public virtual PortableServer::RefCountServantBase {
 public:
  char* name() override { return CORBA::string_dup("cxx"); }
  CORBA::Long add(CORBA::Long a, CORBA::Long b) override { return a + b; }
  char* echo(const char* s) override { return CORBA::string_dup(s); }
  void swap(char*& s, CORBA::Long& len) override {
    std::string r(s);
    std::string rev(r.rbegin(), r.rend());
    CORBA::string_free(s);
    s = CORBA::string_dup(rev.c_str());
    len = static_cast<CORBA::Long>(r.size());
  }
  RtmcTest::Point mirror(const RtmcTest::Point& p, RtmcTest::Point& q) override {
    q.x = -p.x;
    q.y = -p.y;
    RtmcTest::Point r;
    r.x = p.y;
    r.y = p.x;
    return r;
  }
  RtmcTest::LongSeq* reverse(const RtmcTest::LongSeq& s) override {
    auto* r = new RtmcTest::LongSeq;
    r->length(s.length());
    for (CORBA::ULong i = 0; i < s.length(); ++i) {
      (*r)[i] = s[s.length() - 1 - i];
    }
    return r;
  }
  CORBA::Double divide(CORBA::Double a, CORBA::Double b) override {
    if (b == 0.0) { throw RtmcTest::Failure("divide by zero", 7); }
    return a / b;
  }
  void notify(const char* /*msg*/) override { ++m_notified; }
  CORBA::Long notified() override { return m_notified.load(); }
  void fail_system() override { throw CORBA::BAD_PARAM(42, CORBA::COMPLETED_NO); }

 private:
  std::atomic<int> m_notified{0};
};

class CxxService : public RTC::DataFlowComponentBase {
 public:
  explicit CxxService(RTC::Manager* m)
      : RTC::DataFlowComponentBase(m), m_provide("provide"), m_use("use") {}

  RTC::ReturnCode_t onInitialize() override {
    m_provide.registerProvider("calc", "Calc", m_calc);
    m_use.registerConsumer("calc", "Calc", m_consumer);
    addPort(m_provide);
    addPort(m_use);
    return RTC::RTC_OK;
  }

  int check(const char* expected_name);
  int notified() { return m_calc.notified(); }

 private:
  CalcImpl m_calc;
  RTC::CorbaPort m_provide;
  RTC::CorbaPort m_use;
  RTC::CorbaConsumer<RtmcTest::Calc> m_consumer;
};

#define EXPECT(cond)                                                    \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::fprintf(stderr, "%s:%d: C++ consumer: %s\n", __FILE__,       \
                   __LINE__, #cond);                                    \
      ++failures;                                                       \
    }                                                                   \
  } while (0)

int CxxService::check(const char* expected_name) {
  RtmcTest::Calc_var calc = RtmcTest::Calc::_duplicate(m_consumer._ptr());
  if (CORBA::is_nil(calc)) { return -1; }
  int failures = 0;
  try {
    CORBA::String_var n = calc->name();
    EXPECT(std::strcmp(n, expected_name) == 0);
    EXPECT(calc->add(40, 2) == 42);
    EXPECT(calc->add(-5, -6) == -11);
    CORBA::String_var e = calc->echo("hello, world");
    EXPECT(std::strcmp(e, "hello, world") == 0);
    CORBA::String_var empty = calc->echo("");
    EXPECT(std::strcmp(empty, "") == 0);

    CORBA::String_var s = CORBA::string_dup("abcde");
    CORBA::Long len = 0;
    calc->swap(s.inout(), len);
    EXPECT(std::strcmp(s, "edcba") == 0);
    EXPECT(len == 5);

    RtmcTest::Point p;
    p.x = 1.5;
    p.y = -2.25;
    RtmcTest::Point q;
    RtmcTest::Point r = calc->mirror(p, q);
    EXPECT(r.x == -2.25 && r.y == 1.5);
    EXPECT(q.x == -1.5 && q.y == 2.25);

    RtmcTest::LongSeq in;
    in.length(4);
    for (CORBA::ULong i = 0; i < 4; ++i) { in[i] = static_cast<CORBA::Long>(i * 10 + 1); }
    RtmcTest::LongSeq_var out = calc->reverse(in);
    EXPECT(out->length() == 4);
    if (out->length() == 4) {
      EXPECT(out[0] == 31 && out[1] == 21 && out[2] == 11 && out[3] == 1);
    }
    RtmcTest::LongSeq none;
    RtmcTest::LongSeq_var out0 = calc->reverse(none);
    EXPECT(out0->length() == 0);

    EXPECT(std::fabs(calc->divide(7.0, 2.0) - 3.5) < 1e-12);
    try {
      calc->divide(1.0, 0.0);
      EXPECT(!"divide by zero raised nothing");
    } catch (const RtmcTest::Failure& f) {
      EXPECT(std::strcmp(f.reason, "divide by zero") == 0);
      EXPECT(f.code == 7);
    }

    try {
      calc->fail_system();
      EXPECT(!"fail_system raised nothing");
    } catch (const CORBA::BAD_PARAM& b) {
      EXPECT(b.minor() == 42);
      EXPECT(b.completed() == CORBA::COMPLETED_NO);
    }

    CORBA::Long before = calc->notified();
    calc->notify("one");
    calc->notify("two");
    CORBA::Long after = before;
    for (int i = 0; i < 500 && after < before + 2; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      after = calc->notified();
    }
    EXPECT(after == before + 2);
  } catch (const CORBA::Exception& ex) {
    std::fprintf(stderr, "C++ consumer: unexpected CORBA exception %s\n",
                 ex._rep_id());
    ++failures;
  }
  return failures;
}

RTC::RTObject_impl* create_peer(RTC::Manager* m) { return new CxxService(m); }
void delete_peer(RTC::RTObject_impl* rtc) { RTC::Delete<CxxService>(rtc); }

CxxService* find(const char* comp) {
  return dynamic_cast<CxxService*>(RTC::Manager::instance().getComponent(comp));
}

}  // namespace

extern "C" {

int svc_peer_register(void) {
  static const char* const spec[] = {
      "implementation_id", "CxxService", "type_name", "CxxService",
      "description", "C++ service port peer", "version", "1.0.0",
      "vendor", "rtmc", "category", "test", "activity_type", "PERIODIC",
      "kind", "DataFlowComponent", "max_instance", "4", "language", "C++",
      "lang_type", "compile", ""};
  coil::Properties profile(spec);
  return RTC::Manager::instance().registerFactory(profile, create_peer,
                                                  delete_peer)
             ? 0
             : -1;
}

int svc_peer_check_consumer(const char* comp, const char* name) {
  CxxService* peer = find(comp);
  return peer != nullptr ? peer->check(name) : -1;
}

int svc_peer_activate(const char* comp) {
  CxxService* peer = find(comp);
  if (peer == nullptr) { return -1; }
  try {
    RTC::ExecutionContext_var ec = peer->getExecutionContext(0);
    RTC::RTObject_ptr self = peer->getObjRef();
    if (ec->activate_component(self) != RTC::RTC_OK) { return -2; }
    for (int i = 0; i < 500; ++i) {
      if (ec->get_component_state(self) == RTC::ACTIVE_STATE) { return 0; }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  } catch (...) {
    return -3;
  }
  return -4;
}

int svc_peer_notified(const char* comp) {
  CxxService* peer = find(comp);
  return peer != nullptr ? peer->notified() : -1;
}

}  // extern "C"
