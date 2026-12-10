// WLED's PolyBus (bus_wrapper.h) for Bevel OS. NeoPixelBus is not used: each digital bus keeps its
// pixels here and hands the encoded bytes to the OS, which sends them on one of its RMT channels
// (bevel.h led_open / led_write). Only one-wire chips are supported; the clocked (two-pin SPI) ones
// and the inverted-signal ones (TM1814, TM1829, TM1914) and SM16825 are not offered.
#pragma once
#include "Arduino.h"
#include "bus_manager.h"

#define I_NONE 0
// one per supported chip; odd numbers, as WLED expects of RMT types
#define I_BV_NEO_3    1   // WS2812 and the like, GRB
#define I_BV_NEO_4    3   // SK6812 RGBW
#define I_BV_400_3    5   // WS2811 at 400 kHz
#define I_BV_UCS_3    7   // UCS8903, 16 bits a colour
#define I_BV_UCS_4    9   // UCS8904, 16 bits a colour, RGBW
#define I_BV_APA106_3 11
#define I_BV_FW6_5    13  // FW1906, GRB + cold and warm white
#define I_BV_2805_5   15  // WS2805, GRB + warm and cold white

#ifndef RGBW32
#define RGBW32(r,g,b,w) (uint32_t((byte(w) << 24) | (byte(r) << 16) | (byte(g) << 8) | (byte(b))))
#endif

struct BvStrip {
    int strip = -1;          // the OS's strip number
    uint8_t type = I_NONE;
    uint8_t pin = 255;
    uint16_t len = 0;
    uint8_t *px = nullptr;   // 5 bytes a pixel: G R B W (in wire colour order) and the second white
    uint8_t *wire = nullptr; // the frame as it goes out
    int wireLen = 0;
};

class PolyBus {
  private:
    static bool _useParallelI2S;
    static uint8_t _rmtChannelsAssigned;
    static uint8_t _rmtChannel;
    static uint8_t _i2sChannelsAssigned;
    static uint8_t _parallelBusItype;
    static uint8_t _2PchannelsAssigned;

    static int bytesPerPixel(uint8_t t)
    {
        switch (t) {
            case I_BV_NEO_4: return 4;
            case I_BV_UCS_3: return 6;
            case I_BV_UCS_4: return 8;
            case I_BV_FW6_5: return 6;
            case I_BV_2805_5: return 5;
            default: return 3;
        }
    }
    static bv_led_timing_t timing(uint8_t t)
    {
        switch (t) {
            case I_BV_NEO_4: return {400, 850, 800, 450, 80};
            case I_BV_400_3: return {800, 1700, 1600, 900, 300};
            case I_BV_APA106_3: return {350, 1360, 1360, 350, 50};
            case I_BV_2805_5: return {300, 790, 790, 300, 300};
            default: return {400, 850, 800, 450, 300};
        }
    }

  public:
    static void setParallelI2S1Output(bool b = true) {}
    static bool isParallelI2S1Output() { return false; }

    static void begin(void *busPtr, uint8_t busType, uint8_t *pins, uint16_t clock_kHz) {}

    static void *create(uint8_t busType, uint8_t *pins, uint16_t len)
    {
        if (busType == I_NONE || !bv) return nullptr;
        BvStrip *s = new BvStrip;
        s->type = busType;
        s->pin = pins[0];
        s->len = len;
        s->px = (uint8_t *)calloc(len ? len : 1, 5);
        s->wireLen = len * bytesPerPixel(busType);
        s->wire = (uint8_t *)malloc(s->wireLen ? s->wireLen : 1);
        bv_led_timing_t t = timing(busType);
        s->strip = bv->led_open(s->pin, &t);
        if (!s->px || !s->wire || s->strip < 0) { cleanup(s, busType); return nullptr; }
        _rmtChannel++;
        return s;
    }

    static void show(void *busPtr, uint8_t busType, bool consistent = true)
    {
        BvStrip *s = static_cast<BvStrip *>(busPtr);
        if (!s || s->strip < 0) return;
        uint8_t *o = s->wire;
        const uint8_t *p = s->px;
        for (unsigned i = 0; i < s->len; i++, p += 5) {
            uint8_t G = p[0], R = p[1], B = p[2], W = p[3], W2 = p[4];
            switch (s->type) {
                case I_BV_NEO_4: *o++ = G; *o++ = R; *o++ = B; *o++ = W; break;
                case I_BV_UCS_3: *o++ = R; *o++ = R; *o++ = G; *o++ = G; *o++ = B; *o++ = B; break;   // x*257, big-endian
                case I_BV_UCS_4: *o++ = R; *o++ = R; *o++ = G; *o++ = G; *o++ = B; *o++ = B; *o++ = W; *o++ = W; break;
                case I_BV_FW6_5: *o++ = G; *o++ = R; *o++ = B; *o++ = W2; *o++ = W; *o++ = 0; break; // cold, warm, unused
                case I_BV_2805_5: *o++ = G; *o++ = R; *o++ = B; *o++ = W; *o++ = W2; break;            // warm, cold
                default: *o++ = G; *o++ = R; *o++ = B; break;
            }
        }
        bv->led_write(s->strip, s->wire, s->wireLen);
    }

    static bool canShow(void *busPtr, uint8_t busType)
    {
        BvStrip *s = static_cast<BvStrip *>(busPtr);
        return s && s->strip >= 0 && !bv->led_busy(s->strip);
    }

    [[gnu::hot]] static void setPixelColor(void *busPtr, uint8_t busType, uint16_t pix, uint32_t c, uint8_t co, uint16_t wwcw = 0)
    {
        BvStrip *s = static_cast<BvStrip *>(busPtr);
        if (!s || pix >= s->len) return;
        uint8_t r = c >> 16, g = c >> 8, b = c, w = c >> 24;
        uint8_t G, R, B, W;
        uint8_t cctWW = wwcw & 0xFF, cctCW = (wwcw >> 8) & 0xFF;
        switch (co & 0x0F) {
            default: G = g; R = r; B = b; break;   // GRB
            case 1: G = r; R = g; B = b; break;    // RGB
            case 2: G = b; R = r; B = g; break;    // BRG
            case 3: G = r; R = b; B = g; break;    // RBG
            case 4: G = b; R = g; B = r; break;    // BGR
            case 5: G = g; R = b; B = r; break;    // GBR
        }
        switch (co >> 4) {
            default: W = w; break;
            case 1: W = B; B = w; break;
            case 2: W = G; G = w; break;
            case 3: W = R; R = w; break;
            case 4: std::swap(cctWW, cctCW); W = w; break;
        }
        uint8_t *p = s->px + pix * 5;
        if (s->type == I_BV_FW6_5 || s->type == I_BV_2805_5) { W = cctWW; p[4] = cctCW; }
        p[0] = G; p[1] = R; p[2] = B; p[3] = W;
    }

    [[gnu::hot]] static uint32_t getPixelColor(void *busPtr, uint8_t busType, uint16_t pix, uint8_t co)
    {
        BvStrip *s = static_cast<BvStrip *>(busPtr);
        if (!s || pix >= s->len) return 0;
        const uint8_t *p = s->px + pix * 5;
        uint8_t G = p[0], R = p[1], B = p[2], W = p[3];
        if (s->type == I_BV_FW6_5 || s->type == I_BV_2805_5) W = max(p[3], p[4]);
        else if (s->type == I_BV_NEO_3 || s->type == I_BV_400_3 || s->type == I_BV_APA106_3 || s->type == I_BV_UCS_3) W = 0;
        uint8_t w = W;
        switch (co >> 4) {
            case 1: W = B; B = w; break;
            case 2: W = G; G = w; break;
            case 3: W = R; R = w; break;
        }
        switch (co & 0x0F) {
            default: return (W << 24) | (G << 8) | (R << 16) | B;
            case 1: return (W << 24) | (R << 8) | (G << 16) | B;
            case 2: return (W << 24) | (B << 8) | (R << 16) | G;
            case 3: return (W << 24) | (B << 8) | (G << 16) | R;
            case 4: return (W << 24) | (R << 8) | (B << 16) | G;
            case 5: return (W << 24) | (G << 8) | (B << 16) | R;
        }
    }

    static void cleanup(void *busPtr, uint8_t busType)
    {
        BvStrip *s = static_cast<BvStrip *>(busPtr);
        if (!s) return;
        if (s->strip >= 0) bv->led_close(s->strip);
        free(s->px);
        free(s->wire);
        delete s;
    }

    static unsigned getDataSize(void *busPtr, uint8_t busType)
    {
        BvStrip *s = static_cast<BvStrip *>(busPtr);
        return s ? s->len * 5 + s->wireLen : 0;
    }

    static unsigned memUsage(unsigned count, unsigned busType) { return count * (5 + bytesPerPixel(busType)); }

    static void resetChannelTracking()
    {
        _rmtChannelsAssigned = 0;
        _rmtChannel = 0;
        _i2sChannelsAssigned = 0;
        _2PchannelsAssigned = 0;
    }

    static uint8_t getI(uint8_t busType, const uint8_t *pins, uint8_t driverPreference)
    {
        if (!Bus::isDigital(busType) || Bus::is2Pin(busType)) return I_NONE;
        uint8_t t = I_NONE;
        switch (busType) {
            case TYPE_WS2812_1CH_X3:
            case TYPE_WS2812_RGB:
            case TYPE_WS2812_WWA: t = I_BV_NEO_3; break;
            case TYPE_SK6812_RGBW: t = I_BV_NEO_4; break;
            case TYPE_WS2811_400KHZ: t = I_BV_400_3; break;
            case TYPE_UCS8903: t = I_BV_UCS_3; break;
            case TYPE_UCS8904: t = I_BV_UCS_4; break;
            case TYPE_APA106: t = I_BV_APA106_3; break;
            case TYPE_FW1906: t = I_BV_FW6_5; break;
            case TYPE_WS2805: t = I_BV_2805_5; break;
            default: return I_NONE;
        }
        if (_rmtChannelsAssigned >= WLED_MAX_RMT_CHANNELS) return I_NONE;
        _rmtChannelsAssigned++;
        return t;
    }

    // the LED types this build can drive (BusDigital::getLEDTypes)
    static bool supported(uint8_t busType)
    {
        uint8_t pins[1] = {0};
        uint8_t saved = _rmtChannelsAssigned;
        _rmtChannelsAssigned = 0;
        bool ok = getI(busType, pins, 0) != I_NONE;
        _rmtChannelsAssigned = saved;
        return ok;
    }
};
