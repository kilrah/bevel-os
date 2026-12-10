// Arduino's String for WLED under Bevel OS (own implementation of the interface in shim/WString.h)
#include "Arduino.h"

static char *fmt_num(char *buf, unsigned long long v, bool neg, unsigned base)
{
    char tmp[70];
    int n = 0;
    if (base < 2 || base > 36) base = 10;
    do { unsigned d = v % base; tmp[n++] = d < 10 ? '0' + d : 'a' + d - 10; v /= base; } while (v);
    char *p = buf;
    if (neg) *p++ = '-';
    while (n) *p++ = tmp[--n];
    *p = 0;
    return buf;
}

String::String(const char *s) { if (s && *s) concat(s, strlen(s)); }
String::String(const char *s, unsigned len) { if (s) concat(s, len); }
String::String(const String &s) { concat(s.c_str(), s._len); }
String::String(String &&s) noexcept { move(s); }
String::String(char c) { concat(&c, 1); }
String::String(unsigned char v, unsigned char base) { char b[70]; concat(fmt_num(b, v, false, base)); }
String::String(int v, unsigned char base) { char b[70]; concat(base == 10 && v < 0 ? fmt_num(b, -(long long)v, true, 10) : fmt_num(b, (unsigned)v, false, base)); }
String::String(unsigned int v, unsigned char base) { char b[70]; concat(fmt_num(b, v, false, base)); }
String::String(long v, unsigned char base) { char b[70]; concat(base == 10 && v < 0 ? fmt_num(b, -(long long)v, true, 10) : fmt_num(b, (unsigned long)v, false, base)); }
String::String(unsigned long v, unsigned char base) { char b[70]; concat(fmt_num(b, v, false, base)); }
String::String(long long v, unsigned char base) { char b[70]; concat(base == 10 && v < 0 ? fmt_num(b, -(unsigned long long)v, true, 10) : fmt_num(b, (unsigned long long)v, false, base)); }
String::String(unsigned long long v, unsigned char base) { char b[70]; concat(fmt_num(b, v, false, base)); }
String::String(float v, unsigned int decimals) { char b[40]; snprintf(b, sizeof(b), "%.*f", (int)decimals, (double)v); concat(b); }
String::String(double v, unsigned int decimals) { char b[40]; snprintf(b, sizeof(b), "%.*f", (int)decimals, v); concat(b); }
String::~String() { free(_buf); }

void String::move(String &s)
{
    _buf = s._buf; _len = s._len; _cap = s._cap;
    s._buf = nullptr; s._len = s._cap = 0;
}

String &String::operator=(const String &s)
{
    if (this == &s) return *this;
    _len = 0;
    if (_buf) _buf[0] = 0;
    concat(s.c_str(), s._len);
    return *this;
}
String &String::operator=(String &&s) noexcept
{
    if (this != &s) { free(_buf); move(s); }
    return *this;
}
String &String::operator=(const char *s)
{
    if (s >= _buf && _buf && s < _buf + _cap) { String t(s); return *this = static_cast<String &&>(t); }
    _len = 0;
    if (_buf) _buf[0] = 0;
    if (s) concat(s, strlen(s));
    return *this;
}

bool String::reserve(unsigned size)
{
    if (size < _cap) return true;
    unsigned nc = _cap ? _cap : 16;
    while (nc <= size) nc *= 2;
    char *n = (char *)realloc(_buf, nc);
    if (!n) return false;
    if (!_buf) n[0] = 0;
    _buf = n;
    _cap = nc;
    return true;
}

bool String::concat(const char *s, unsigned len)
{
    if (!len) { if (!_buf) reserve(1); return true; }
    if (_buf && s >= _buf && s < _buf + _cap) {         // appending part of itself
        String t(s, len);
        return concat(t.c_str(), t._len);
    }
    if (!reserve(_len + len)) return false;
    memcpy(_buf + _len, s, len);
    _len += len;
    _buf[_len] = 0;
    return true;
}

int String::compareTo(const String &s) const { return strcmp(c_str(), s.c_str()); }
bool String::equalsIgnoreCase(const String &s) const { return _len == s._len && !strcasecmp(c_str(), s.c_str()); }

char &String::operator[](unsigned i)
{
    static char dummy;
    if (i >= _len) { dummy = 0; return dummy; }
    return _buf[i];
}

void String::getBytes(unsigned char *buf, unsigned size, unsigned index) const
{
    if (!size || !buf) return;
    if (index >= _len) { buf[0] = 0; return; }
    unsigned n = _len - index;
    if (n > size - 1) n = size - 1;
    memcpy(buf, c_str() + index, n);
    buf[n] = 0;
}

int String::indexOf(char c, unsigned from) const
{
    if (from >= _len) return -1;
    const char *p = strchr(c_str() + from, c);
    return p ? p - c_str() : -1;
}
int String::indexOf(const char *s, unsigned from) const
{
    if (from > _len || !s) return -1;
    const char *p = strstr(c_str() + from, s);
    return p ? p - c_str() : -1;
}
int String::lastIndexOf(char c) const { return lastIndexOf(c, _len ? _len - 1 : 0); }
int String::lastIndexOf(char c, unsigned from) const
{
    if (!_len) return -1;
    if (from >= _len) from = _len - 1;
    for (int i = from; i >= 0; i--) if (_buf[i] == c) return i;
    return -1;
}
int String::lastIndexOf(const String &s) const
{
    if (s._len > _len) return -1;
    for (int i = _len - s._len; i >= 0; i--) if (!strncmp(_buf + i, s.c_str(), s._len)) return i;
    return -1;
}

String String::substring(unsigned from, unsigned to) const
{
    if (from > to) std::swap(from, to);
    if (from >= _len) return String();
    if (to > _len) to = _len;
    return String(c_str() + from, to - from);
}

void String::replace(char a, char b) { for (unsigned i = 0; i < _len; i++) if (_buf[i] == a) _buf[i] = b; }
void String::replace(const String &a, const String &b)
{
    if (!a._len || !_len) return;
    String out;
    const char *p = c_str();
    for (;;) {
        const char *q = strstr(p, a.c_str());
        if (!q) { out.concat(p); break; }
        out.concat(p, q - p);
        out.concat(b);
        p = q + a._len;
    }
    *this = static_cast<String &&>(out);
}
void String::remove(unsigned index, unsigned count)
{
    if (index >= _len) return;
    if (count > _len - index) count = _len - index;
    memmove(_buf + index, _buf + index + count, _len - index - count + 1);
    _len -= count;
}
void String::toLowerCase() { for (unsigned i = 0; i < _len; i++) _buf[i] = tolower((unsigned char)_buf[i]); }
void String::toUpperCase() { for (unsigned i = 0; i < _len; i++) _buf[i] = toupper((unsigned char)_buf[i]); }
void String::trim()
{
    if (!_len) return;
    unsigned a = 0, b = _len;
    while (a < b && isspace((unsigned char)_buf[a])) a++;
    while (b > a && isspace((unsigned char)_buf[b - 1])) b--;
    memmove(_buf, _buf + a, b - a);
    _len = b - a;
    _buf[_len] = 0;
}
long String::toInt() const { return _len ? strtol(_buf, nullptr, 10) : 0; }
float String::toFloat() const { return _len ? (float)atof(_buf) : 0; }
double String::toDouble() const { return _len ? atof(_buf) : 0; }

String operator+(const String &a, const String &b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, const char *b) { String s(a); s.concat(b); return s; }
String operator+(const char *a, const String &b) { String s(a); s.concat(b); return s; }
String operator+(char a, const String &b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, char b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, int b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, unsigned b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, long b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, unsigned long b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, float b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, double b) { String s(a); s.concat(b); return s; }
String operator+(const String &a, const __FlashStringHelper *b) { String s(a); s.concat(b); return s; }
