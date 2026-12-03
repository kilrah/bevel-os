// Arduino's Print, IPAddress and Serial for WLED under Bevel OS
#include "Arduino.h"

size_t Print::write(const uint8_t *buf, size_t size)
{
    size_t n = 0;
    while (size--) { if (!write(*buf++)) break; n++; }
    return n;
}

size_t Print::vprintf(const char *fmt, va_list ap)
{
    char small[128];
    va_list copy;
    va_copy(copy, ap);
    int len = vsnprintf(small, sizeof(small), fmt, copy);
    va_end(copy);
    if (len < 0) return 0;
    if (len < (int)sizeof(small)) return write((const uint8_t *)small, len);
    char *big = (char *)malloc(len + 1);
    if (!big) return 0;
    vsnprintf(big, len + 1, fmt, ap);
    size_t n = write((const uint8_t *)big, len);
    free(big);
    return n;
}

size_t Print::printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    size_t n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

size_t Print::printf_P(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    size_t n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

size_t Print::print(long v, int base) { return print(String(v, (unsigned char)base)); }
size_t Print::print(unsigned long v, int base) { return print(String(v, (unsigned char)base)); }
size_t Print::print(long long v, int base) { return print(String(v, (unsigned char)base)); }
size_t Print::print(unsigned long long v, int base) { return print(String(v, (unsigned char)base)); }
size_t Print::print(double v, int digits) { return print(String(v, (unsigned)digits)); }

// ---------------------------------------------------------------- IPAddress

const IPAddress INADDR_NONE(0, 0, 0, 0);

bool IPAddress::fromString(const char *s)
{
    unsigned v[4];
    int n = 0;
    if (!s || sscanf(s, "%u.%u.%u.%u%n", &v[0], &v[1], &v[2], &v[3], &n) != 4 || s[n]) return false;
    for (int i = 0; i < 4; i++) { if (v[i] > 255) return false; _a.bytes[i] = v[i]; }
    return true;
}

String IPAddress::toString() const
{
    char b[16];
    snprintf(b, sizeof(b), "%u.%u.%u.%u", _a.bytes[0], _a.bytes[1], _a.bytes[2], _a.bytes[3]);
    return String(b);
}

size_t IPAddress::printTo(Print &p) const { return p.print(toString()); }

// ---------------------------------------------------------------- Serial: lines to the OS's log

HardwareSerial Serial;
static char s_line[160];
static int s_line_len;

size_t HardwareSerial::write(uint8_t c)
{
    if (c == '\r') return 1;
    if (c == '\n' || s_line_len == (int)sizeof(s_line) - 1) {
        s_line[s_line_len] = 0;
        if (bv && s_line_len) bv->log(s_line);
        s_line_len = 0;
        if (c == '\n') return 1;
    }
    s_line[s_line_len++] = c;
    return 1;
}

size_t HardwareSerial::write(const uint8_t *buf, size_t size)
{
    for (size_t i = 0; i < size; i++) write(buf[i]);
    return size;
}

void HardwareSerial::flush() { if (s_line_len) write((uint8_t)'\n'); }
