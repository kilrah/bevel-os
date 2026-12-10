// Ethernet, Wi-Fi and HTTP(S) fetching.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum { NET_OFF = 0, NET_IDLE, NET_CONNECTING, NET_CONNECTED, NET_FAILED };
typedef struct {
    int state; char ssid[33]; char ip[16]; int rssi;        // Wi-Fi
    bool eth_present, eth_link; int eth_mbps; char eth_ip[16];
} net_status_t;
typedef struct { char ssid[33]; int8_t rssi; bool secure; } net_ap_t;

void net_boot(void);                                   // Ethernet up; Wi-Fi connects in the background if a network is saved
bool net_online(void);                                 // some link has an address
void net_summary(char *buf, int n);                    // one line for the System window
void clock_net_synced(void);                           // clock.c: the system time was just set from the network
bool net_start(void);                                  // bring the Wi-Fi radio up (idempotent)
void net_status(net_status_t *out);
int  net_scan(net_ap_t *out, int max);                 // blocks about 2 s; call from a worker task
void net_connect(const char *ssid, const char *password, bool save);
void net_disconnect(bool forget);
void net_reconnect(void);                              // connect again to the saved network after net_disconnect(false)
void net_eth_diag(char *buf, int n);                   // Ethernet counters and PHY registers, for the serial console
bool net_eth_advertise(int mbps);                      // test aid: negotiate again offering only 10 or 100 Mbit/s full duplex

// An HTTP(S) request (net.c). Follows redirects; waits for the whole answer. The answer's body and
// headers come from grow (realloc-like: old block, bytes to keep, new size; NULL: the system's PSRAM
// heap) and are released with release (NULL: free). status is the HTTP status, or a negative value:
// -1 no network, -2 connection failed, -3 too large, -4 cancelled, -5 no memory.
typedef struct {
    const char *method, *url, *headers;     // headers: "Name: value\r\n"..., or NULL
    const void *body; int body_len;
    int max_bytes, timeout_ms;              // 0: 4 MB, 12 s
    volatile int *cancel, *progress;
    void *(*grow)(void *old, size_t keep, size_t size);
    void (*release)(void *p);
    volatile int *abort;                    // like cancel, set by the OS: the program that asked is closing
} net_req_t;
typedef struct { int status; char *body; int len; char *headers; char type[96]; char url[512]; } net_resp_t;
int net_request(const net_req_t *r, net_resp_t *out);
const char *net_error_text(int code);

// Remote screen (remote.c): a web page on port 80 that shows the screen and takes mouse and keyboard.
void remote_set(bool on);                              // Settings switch; it starts once the network stack is up
bool remote_on(void);
bool remote_stats(uint64_t *cpu_us, uint32_t *mem_bytes);   // Tasks window: CPU time so far and memory; false while off
void remote_stack_ready(void);                         // net.c: the TCP/IP stack is running
