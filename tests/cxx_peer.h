/* The C++ side of the data port tests (cxx_peer.cpp).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef RTMC_TESTS_CXX_PEER_H
#define RTMC_TESTS_CXX_PEER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the "CxxPeer" factory (InPort<TimedLong> "in", OutPort "out"). */
int peer_register(void);
/* OutPort<TimedLong>::write: 0 when every connector took it. */
int peer_write(const char *comp, int32_t data, uint32_t sec, uint32_t nsec);
/* 1 when a sample was read into the out parameters, 0 when none. */
int peer_read(const char *comp, int32_t *data, uint32_t *sec, uint32_t *nsec);
/* PortService::connect between comp_a.port_a and comp_b.port_b with the
 * NULL-terminated key/value connector properties. 0 on RTC_OK, else the
 * ReturnCode_t (or < 0). The connector id goes to id_out. */
int peer_connect(const char *comp_a, const char *port_a, const char *comp_b,
                 const char *port_b, const char *const *props, char *id_out,
                 size_t id_size);
int peer_disconnect(const char *comp, const char *port, const char *id);
/* A property of the port's PortProfile ("" when unset, NULL on error). */
const char *peer_port_property(const char *comp, const char *port,
                               const char *key);

#ifdef __cplusplus
}
#endif

#endif
