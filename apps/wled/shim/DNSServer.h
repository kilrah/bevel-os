// No captive portal: the program never runs an access point
#pragma once
#include "Arduino.h"
enum class DNSReplyCode { NoError = 0 };
class DNSServer {
public:
    bool start(uint16_t, const char *, IPAddress) { return false; }
    void stop() {}
    void processNextRequest() {}
    void setErrorReplyCode(DNSReplyCode) {}
};
