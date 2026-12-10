// Serial: written lines go to the OS's serial log; nothing is ever received
#pragma once
#include "Stream.h"

class HardwareSerial : public Stream {
public:
    void begin(unsigned long, int = 0, int = -1, int = -1) {}
    void end() {}
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    size_t write(uint8_t c) override;
    size_t write(const uint8_t *buf, size_t size) override;
    using Print::write;
    void flush() override;
    void setDebugOutput(bool) {}
    void setRxBufferSize(size_t) {}
    operator bool() const { return true; }
    void updateBaudRate(unsigned long) {}
    unsigned long baudRate() { return 115200; }
};
extern HardwareSerial Serial;
#define SERIAL_8N1 0
