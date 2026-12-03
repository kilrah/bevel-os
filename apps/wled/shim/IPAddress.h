// Arduino's IPAddress (IPv4 only)
#pragma once
#include <stdint.h>
#include "Print.h"

class IPAddress : public Printable {
public:
    IPAddress() { _a.dword = 0; }
    IPAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { _a.bytes[0] = a; _a.bytes[1] = b; _a.bytes[2] = c; _a.bytes[3] = d; }
    IPAddress(uint32_t a) { _a.dword = a; }
    IPAddress(const uint8_t *a) { memcpy(_a.bytes, a, 4); }
    operator uint32_t() const { return _a.dword; }
    bool operator==(const IPAddress &o) const { return _a.dword == o._a.dword; }
    bool operator!=(const IPAddress &o) const { return _a.dword != o._a.dword; }
    bool operator==(uint32_t o) const { return _a.dword == o; }
    uint8_t operator[](int i) const { return _a.bytes[i]; }
    uint8_t &operator[](int i) { return _a.bytes[i]; }
    IPAddress &operator=(uint32_t a) { _a.dword = a; return *this; }
    bool fromString(const char *s);
    bool fromString(const String &s) { return fromString(s.c_str()); }
    String toString() const;
    size_t printTo(Print &p) const override;
    bool isSet() const { return _a.dword != 0; }
private:
    union { uint8_t bytes[4]; uint32_t dword; } _a;
};

extern const IPAddress INADDR_NONE;
