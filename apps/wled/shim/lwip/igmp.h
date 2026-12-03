#pragma once
#include "lwip/ip_addr.h"
// the OS joined the group when the socket was opened (udp_open); further groups are not joined
static inline int igmp_joingroup(const ip4_addr_t *, const ip4_addr_t *) { return 0; }
