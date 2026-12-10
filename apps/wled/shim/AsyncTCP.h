#pragma once
#include "Arduino.h"
class AsyncClient {
public:
    IPAddress remoteIP() const { return IPAddress(_ip); }
    uint16_t remotePort() const { return 0; }
    IPAddress localIP() const;
    uint32_t _ip = 0;
};
