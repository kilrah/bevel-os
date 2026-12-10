// The network as WLED sees it: the board's address from the OS, UDP through the OS's sockets. Wi-Fi,
// Ethernet, mDNS and the access point are the OS's business and are not WLED's to set up.
#include "Arduino.h"
#include "WiFi.h"
#include "WiFiUdp.h"
#include "AsyncUDP.h"
#include "ESPmDNS.h"
#include "Wire.h"
#include "SPI.h"
#include "Update.h"
#include "AsyncTCP.h"
#include "lwip/dns.h"
#include "src/dependencies/network/Network.h"

WiFiClass WiFi;
NetworkClass Network;
MDNSResponder MDNS;
TwoWire Wire;
SPIClass SPI;
UpdateClass Update;

// ---------------------------------------------------------------- the board's address

static char s_ip[20];
static uint8_t s_mac[6];
static bool s_online;
static unsigned long s_addr_at;
static bool s_addr_valid;

static void refresh_addr()
{
    unsigned long now = millis();
    if (s_addr_valid && now - s_addr_at < 1000) return;
    s_addr_at = now;
    s_addr_valid = true;
    s_online = bv && bv->net_addr(s_ip, sizeof(s_ip), s_mac);
    if (!s_online) strcpy(s_ip, "0.0.0.0");
}

IPAddress NetworkClass::localIP() { refresh_addr(); IPAddress a; a.fromString(s_ip); return a; }
IPAddress NetworkClass::subnetMask() { return IPAddress(255, 255, 255, 0); }
IPAddress NetworkClass::gatewayIP() { return IPAddress(); }
void NetworkClass::localMAC(uint8_t *mac) { refresh_addr(); memcpy(mac, s_mac, 6); }
bool NetworkClass::isConnected() { refresh_addr(); return s_online; }
bool NetworkClass::isEthernet() { return false; }

wl_status_t WiFiClass::status() { refresh_addr(); return s_online ? WL_CONNECTED : WL_DISCONNECTED; }
IPAddress WiFiClass::localIP() { return Network.localIP(); }
String WiFiClass::macAddress()
{
    refresh_addr();
    char b[20];
    snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", s_mac[0], s_mac[1], s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
    return String(b);
}
uint8_t *WiFiClass::macAddress(uint8_t *mac) { refresh_addr(); memcpy(mac, s_mac, 6); return mac; }
int WiFiClass::hostByName(const char *host, IPAddress &result)
{
    return result.fromString(host) ? 1 : 0;    // names are not looked up (no DNS for programs yet)
}
IPAddress AsyncClient::localIP() const { return Network.localIP(); }

extern "C" err_t dns_gethostbyname(const char *hostname, ip_addr_t *addr, dns_found_callback found, void *arg)
{
    IPAddress a;
    if (a.fromString(hostname)) { addr->u_addr.ip4.addr = (uint32_t)a; return ERR_OK; }
    return ERR_ARG;
}

// ---------------------------------------------------------------- WiFiUDP

#define UDP_MAX 1500

uint8_t WiFiUDP::begin(uint16_t port)
{
    stop();
    if (!bv) return 0;
    _sock = bv->udp_open(port, 0);
    return _sock >= 0;
}

uint8_t WiFiUDP::beginMulticast(IPAddress group, uint16_t port)
{
    stop();
    if (!bv) return 0;
    _sock = bv->udp_open(port, (uint32_t)group);
    return _sock >= 0;
}

void WiFiUDP::stop()
{
    if (_sock >= 0 && bv) bv->udp_close(_sock);
    _sock = -1;
    free(_rx); _rx = nullptr;
    free(_tx); _tx = nullptr;
    _rx_len = _rx_pos = _tx_len = 0;
}

int WiFiUDP::parsePacket()
{
    if (_sock < 0) return 0;
    if (!_rx && !(_rx = (uint8_t *)malloc(UDP_MAX))) return 0;
    int n = bv->udp_recv(_sock, _rx, UDP_MAX, &_from_ip, &_from_port);
    _rx_len = n > 0 ? n : 0;
    _rx_pos = 0;
    return _rx_len;
}

int WiFiUDP::read(unsigned char *buf, size_t len)
{
    int n = _rx_len - _rx_pos;
    if (n <= 0) return 0;
    if ((size_t)n > len) n = len;
    memcpy(buf, _rx + _rx_pos, n);
    _rx_pos += n;
    return n;
}

int WiFiUDP::beginPacket(IPAddress ip, uint16_t port)
{
    if (_sock < 0) { _sock = bv ? bv->udp_open(0, 0) : -1; if (_sock < 0) return 0; }
    if (!_tx && !(_tx = (uint8_t *)malloc(UDP_MAX))) return 0;
    _to_ip = (uint32_t)ip;
    _to_port = port;
    _tx_len = 0;
    return 1;
}

int WiFiUDP::beginPacket(const char *host, uint16_t port)
{
    IPAddress a;
    if (!a.fromString(host)) return 0;
    return beginPacket(a, port);
}

size_t WiFiUDP::write(const uint8_t *buf, size_t size)
{
    if (!_tx) return 0;
    if (size > (size_t)(UDP_MAX - _tx_len)) size = UDP_MAX - _tx_len;
    memcpy(_tx + _tx_len, buf, size);
    _tx_len += size;
    return size;
}

int WiFiUDP::endPacket()
{
    if (_sock < 0 || !_tx) return 0;
    int r = bv->udp_send(_sock, _to_ip, _to_port, _tx, _tx_len);
    _tx_len = 0;
    return r == 0;
}

// ---------------------------------------------------------------- AsyncUDP, polled from the main loop

static AsyncUDP *s_async;   // every open one
static uint8_t s_pkt[UDP_MAX];

AsyncUDP::AsyncUDP() {}
AsyncUDP::~AsyncUDP() { close(); }

bool AsyncUDP::listen(uint16_t port)
{
    close();
    if (!bv || (_sock = bv->udp_open(port, 0)) < 0) return false;
    _port = port;
    _mc = false;
    _next = s_async;
    s_async = this;
    return true;
}

bool AsyncUDP::listenMulticast(const IPAddress &addr, uint16_t port, uint8_t)
{
    close();
    if (!bv || (_sock = bv->udp_open(port, (uint32_t)addr)) < 0) return false;
    _port = port;
    _mc = true;
    _next = s_async;
    s_async = this;
    return true;
}

void AsyncUDP::close()
{
    if (_sock < 0) return;
    bv->udp_close(_sock);
    _sock = -1;
    for (AsyncUDP **p = &s_async; *p; p = &(*p)->_next) if (*p == this) { *p = _next; break; }
}

void AsyncUDP::poll()
{
    for (int i = 0; i < 8 && _sock >= 0; i++) {     // a few packets a turn, so a flood cannot stall the loop
        uint32_t ip;
        uint16_t port;
        int n = bv->udp_recv(_sock, s_pkt, sizeof(s_pkt), &ip, &port);
        if (n <= 0) break;
        AsyncUDPPacket pk(s_pkt, n, ip, port, _port, _mc);
        if (_cb) _cb(pk);
    }
}

void bevel_udp_poll()
{
    for (AsyncUDP *u = s_async; u;) { AsyncUDP *n = u->_next; u->poll(); u = n; }
}
