// The I2C bus is the system's (touch, codec, clock): programs have no access to it yet
#pragma once
#include "Arduino.h"
class TwoWire {
public:
    bool begin(int = -1, int = -1, uint32_t = 0) { return false; }
    void setClock(uint32_t) {}
    bool setPins(int, int) { return false; }
    void beginTransmission(uint8_t) {}
    uint8_t endTransmission(bool = true) { return 4; }
    uint8_t requestFrom(uint8_t, uint8_t) { return 0; }
    size_t write(uint8_t) { return 0; }
    int available() { return 0; }
    int read() { return -1; }
};
extern TwoWire Wire;
