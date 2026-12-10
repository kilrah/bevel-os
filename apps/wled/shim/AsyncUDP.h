// AsyncUDP (E1.31 / Art-Net receiver) over the OS's sockets: packets are delivered from the program's
// main loop (bevel_udp_poll in the glue), never from another thread.
#pragma once
#include "Arduino.h"

class AsyncUDPPacket {
public:
    AsyncUDPPacket(uint8_t *d, size_t l, uint32_t ip, uint16_t port, uint16_t local, bool mc) : _d(d), _l(l), _ip(ip), _port(port), _local(local), _mc(mc) {}
    uint16_t localPort() { return _local; }
    uint8_t *data() { return _d; }
    size_t length() { return _l; }
    IPAddress remoteIP() { return IPAddress(_ip); }
    uint16_t remotePort() { return _port; }
    bool isMulticast() { return _mc; }
    bool isBroadcast() { return false; }
private:
    uint8_t *_d; size_t _l; uint32_t _ip; uint16_t _port, _local; bool _mc;
};
typedef std::function<void(AsyncUDPPacket &packet)> AuPacketHandlerFunction;

class AsyncUDP {
public:
    AsyncUDP();
    ~AsyncUDP();
    bool listen(uint16_t port);
    bool listenMulticast(const IPAddress &addr, uint16_t port, uint8_t ttl = 1);
    void onPacket(AuPacketHandlerFunction cb) { _cb = cb; }
    void close();
    void poll();            // the glue's main loop calls this for every open AsyncUDP
    AsyncUDP *_next = nullptr;
private:
    int _sock = -1;
    uint16_t _port = 0;
    bool _mc = false;
    AuPacketHandlerFunction _cb;
};
