// lwIP's DNS, for WLED's AsyncDNS: answered through the OS (net.cpp)
#pragma once
#include <stdint.h>
typedef int8_t err_t;
#define ERR_OK 0
#define ERR_INPROGRESS -5
#define ERR_ARG -16
typedef struct { union { struct { uint32_t addr; } ip4; } u_addr; uint8_t type; } ip_addr_t;
typedef void (*dns_found_callback)(const char *name, const ip_addr_t *ipaddr, void *arg);
extern "C" err_t dns_gethostbyname(const char *hostname, ip_addr_t *addr, dns_found_callback found, void *arg);
