// The ESP object: what WLED reports about the chip, answered for a program running under Bevel OS
#pragma once
#include <stdint.h>
#include <stddef.h>

class EspClass {
public:
    uint32_t getFreeHeap();
    uint32_t getHeapSize();
    uint32_t getMaxAllocHeap();
    uint32_t getMinFreeHeap() { return getFreeHeap(); }
    uint32_t getPsramSize();
    uint32_t getFreePsram();
    uint32_t getMaxAllocPsram() { return getFreePsram(); }
    const char *getChipModel() { return "ESP32-P4"; }
    uint8_t getChipRevision() { return 1; }
    uint8_t getChipCores() { return 2; }
    uint32_t getCpuFreqMHz() { return 360; }
    uint32_t getFlashChipSize() { return 16u << 20; }
    uint32_t getFlashChipSpeed() { return 80000000; }
    uint32_t getFlashChipId() { return 0; }
    uint32_t getFlashChipVendorId() { return 0; }
    int getFlashChipMode() { return 0; }
    const char *getSdkVersion() { return "Bevel OS"; }
    const char *getCoreVersion() { return "bevel"; }
    uint32_t getSketchSize() { return 0; }
    uint32_t getFreeSketchSpace() { return 0; }
    uint64_t getEfuseMac();
    void restart();
};
extern EspClass ESP;
