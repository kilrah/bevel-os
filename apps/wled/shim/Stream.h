// Arduino's Stream
#pragma once
#include "Print.h"

class Stream : public Print {
public:
    virtual int available() = 0;
    virtual int read() = 0;
    virtual int peek() = 0;
    void setTimeout(unsigned long t) { _timeout = t; }
    unsigned long getTimeout() const { return _timeout; }
    virtual size_t readBytes(char *buf, size_t len)
    {
        size_t n = 0;
        while (n < len) { int c = read(); if (c < 0) break; buf[n++] = (char)c; }
        return n;
    }
    size_t readBytes(uint8_t *buf, size_t len) { return readBytes((char *)buf, len); }
    size_t readBytesUntil(char term, char *buf, size_t len)
    {
        size_t n = 0;
        while (n < len) { int c = read(); if (c < 0 || c == term) break; buf[n++] = (char)c; }
        return n;
    }
    String readStringUntil(char term)
    {
        String s;
        for (;;) { int c = read(); if (c < 0 || c == term) break; s += (char)c; }
        return s;
    }
    String readString() { String s; for (;;) { int c = read(); if (c < 0) break; s += (char)c; } return s; }
    bool find(const char *target)
    {
        size_t len = strlen(target), m = 0;
        if (!len) return true;
        for (;;) {
            int c = read();
            if (c < 0) return false;
            if (c == target[m]) { if (++m == len) return true; }
            else m = c == target[0] ? 1 : 0;
        }
    }
    bool find(char target) { char t[2] = {target, 0}; return find(t); }
    long parseInt() { return 0; }
protected:
    unsigned long _timeout = 1000;
};
