/* The C++ side of the service port tests (service_peer.cpp).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef RTMC_TESTS_SERVICE_PEER_H
#define RTMC_TESTS_SERVICE_PEER_H

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the "CxxService" factory: CorbaPort "provide" with a C++
 * RtmcTest::Calc provider (Calc.calc, name() "cxx") and CorbaPort "use"
 * with a CorbaConsumer<RtmcTest::Calc> (Calc.calc). */
int svc_peer_register(void);

/* Calls every operation of the Calc its "use" port is connected to,
 * expecting the provider's name() to be `name`, and returns the number
 * of failures (each printed), or -1 when not connected. */
int svc_peer_check_consumer(const char *comp, const char *name);

/* Activates the component in its execution context and waits until it
 * is active: 0 then. */
int svc_peer_activate(const char *comp);

/* The number of notify calls its provider got. */
int svc_peer_notified(const char *comp);

#ifdef __cplusplus
}
#endif

#endif
