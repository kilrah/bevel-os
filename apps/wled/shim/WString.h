// Arduino's String, as much of it as WLED uses (own implementation, WString.cpp)
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

class __FlashStringHelper;

class String {
public:
    String(const char *s = "");
    String(const char *s, unsigned len);
    String(const String &s);
    String(String &&s) noexcept;
    String(const __FlashStringHelper *s) : String(reinterpret_cast<const char *>(s)) {}
    explicit String(char c);
    explicit String(unsigned char v, unsigned char base = 10);
    explicit String(int v, unsigned char base = 10);
    explicit String(unsigned int v, unsigned char base = 10);
    explicit String(long v, unsigned char base = 10);
    explicit String(unsigned long v, unsigned char base = 10);
    explicit String(long long v, unsigned char base = 10);
    explicit String(unsigned long long v, unsigned char base = 10);
    explicit String(float v, unsigned int decimals = 2);
    explicit String(double v, unsigned int decimals = 2);
    ~String();

    String &operator=(const String &s);
    String &operator=(String &&s) noexcept;
    String &operator=(const char *s);
    String &operator=(const __FlashStringHelper *s) { return *this = reinterpret_cast<const char *>(s); }

    bool reserve(unsigned size);
    unsigned length() const { return _len; }
    bool isEmpty() const { return _len == 0; }
    const char *c_str() const { return _buf ? _buf : ""; }
    char *begin() { return _buf; }
    char *end() { return _buf + _len; }
    const char *begin() const { return c_str(); }
    const char *end() const { return c_str() + _len; }
    operator bool() const { return true; }

    bool concat(const char *s, unsigned len);
    bool concat(const char *s) { return s ? concat(s, strlen(s)) : false; }
    bool concat(const String &s) { return concat(s.c_str(), s._len); }
    bool concat(const __FlashStringHelper *s) { return concat(reinterpret_cast<const char *>(s)); }
    bool concat(char c) { return concat(&c, 1); }
    bool concat(unsigned char v) { return concat(String(v)); }
    bool concat(int v) { return concat(String(v)); }
    bool concat(unsigned int v) { return concat(String(v)); }
    bool concat(long v) { return concat(String(v)); }
    bool concat(unsigned long v) { return concat(String(v)); }
    bool concat(float v) { return concat(String(v)); }
    bool concat(double v) { return concat(String(v)); }
    template <typename T> String &operator+=(const T &v) { concat(v); return *this; }

    int compareTo(const String &s) const;
    bool equals(const String &s) const { return _len == s._len && compareTo(s) == 0; }
    bool equals(const char *s) const { return strcmp(c_str(), s ? s : "") == 0; }
    bool equalsIgnoreCase(const String &s) const;
    bool operator==(const String &s) const { return equals(s); }
    bool operator==(const char *s) const { return equals(s); }
    bool operator==(const __FlashStringHelper *s) const { return equals(reinterpret_cast<const char *>(s)); }
    bool operator!=(const String &s) const { return !equals(s); }
    bool operator!=(const char *s) const { return !equals(s); }
    bool operator<(const String &s) const { return compareTo(s) < 0; }
    bool operator>(const String &s) const { return compareTo(s) > 0; }
    bool startsWith(const String &s) const { return s._len <= _len && !strncmp(c_str(), s.c_str(), s._len); }
    bool startsWith(const String &s, unsigned offset) const { return offset + s._len <= _len && !strncmp(c_str() + offset, s.c_str(), s._len); }
    bool endsWith(const String &s) const { return s._len <= _len && !strcmp(c_str() + _len - s._len, s.c_str()); }

    char charAt(unsigned i) const { return i < _len ? _buf[i] : 0; }
    void setCharAt(unsigned i, char c) { if (i < _len) _buf[i] = c; }
    char operator[](unsigned i) const { return charAt(i); }
    char &operator[](unsigned i);
    void getBytes(unsigned char *buf, unsigned size, unsigned index = 0) const;
    void toCharArray(char *buf, unsigned size, unsigned index = 0) const { getBytes((unsigned char *)buf, size, index); }

    int indexOf(char c, unsigned from = 0) const;
    int indexOf(const char *s, unsigned from = 0) const;
    int indexOf(const String &s, unsigned from = 0) const { return indexOf(s.c_str(), from); }
    int indexOf(const __FlashStringHelper *s, unsigned from = 0) const { return indexOf(reinterpret_cast<const char *>(s), from); }
    int lastIndexOf(char c) const;
    int lastIndexOf(char c, unsigned from) const;
    int lastIndexOf(const String &s) const;
    String substring(unsigned from) const { return substring(from, _len); }
    String substring(unsigned from, unsigned to) const;

    void replace(char a, char b);
    void replace(const String &a, const String &b);
    void remove(unsigned index) { remove(index, (unsigned)-1); }
    void remove(unsigned index, unsigned count);
    void toLowerCase();
    void toUpperCase();
    void trim();

    long toInt() const;
    float toFloat() const;
    double toDouble() const;

private:
    char *_buf = nullptr;
    unsigned _len = 0, _cap = 0;
    void move(String &s);
};

String operator+(const String &a, const String &b);
String operator+(const String &a, const char *b);
String operator+(const char *a, const String &b);
String operator+(char a, const String &b);
String operator+(const String &a, char b);
String operator+(const String &a, int b);
String operator+(const String &a, unsigned b);
String operator+(const String &a, long b);
String operator+(const String &a, unsigned long b);
String operator+(const String &a, float b);
String operator+(const String &a, double b);
String operator+(const String &a, const __FlashStringHelper *b);

// ArduinoJson knows this name from Arduino's String concatenation
class StringSumHelper : public String {
public:
    StringSumHelper(const String &s) : String(s) {}
    StringSumHelper(const char *p) : String(p) {}
};
