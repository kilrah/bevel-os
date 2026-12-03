#pragma once
#include "Arduino.h"
#define UPDATE_SIZE_UNKNOWN 0xFFFFFFFF
class UpdateClass { public: bool begin(size_t = 0) { return false; } size_t write(uint8_t *, size_t) { return 0; } bool end(bool = false) { return false; } bool hasError() { return true; } void abort() {} void printError(Print &) {} bool isRunning() { return false; } };
extern UpdateClass Update;
