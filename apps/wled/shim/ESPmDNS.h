#pragma once
#include "Arduino.h"
class MDNSResponder {
public:
    bool begin(const char *) { return false; }
    void end() {}
    void addService(const char *, const char *, uint16_t) {}
    void addServiceTxt(const char *, const char *, const char *, const char *) {}
    int queryService(const char *, const char *) { return 0; }
    IPAddress IP(int) { return IPAddress(); }
    IPAddress queryHost(const char *, uint32_t = 2000) { return IPAddress(); }
    IPAddress queryHost(const String &, uint32_t = 2000) { return IPAddress(); }
};
extern MDNSResponder MDNS;
