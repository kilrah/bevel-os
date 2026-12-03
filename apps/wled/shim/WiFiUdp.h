// UDP over the OS's sockets (bevel.h udp_*): WLED sync, E1.31, Art-Net, DDP and the like
#pragma once
#include "Arduino.h"

class WiFiUDP : public Stream {
public:
    ~WiFiUDP() override { stop(); }
    uint8_t begin(uint16_t port);
    uint8_t begin(IPAddress, uint16_t port) { return begin(port); }
    uint8_t beginMulticast(IPAddress group, uint16_t port);
    void stop();
    int parsePacket();
    int available() override { return _rx_len - _rx_pos; }
    int read() override { return _rx_pos < _rx_len ? _rx[_rx_pos++] : -1; }
    int read(unsigned char *buf, size_t len);
    int read(char *buf, size_t len) { return read((unsigned char *)buf, len); }
    int peek() override { return _rx_pos < _rx_len ? _rx[_rx_pos] : -1; }
    void flush() override { _rx_pos = _rx_len; }
    IPAddress remoteIP() { return IPAddress(_from_ip); }
    uint16_t remotePort() { return _from_port; }
    int beginPacket(IPAddress ip, uint16_t port);
    int beginPacket(const char *host, uint16_t port);
    int beginMulticastPacket() { return 0; }
    size_t write(uint8_t c) override { return write(&c, 1); }
    size_t write(const uint8_t *buf, size_t size) override;
    int endPacket();
private:
    int _sock = -1;
    uint8_t *_rx = nullptr, *_tx = nullptr;
    int _rx_len = 0, _rx_pos = 0, _tx_len = 0;
    uint32_t _from_ip = 0, _to_ip = 0;
    uint16_t _from_port = 0, _to_port = 0;
};
