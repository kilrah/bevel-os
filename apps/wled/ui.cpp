// WLED as a Bevel OS program: the main loop, and the window.
//
// The window shows a control page drawn natively (in the true-colour layer, with the system's UI
// font): power and brightness, a colour wheel for the selected
// segments' three colours, the effect and palette lists with the effect's own sliders, the presets,
// the LEDs as they are now, and the first output's pin, length and chip type. View > Web page shows
// instead WLED's own web page, the one it serves on port 8080, drawn by the page engine library
// (/System/Web.lib, apps/web/web_view.h), which is loaded only then; the page's requests go straight
// to WLED's handlers (bevel_http_local), not through the network.
#include "wled.h"
#include "../app_font.h"
#include "web_lib.h"

extern bool bevelRestartRequested;
void bevel_http_poll();
void bevel_udp_poll();
int bevel_http_port();
bool bevel_http_local(const char *path, const char *method, const char *ctype, const char *body, int len, web_answer_t *a);

static const int W = 800, H = 500;
static uint16_t *fb;

// ---------------------------------------------------------------- drawing

#define C(r, g, b) BV_RGB565(r, g, b)
static const uint16_t K_BG = C(17, 17, 17), K_PANEL = C(34, 34, 34), K_ROW = C(51, 51, 51), K_SEL = C(85, 85, 85);
static const uint16_t K_TEXT = C(238, 238, 238), K_DIM = C(150, 150, 150), K_ACCENT = C(255, 160, 0), K_FAINT = C(68, 68, 68);

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline uint16_t rgb565(uint32_t c) { return C(R(c), G(c), B(c)); }

static void fill(int x, int y, int w, int h, uint16_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++) {
        uint16_t *p = fb + (y + j) * W + x;
        for (int i = 0; i < w; i++) p[i] = c;
    }
}

static void frame(int x, int y, int w, int h, uint16_t c)
{
    fill(x, y, w, 1, c);
    fill(x, y + h - 1, w, 1, c);
    fill(x, y, 1, h, c);
    fill(x + w - 1, y, 1, h, c);
}

// a box with its corners cut, the nearest the font's scale allows to WLED's round buttons
static void pill(int x, int y, int w, int h, uint16_t c)
{
    fill(x + 2, y, w - 4, h, c);
    fill(x, y + 2, 2, h - 4, c);
    fill(x + w - 2, y + 2, 2, h - 4, c);
    fill(x + 1, y + 1, 1, h - 2, c);
    fill(x + w - 2, y + 1, 1, h - 2, c);
}

static int glyph_at(const char *s, int i, int *bytes)
{
    unsigned char c = (unsigned char)s[i];
    unsigned cp = c;
    *bytes = 1;
    if (c >= 0x80) {
        if ((c & 0xE0) == 0xC0 && s[i + 1]) { cp = (c & 0x1F) << 6 | ((unsigned char)s[i + 1] & 0x3F); *bytes = 2; }
        else { cp = 256; if ((c & 0xF0) == 0xE0 && s[i + 1] && s[i + 2]) *bytes = 3; else if ((c & 0xF8) == 0xF0 && s[i + 1] && s[i + 2] && s[i + 3]) *bytes = 4; }
    }
    int g = cp < 256 ? app_font_index[cp] : 255;
    return g == 255 ? app_font_index['?'] : g;
}

static int text_w(const char *s)
{
    int w = 0;
    for (int i = 0; s[i];) { int b; w += app_font_adv[glyph_at(s, i, &b)]; i += b; }
    return w;
}

// text clipped to [x, x1): returns the advance
static int text_clip(int x, int y, const char *s, uint16_t c, int x1)
{
    int x0 = x;
    if (x1 > W) x1 = W;
    for (int i = 0; s[i];) {
        int b, g = glyph_at(s, i, &b);
        int adv = app_font_adv[g];
        if (x + adv > x1) break;
        for (int r = 0; r < APP_FONT_H; r++) {
            uint16_t bits = app_font_rows[g][r];
            if (!bits || y + r < 0 || y + r >= H) continue;
            for (int k = 0; k < 16 && bits; k++, bits <<= 1)
                if ((bits & 0x8000) && x + k >= 0) fb[(y + r) * W + x + k] = c;
        }
        x += adv;
        i += b;
    }
    return x - x0;
}
static int text(int x, int y, const char *s, uint16_t c) { return text_clip(x, y, s, c, W); }
static int text_bold(int x, int y, const char *s, uint16_t c) { text(x + 1, y, s, c); return text(x, y, s, c) + 1; }
static void text_center(int x, int y, int w, const char *s, uint16_t c, bool bold = false)
{
    int tw = text_w(s) + (bold ? 1 : 0);
    if (bold) text_bold(x + (w - tw) / 2, y, s, c); else text(x + (w - tw) / 2, y, s, c);
}

// ---------------------------------------------------------------- colours

static void hsv_to_rgb(int h, int s, int v, uint8_t *r, uint8_t *g, uint8_t *b)    // h 0..1535, s, v 0..255
{
    int region = h / 256, f = h % 256;
    int p = v * (255 - s) / 255, q = v * (255 - s * f / 255) / 255, t = v * (255 - s * (255 - f) / 255) / 255;
    switch (region) {
    case 0: *r = v; *g = t; *b = p; break;
    case 1: *r = q; *g = v; *b = p; break;
    case 2: *r = p; *g = v; *b = t; break;
    case 3: *r = p; *g = q; *b = v; break;
    case 4: *r = t; *g = p; *b = v; break;
    default: *r = v; *g = p; *b = q; break;
    }
}

static void rgb_to_hsv(uint8_t r, uint8_t g, uint8_t b, int *h, int *s, int *v)
{
    int mx = max(r, max(g, b)), mn = min(r, min(g, b)), d = mx - mn;
    *v = mx;
    *s = mx ? d * 255 / mx : 0;
    if (!d) { *h = 0; return; }
    int hh;
    if (mx == r) hh = (g - b) * 256 / d;
    else if (mx == g) hh = 512 + (b - r) * 256 / d;
    else hh = 1024 + (r - g) * 256 / d;
    if (hh < 0) hh += 1536;
    *h = hh % 1536;
}

// ---------------------------------------------------------------- layout

struct Rect { int x, y, w, h; bool in(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; } };

static const int WHEEL_R = 95;
static const Rect R_POWER = {10, 8, 34, 28}, R_BRI = {120, 14, 250, 16};
static const Rect R_WHEEL = {20, 54, WHEEL_R * 2 + 1, WHEEL_R * 2 + 1};
static const Rect R_VAL = {20, 256, 191, 14}, R_WHITE = {20, 280, 191, 14};
static const Rect R_SLOT[3] = {{20, 306, 59, 24}, {86, 306, 59, 24}, {152, 306, 59, 24}};
static const int SW_Y = 340, SW_N = 10;
static const Rect R_FX = {236, 72, 270, 288}, R_SX = {236, 386, 270, 14}, R_IX = {236, 418, 270, 14};
static const Rect R_PAL = {520, 72, 270, 162}, R_PS = {520, 262, 270, 170};
static const Rect R_LEDS = {10, 444, 780, 14};
static const int OUT_Y = 468;
static const Rect R_PIN_L = {70, OUT_Y, 20, 22}, R_PIN_R = {146, OUT_Y, 20, 22};
static const Rect R_CNT_L = {232, OUT_Y, 20, 22}, R_CNT_R = {300, OUT_Y, 20, 22};
static const Rect R_TYP_L = {370, OUT_Y, 20, 22}, R_TYP_R = {544, OUT_Y, 20, 22};
static const Rect R_APPLY = {580, OUT_Y, 80, 22};
static const int ROW_H = 18;

static const uint32_t swatches[SW_N] = {0xFF0000, 0xFFA000, 0xFFC800, 0xFFE0A0, 0xFFFFFF, 0x000000, 0xFF00FF, 0x0000FF, 0x00FFC8, 0x08FF00};

// ---------------------------------------------------------------- what the lists hold

struct Item { int id; const char *name; };
static Item *fx_items, *pal_items;
static int fx_n, pal_n;
static struct { int id; char name[40]; } presets[100];
static int ps_n;
static unsigned long ps_loaded = ~0UL;
static int fx_top, pal_top, ps_top;
static uint16_t *wheel;     // the colour wheel at full value, 0 outside it

static char *dup_name(const char *s, int n)
{
    char *d = (char *)malloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static void build_lists()
{
    // effects by name, Solid first, as WLED's page has them
    int n = strip.getModeCount();
    fx_items = (Item *)malloc(sizeof(Item) * n);
    for (int i = 0; i < n; i++) {
        const char *d = strip.getModeData(i);
        if (!d || !strncmp(d, "RSVD", 4)) continue;
        const char *at = strchr(d, '@');
        fx_items[fx_n++] = {i, dup_name(d, at ? (int)(at - d) : (int)strlen(d))};
    }
    std::sort(fx_items + 1, fx_items + fx_n, [](const Item &a, const Item &b) { return strcasecmp(a.name, b.name) < 0; });
    // palettes, in WLED's order: the names are a JSON array of strings
    int total = getPaletteCount();
    pal_items = (Item *)malloc(sizeof(Item) * total);
    for (const char *p = JSON_palette_names; *p && pal_n < total; p++) {
        if (*p != '"') continue;
        const char *e = strchr(p + 1, '"');
        if (!e) break;
        pal_items[pal_n] = {pal_n, dup_name(p + 1, (int)(e - p - 1))};
        pal_n++;
        p = e;
    }
    for (int i = pal_n; i < total; i++) {
        char b[24];
        snprintf(b, sizeof(b), "~ Custom %d ~", i - pal_n + 1);
        pal_items[i] = {255 - (i - pal_n), dup_name(b, strlen(b))};   // custom palettes count down from 255
    }
    pal_n = total;
    // the wheel
    wheel = (uint16_t *)malloc(R_WHEEL.w * R_WHEEL.h * 2);
    for (int y = 0; y < R_WHEEL.h; y++)
        for (int x = 0; x < R_WHEEL.w; x++) {
            int dx = x - WHEEL_R, dy = y - WHEEL_R;
            float r = sqrtf((float)(dx * dx + dy * dy));
            uint16_t c = 0;
            if (r <= WHEEL_R + 0.5f) {
                float a = atan2_t((float)dy, (float)dx);    // -pi..pi, 0 = right
                int h = (int)((a < 0 ? a + 2 * M_PI : a) * 1536.0f / (2 * M_PI)) % 1536;
                uint8_t cr, cg, cb;
                hsv_to_rgb(h, clampi((int)(r * 255 / WHEEL_R), 0, 255), 255, &cr, &cg, &cb);
                c = C(cr, cg, cb);
                if (!c) c = 1;
            }
            wheel[y * R_WHEEL.w + x] = c;
        }
}

// presets.json: {"0":{},"1":{"n":"Name",...},...}, read once each time WLED changes it
static void load_presets()
{
    if (ps_loaded == presetsModifiedTime) return;
    ps_loaded = presetsModifiedTime;
    ps_n = 0;
    File f = WLED_FS.open("/presets.json", "r");
    if (!f) return;
    size_t size = f.size();
    char *buf = (char *)malloc(size + 1);
    if (!buf) return;
    size = f.read((uint8_t *)buf, size);
    buf[size] = 0;
    f.close();
    // walk it: a key at depth 1 is a preset's number, "n" at depth 2 its name
    int depth = 0, id = -1;
    bool key = true;
    for (char *p = buf; *p && ps_n < (int)(sizeof(presets) / sizeof(presets[0])); p++) {
        if (*p == '{' || *p == '[') { depth++; key = true; continue; }
        if (*p == '}' || *p == ']') { depth--; continue; }
        if (*p == ',') { key = true; continue; }
        if (*p == ':') { key = false; continue; }
        if (*p != '"') continue;
        char *s = p + 1, *e = s;
        while (*e && *e != '"') { if (*e == '\\' && e[1]) e++; e++; }
        if (!*e) break;
        if (depth == 1 && key) id = atoi(s);
        else if (depth == 2 && key && e - s == 1 && *s == 'n' && id > 0) {
            char *v = strchr(e + 1, '"');
            if (v) {
                char *ve = v + 1;
                while (*ve && *ve != '"') { if (*ve == '\\' && ve[1]) ve++; ve++; }
                presets[ps_n].id = id;
                snprintf(presets[ps_n].name, sizeof(presets[ps_n].name), "%.*s", (int)(ve - v - 1), v + 1);
                ps_n++;
                e = ve;
                key = false;
            }
        }
        p = e;
    }
    free(buf);
    std::sort(presets, presets + ps_n, [](const decltype(presets[0]) &a, const decltype(presets[0]) &b) { return a.id < b.id; });
}

// ---------------------------------------------------------------- the output being set up

static const struct { uint8_t type; const char *name; } out_types[] = {
    {TYPE_WS2812_RGB, "WS281x RGB"}, {TYPE_SK6812_RGBW, "SK6812/WS2814 RGBW"}, {TYPE_WS2812_1CH_X3, "WS2811 White"},
    {TYPE_WS2812_WWA, "WS281x WWA"}, {TYPE_WS2811_400KHZ, "400kHz RGB"},
    {TYPE_UCS8903, "UCS8903 RGB"}, {TYPE_UCS8904, "UCS8904 RGBW"}, {TYPE_APA106, "APA106/PL9823 RGB"},
    {TYPE_FW1906, "FW1906 RGBCCT"}, {TYPE_WS2805, "WS2805 RGBCCT"},
};
#define N_TYPES ((int)(sizeof(out_types) / sizeof(out_types[0])))
static int out_pin = -1, out_count = 30, out_type = 0;
static bool out_dirty;      // edited and not applied

static void out_from_bus()
{
    const Bus *bus = BusManager::getNumBusses() ? BusManager::getBus(0) : nullptr;
    if (!bus) return;
    uint8_t pins[5];
    if (bus->getPins(pins)) out_pin = pins[0];
    out_count = bus->getLength();
    out_type = 0;
    for (int i = 0; i < N_TYPES; i++) if (out_types[i].type == (bus->getType() & 0x7F)) out_type = i;
    out_dirty = false;
}

// the header pins a strip can be put on: free ones, and the one it has
static int usable_pins(int *out, int max)
{
    bv_pin_t pins[32];
    int n = bv->pin_list(pins, 32), k = 0;
    for (int i = 0; i < n && k < max; i++)
        if (pins[i].state == BV_PIN_FREE || pins[i].gpio == out_pin) out[k++] = pins[i].gpio;
    std::sort(out, out + k);
    return k;
}

static void out_apply()
{
    const Bus *b0 = BusManager::getNumBusses() ? BusManager::getBus(0) : nullptr;
    uint8_t pins[5] = {(uint8_t)out_pin, 255, 255, 255, 255};
    if (b0)
        busConfigs.emplace_back(out_types[out_type].type, pins, b0->getStart(), out_count, b0->getColorOrder(), b0->isReversed(),
                                b0->skippedLeds(), b0->getAutoWhiteMode(), b0->getFrequency(), b0->getLEDCurrent(),
                                b0->getMaxCurrent(), 0, b0->getCustomText());
    else
        busConfigs.emplace_back(out_types[out_type].type, pins, 0, out_count);
    for (size_t s = 1; s < BusManager::getNumBusses(); s++) {   // the other outputs as they are
        const Bus *b = BusManager::getBus(s);
        uint8_t p[5] = {255, 255, 255, 255, 255};
        b->getPins(p);
        busConfigs.emplace_back(b->getType() | (b->isOffRefreshRequired() << 7), p, b->getStart(), b->getLength(), b->getColorOrder(),
                                b->isReversed(), b->skippedLeds(), b->getAutoWhiteMode(), b->getFrequency(), b->getLEDCurrent(),
                                b->getMaxCurrent(), b->getDriverType(), b->getCustomText());
    }
    doInitBusses = true;        // WLED::loop() rebuilds the outputs and saves the configuration
    out_dirty = false;
}

// ---------------------------------------------------------------- the state, changed

static int slot;            // the colour the wheel edits: 0 primary, 1 secondary, 2 tertiary
static uint32_t slot_color() { return strip.getMainSegment().colors[slot]; }

template <typename F> static void each_selected(F fn)
{
    for (unsigned i = 0; i < strip.getSegmentsNum(); i++) {
        Segment &seg = strip.getSegment(i);
        if (seg.isActive() && seg.isSelected()) fn(seg);
    }
    stateChanged = true;
    stateUpdated(CALL_MODE_DIRECT_CHANGE);
}

static void set_color(uint32_t c) { each_selected([&](Segment &s) { s.setColor(slot, c); }); }
static void set_brightness(int v) { bri = v; stateUpdated(CALL_MODE_DIRECT_CHANGE); }

// the effect's slider labels ("@Speed,Intensity;..."): "" if it has none, "!" for the usual names
static void fx_label(int which, char *out, int n)
{
    const char *d = strip.getModeData(strip.getMainSegment().mode);
    const char *at = d ? strchr(d, '@') : nullptr;
    const char *dflt = which ? "Effect intensity" : "Effect speed";
    if (!at) { out[0] = 0; return; }     // Solid: nothing to set
    const char *p = at + 1;
    for (int i = 0; i < which && *p && *p != ';'; i++) { while (*p && *p != ',' && *p != ';') p++; if (*p == ',') p++; }
    const char *e = p;
    while (*e && *e != ',' && *e != ';') e++;
    if (e == p || (which && *p == ';')) { out[0] = 0; return; }
    if (*p == '!') { snprintf(out, n, "%s", dflt); return; }
    snprintf(out, n, "%.*s", (int)(e - p), p);
}

// ---------------------------------------------------------------- drawing it

static void slider(const Rect &r, int v, uint16_t lo, uint16_t hi, const char *label)
{
    if (label) text(r.x, r.y - 14, label, K_DIM);
    int ty = r.y + r.h / 2 - 2;
    int kx = r.x + v * (r.w - 1) / 255;
    for (int x = r.x; x < r.x + r.w; x++) {
        int t = (x - r.x) * 256 / r.w;
        uint16_t c = lo == hi ? (x <= kx ? lo : K_FAINT) :
            C(((lo >> 11) * 8 * (256 - t) + (hi >> 11) * 8 * t) >> 8, (((lo >> 5) & 63) * 4 * (256 - t) + ((hi >> 5) & 63) * 4 * t) >> 8,
              ((lo & 31) * 8 * (256 - t) + (hi & 31) * 8 * t) >> 8);
        fill(x, ty, 1, 5, c);
    }
    fill(kx - 5, r.y + 1, 11, r.h - 2, K_TEXT);
    frame(kx - 5, r.y + 1, 11, r.h - 2, K_BG);
}

static void list(const Rect &r, const char *title, int n, int top, const char *(*name)(int), bool (*current)(int))
{
    text_bold(r.x, r.y - 18, title, K_TEXT);
    fill(r.x, r.y, r.w, r.h, K_PANEL);
    int rows = r.h / ROW_H;
    for (int i = 0; i < rows && top + i < n; i++) {
        int y = r.y + i * ROW_H;
        bool cur = current(top + i);
        if (cur) fill(r.x + 2, y + 1, r.w - 14, ROW_H - 2, K_SEL);
        text_clip(r.x + 8, y + 3, name(top + i), cur ? K_ACCENT : K_TEXT, r.x + r.w - 14);
    }
    // the scroll bar
    fill(r.x + r.w - 8, r.y + 2, 6, r.h - 4, K_ROW);
    if (n > rows) {
        int th = max(12, (r.h - 4) * rows / n), ty = r.y + 2 + (r.h - 4 - th) * top / (n - rows);
        fill(r.x + r.w - 8, ty, 6, th, K_DIM);
    }
}

static const char *fx_name(int i) { return fx_items[i].name; }
static bool fx_cur(int i) { return fx_items[i].id == strip.getMainSegment().mode; }
static const char *pal_name(int i) { return pal_items[i].name; }
static bool pal_cur(int i) { return pal_items[i].id == strip.getMainSegment().palette; }
static const char *ps_name(int i) { return presets[i].name; }
static bool ps_cur(int i) { return presets[i].id == currentPreset; }

static void arrow_button(const Rect &r, bool right)
{
    pill(r.x, r.y, r.w, r.h, K_ROW);
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    for (int i = 0; i < 5; i++) fill(right ? cx - 2 + i : cx + 2 - i, cy - 4 + i, 1, 9 - 2 * i, K_TEXT);
}

static void draw_leds()
{
    fill(R_LEDS.x, R_LEDS.y, R_LEDS.w, R_LEDS.h, K_BG);
    unsigned n = strip.getLengthTotal();
    if (!n) return;
    // one cell per LED when they fit, else each cell shows the LED at its middle
    int cells = min((int)n, R_LEDS.w / 3), cw = R_LEDS.w / cells;
    for (int i = 0; i < cells; i++) {
        uint32_t c = strip.getPixelColor((unsigned)((i * 2 + 1) * n / (cells * 2)));
        fill(R_LEDS.x + i * cw, R_LEDS.y, cw - (cw > 3 ? 1 : 0), R_LEDS.h, rgb565(c));
    }
}

static void draw()
{
    fill(0, 0, W, H, K_BG);
    // the top bar: power, brightness, the address of the web page
    fill(0, 0, W, 44, K_PANEL);
    pill(R_POWER.x, R_POWER.y, R_POWER.w, R_POWER.h, bri ? K_ACCENT : K_ROW);
    {   // the power symbol
        int cx = R_POWER.x + R_POWER.w / 2, cy = R_POWER.y + R_POWER.h / 2 + 1;
        uint16_t ic = bri ? K_BG : K_TEXT;
        for (int a = 0; a < 360; a += 4) {
            if (a > 240 && a < 300) continue;
            float rad = a * (float)M_PI / 180;
            fill(cx + (int)(7 * cos_t(rad)), cy + (int)(7 * sin_t(rad)), 2, 2, ic);
        }
        fill(cx, cy - 10, 2, 9, ic);
    }
    text(56, 16, "Brightness", K_DIM);
    slider(R_BRI, bri ? bri : briLast, K_ACCENT, K_ACCENT, nullptr);
    char line[120], ip[20];
    uint8_t mac[6];
    if (bv->net_addr(ip, sizeof(ip), mac) && bevel_http_port()) snprintf(line, sizeof(line), "Web page: http://%s:%d/", ip, bevel_http_port());
    else snprintf(line, sizeof(line), "No network: the web page is not reachable");
    text(W - 10 - text_w(line), 16, line, K_DIM);

    // colours
    for (int y = 0; y < R_WHEEL.h; y++) {
        const uint16_t *src = wheel + y * R_WHEEL.w;
        uint16_t *dst = fb + (R_WHEEL.y + y) * W + R_WHEEL.x;
        for (int x = 0; x < R_WHEEL.w; x++) if (src[x]) dst[x] = src[x];
    }
    uint32_t c = slot_color();
    int h, s, v;
    rgb_to_hsv(R(c), G(c), B(c), &h, &s, &v);
    {
        float a = h * 2 * (float)M_PI / 1536, rr = s * WHEEL_R / 255.0f;
        int mx = R_WHEEL.x + WHEEL_R + (int)(rr * cos_t(a)), my = R_WHEEL.y + WHEEL_R + (int)(rr * sin_t(a));
        frame(mx - 5, my - 5, 11, 11, K_BG);
        frame(mx - 4, my - 4, 9, 9, K_TEXT);
    }
    uint8_t fr, fg, fbl;
    hsv_to_rgb(h, s, 255, &fr, &fg, &fbl);
    slider(R_VAL, v, C(0, 0, 0), C(fr, fg, fbl), "Value");
    if (strip.hasWhiteChannel()) slider(R_WHITE, W(c), C(0, 0, 0), C(255, 255, 255), "White");
    for (int i = 0; i < 3; i++) {
        const Rect &r = R_SLOT[i];
        uint32_t sc = strip.getMainSegment().colors[i];
        pill(r.x, r.y, r.w, r.h, i == slot ? K_ACCENT : K_ROW);
        fill(r.x + 3, r.y + 3, r.w - 6, r.h - 6, rgb565(sc));
        static const char *const nums[] = {"1", "2", "3"};
        uint16_t ink = (R(sc) + G(sc) * 2 + B(sc)) > 500 ? K_BG : K_TEXT;
        text_center(r.x, r.y + 6, r.w, nums[i], ink, true);
    }
    for (int i = 0; i < SW_N; i++) {
        int x = 20 + (i % 5) * 39, y = SW_Y + (i / 5) * 30;
        fill(x, y, 32, 24, rgb565(swatches[i]));
        frame(x, y, 32, 24, K_FAINT);
    }

    // effect, palette, presets
    list(R_FX, "Effect mode", fx_n, fx_top, fx_name, fx_cur);
    char lab[40];
    fx_label(0, lab, sizeof(lab));
    if (lab[0]) slider(R_SX, strip.getMainSegment().speed, K_DIM, K_DIM, lab);
    fx_label(1, lab, sizeof(lab));
    if (lab[0]) slider(R_IX, strip.getMainSegment().intensity, K_DIM, K_DIM, lab);
    list(R_PAL, "Color palette", pal_n, pal_top, pal_name, pal_cur);
    list(R_PS, "Presets", ps_n, ps_top, ps_name, ps_cur);
    if (!ps_n) text_center(R_PS.x, R_PS.y + 40, R_PS.w - 10, "No presets yet: save some in the web page", K_DIM);

    // the LEDs, and the first output
    draw_leds();
    text(10, OUT_Y + 5, "Output:", K_DIM);
    arrow_button(R_PIN_L, false);
    snprintf(line, sizeof(line), "GPIO%d", out_pin);
    text_center(R_PIN_L.x + R_PIN_L.w, OUT_Y + 5, R_PIN_R.x - R_PIN_L.x - R_PIN_L.w, line, K_TEXT);
    arrow_button(R_PIN_R, true);
    arrow_button(R_CNT_L, false);
    snprintf(line, sizeof(line), "%d", out_count);
    text_center(R_CNT_L.x + R_CNT_L.w, OUT_Y + 5, R_CNT_R.x - R_CNT_L.x - R_CNT_L.w, line, K_TEXT);
    arrow_button(R_CNT_R, true);
    text(R_CNT_R.x + R_CNT_R.w + 6, OUT_Y + 5, "LEDs", K_DIM);
    arrow_button(R_TYP_L, false);
    text_center(R_TYP_L.x + R_TYP_L.w, OUT_Y + 5, R_TYP_R.x - R_TYP_L.x - R_TYP_L.w, out_types[out_type].name, K_TEXT);
    arrow_button(R_TYP_R, true);
    pill(R_APPLY.x, R_APPLY.y, R_APPLY.w, R_APPLY.h, out_dirty ? K_ACCENT : K_ROW);
    text_center(R_APPLY.x, OUT_Y + 5, R_APPLY.w, "Apply", out_dirty ? K_BG : K_DIM, true);
    snprintf(line, sizeof(line), "%u LEDs, %u fps", strip.getLengthTotal(), strip.getFps());
    text(W - 10 - text_w(line), OUT_Y + 5, line, K_DIM);
    bv->flush16();
}

// ---------------------------------------------------------------- input

enum { D_NONE, D_BRI, D_WHEEL, D_VAL, D_WHITE, D_SX, D_IX };
static int drag = D_NONE;

static int slider_value(const Rect &r, int x) { return clampi((x - r.x) * 255 / (r.w - 1), 0, 255); }

static void drag_to(int x, int y)
{
    uint32_t c = slot_color();
    int h, s, v;
    rgb_to_hsv(R(c), G(c), B(c), &h, &s, &v);
    switch (drag) {
    case D_BRI: set_brightness(max(1, slider_value(R_BRI, x))); break;
    case D_WHEEL: {
        int dx = x - R_WHEEL.x - WHEEL_R, dy = y - R_WHEEL.y - WHEEL_R;
        float a = atan2_t((float)dy, (float)dx);
        h = (int)((a < 0 ? a + 2 * M_PI : a) * 1536.0f / (2 * M_PI)) % 1536;
        s = clampi((int)(sqrtf((float)(dx * dx + dy * dy)) * 255 / WHEEL_R), 0, 255);
        if (!v) v = 255;
        uint8_t r, g, b;
        hsv_to_rgb(h, s, v, &r, &g, &b);
        set_color(RGBW32(r, g, b, W(c)));
        break;
    }
    case D_VAL: {
        uint8_t r, g, b;
        if (!v) s = 0;      // black has no hue: brighten it to white
        hsv_to_rgb(h, s, slider_value(R_VAL, x), &r, &g, &b);
        set_color(RGBW32(r, g, b, W(c)));
        break;
    }
    case D_WHITE: set_color(RGBW32(R(c), G(c), B(c), slider_value(R_WHITE, x))); break;
    case D_SX: { int sv = slider_value(R_SX, x); each_selected([&](Segment &sg) { sg.speed = sv; }); break; }
    case D_IX: { int iv = slider_value(R_IX, x); each_selected([&](Segment &sg) { sg.intensity = iv; }); break; }
    }
}

static int list_hit(const Rect &r, int top, int n, int x, int y)
{
    if (!r.in(x, y) || x >= r.x + r.w - 10) return -1;
    int i = top + (y - r.y) / ROW_H;
    return i < n ? i : -1;
}

static void scroll(int &top, int n, const Rect &r, int by)
{
    int rows = r.h / ROW_H;
    top = clampi(top + by, 0, max(0, n - rows));
}

// a click on a list's scroll bar pages it toward the click
static bool bar_click(const Rect &r, int &top, int n, int x, int y)
{
    if (!r.in(x, y) || x < r.x + r.w - 10) return false;
    int rows = r.h / ROW_H;
    if (n > rows) top = clampi((y - r.y) * (n - rows) / r.h, 0, n - rows);
    return true;
}

static void step_pin(int dir)
{
    int pins[32], n = usable_pins(pins, 32), at = -1;
    if (!n) return;
    for (int i = 0; i < n; i++) if (pins[i] == out_pin) at = i;
    at = at < 0 ? 0 : (at + dir + n) % n;
    out_pin = pins[at];
    out_dirty = true;
}

static void mouse_down(int x, int y, bool shift)
{
    if (R_POWER.in(x, y)) { toggleOnOff(); stateUpdated(CALL_MODE_BUTTON); return; }
    if (R_BRI.in(x, y)) { drag = D_BRI; drag_to(x, y); return; }
    int dx = x - R_WHEEL.x - WHEEL_R, dy = y - R_WHEEL.y - WHEEL_R;
    if (dx * dx + dy * dy <= WHEEL_R * WHEEL_R) { drag = D_WHEEL; drag_to(x, y); return; }
    if (R_VAL.in(x, y)) { drag = D_VAL; drag_to(x, y); return; }
    if (strip.hasWhiteChannel() && R_WHITE.in(x, y)) { drag = D_WHITE; drag_to(x, y); return; }
    for (int i = 0; i < 3; i++) if (R_SLOT[i].in(x, y)) { slot = i; return; }
    for (int i = 0; i < SW_N; i++) {
        Rect r = {20 + (i % 5) * 39, SW_Y + (i / 5) * 30, 32, 24};
        if (r.in(x, y)) { set_color(swatches[i]); return; }
    }
    char lab[40];
    fx_label(0, lab, sizeof(lab));
    if (lab[0] && R_SX.in(x, y)) { drag = D_SX; drag_to(x, y); return; }
    fx_label(1, lab, sizeof(lab));
    if (lab[0] && R_IX.in(x, y)) { drag = D_IX; drag_to(x, y); return; }
    if (bar_click(R_FX, fx_top, fx_n, x, y) || bar_click(R_PAL, pal_top, pal_n, x, y) || bar_click(R_PS, ps_top, ps_n, x, y)) return;
    int i;
    if ((i = list_hit(R_FX, fx_top, fx_n, x, y)) >= 0) { int id = fx_items[i].id; each_selected([&](Segment &s) { s.setMode(id); }); return; }
    if ((i = list_hit(R_PAL, pal_top, pal_n, x, y)) >= 0) { int id = pal_items[i].id; each_selected([&](Segment &s) { s.setPalette(id); }); return; }
    if ((i = list_hit(R_PS, ps_top, ps_n, x, y)) >= 0) { applyPreset(presets[i].id, CALL_MODE_BUTTON_PRESET); return; }
    if (R_PIN_L.in(x, y)) step_pin(-1);
    else if (R_PIN_R.in(x, y)) step_pin(1);
    else if (R_CNT_L.in(x, y)) { out_count = max(1, out_count - (shift ? 10 : 1)); out_dirty = true; }
    else if (R_CNT_R.in(x, y)) { out_count = min(MAX_LEDS_PER_BUS, out_count + (shift ? 10 : 1)); out_dirty = true; }
    else if (R_TYP_L.in(x, y)) { out_type = (out_type + N_TYPES - 1) % N_TYPES; out_dirty = true; }
    else if (R_TYP_R.in(x, y)) { out_type = (out_type + 1) % N_TYPES; out_dirty = true; }
    else if (R_APPLY.in(x, y) && out_dirty && out_pin >= 0) out_apply();
}

static void wheel_at(int x, int y, int steps)
{
    if (R_FX.in(x, y)) scroll(fx_top, fx_n, R_FX, -steps * 3);
    else if (R_PAL.in(x, y)) scroll(pal_top, pal_n, R_PAL, -steps * 3);
    else if (R_PS.in(x, y)) scroll(ps_top, ps_n, R_PS, -steps * 3);
    else if (R_BRI.in(x, y) || R_POWER.in(x, y)) set_brightness(clampi(bri + steps * 8, 1, 255));
    else if (R_CNT_L.x <= x && x < R_CNT_R.x + R_CNT_R.w && R_CNT_L.in(R_CNT_L.x, y)) {
        out_count = clampi(out_count + steps, 1, MAX_LEDS_PER_BUS);
        out_dirty = true;
    }
}

// the current effect and palette in view, once
static void reveal_current()
{
    for (int i = 0; i < fx_n; i++) if (fx_cur(i)) scroll(fx_top, fx_n, R_FX, i - fx_top - R_FX.h / ROW_H / 2);
    for (int i = 0; i < pal_n; i++) if (pal_cur(i)) scroll(pal_top, pal_n, R_PAL, i - pal_top - R_PAL.h / ROW_H / 2);
}

// what the window shows of WLED's state, to redraw it when that changes (from the web page, say)
static uint32_t state_sig()
{
    const Segment &s = strip.getMainSegment();
    uint32_t h = 2166136261u;
    auto mixin = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
    mixin(bri); mixin(briLast); mixin(s.mode); mixin(s.palette); mixin(s.speed); mixin(s.intensity);
    mixin(s.colors[0]); mixin(s.colors[1]); mixin(s.colors[2]); mixin(currentPreset); mixin(ps_n);
    mixin(strip.getLengthTotal()); mixin(BusManager::getNumBusses());
    return h;
}

// ---------------------------------------------------------------- the web page

#define HOME_URL "http://localhost/"     // what the view's requests to WLED itself start with
static web_view_t *view;
static bool web_mode;                    // the web page is shown (else the control panel)
static bool web_failed;                  // the page engine could not be loaded: the control panel only
enum { CMD_WEB = 1, CMD_PANEL, CMD_HOME, CMD_BACK, CMD_RELOAD };
static const char s_menu[] = "&View\n|1|&Web page\tF2\n|2|&Control panel\tF3\n|-\n|3|&Home\tAlt+Home\n|4|&Back\tAlt+Left\n"
                             "|5|&Reload\tF5\n";

static int local_fetch(void *ctx, const char *url, const char *method, const char *headers, const char *body, int len,
                       web_answer_t *a)
{
    const size_t n = strlen(HOME_URL) - 1;  // up to the path's '/'
    if (strncmp(url, HOME_URL, n) || (url[n] && url[n] != '/' && url[n] != '?')) return 0;
    // the body's type, from the request's headers
    char ctype[96] = "";
    for (const char *l = headers; l && *l;) {
        if (!strncasecmp(l, "content-type:", 13)) {
            const char *v = l + 13;
            while (*v == ' ') v++;
            size_t k = 0;
            while (v[k] && v[k] != '\r' && v[k] != '\n') k++;
            snprintf(ctype, sizeof(ctype), "%.*s", (int)k, v);
            break;
        }
        l = strchr(l, '\n');
        if (l) l++;
    }
    // a form sent by the view itself has its type in the headers too. Never the network's localhost,
    // which is the system's own web server.
    if (!bevel_http_local(url[n] ? url + n : "/", method, ctype, body, len, a)) { memset(a, 0, sizeof(*a)); a->status = 503; }
    return 1;
}

// the page engine and the view, the first time the web page is asked for
static bool open_view()
{
    if (view) return true;
    if (web_failed) return false;
    if (web_lib_open(bv) == 0) {
        web_view_host_t h = {};
        h.fetch = local_fetch;
        h.storage_dir = "/disk/System/WLED";
        h.scripts = 1;
        view = web_view_new(&h);
    }
    if (!view) {
        web_failed = true;
        bv->log("WLED: no page engine (/System/Web.lib): the control panel only");
        bv->msgbox("WLED", "The web page needs the page engine (/System/Web.lib), which could not be loaded.", BV_MB_OK);
        return false;
    }
    web_view_place(view, 0, 0, W, H);
    web_view_open(view, HOME_URL, nullptr, 0);
    return true;
}

static void show_mode(bool web)
{
    web_mode = web && open_view();
    bv->menu_state(CMD_WEB, (web_mode ? BV_MI_CHECKED : 0) | (web_failed || bv->version < 8 ? BV_MI_DISABLED : 0));
    bv->menu_state(CMD_PANEL, web_mode ? 0 : BV_MI_CHECKED);
    for (int c = CMD_HOME; c <= CMD_RELOAD; c++) bv->menu_state(c, web_mode ? 0 : BV_MI_DISABLED);
    if (web_mode) web_view_repaint(view);
}

static void command(int c, bool &dirty)
{
    switch (c) {
    case CMD_WEB: show_mode(true); break;
    case CMD_PANEL: show_mode(false); dirty = true; break;
    case CMD_HOME: if (web_mode) web_view_open(view, HOME_URL, nullptr, 0); break;
    case CMD_BACK: if (web_mode) web_view_back(view); break;
    case CMD_RELOAD: if (web_mode) { char u[512]; strlcpy(u, web_view_url(view), sizeof(u)); web_view_open(view, u, nullptr, 0); } break;
    }
}

// ---------------------------------------------------------------- the program

int app_main(const bevel_api_t *os, const char *arg)
{
    bv = os;
    if (os->version < 5) {
        os->msgbox("WLED", "This program needs a newer Bevel OS (program interface version 5).", BV_MB_OK);
        return 1;
    }
    if (os->version >= 6) os->win_menu(s_menu);
    if (os->win_open("WLED", W, H)) return 1;
    int cw, ch;
    fb = os->canvas16(&cw, &ch);
    if (!fb || cw != W || ch != H) { os->msgbox("WLED", "No true-colour layer for the window.", BV_MB_OK); return 1; }
    fill(0, 0, W, H, K_BG);
    text(20, 20, "Starting WLED...", K_TEXT);
    os->flush16();
    os->log("WLED: starting");
    WLED::instance().setup();
    os->log("WLED: running");
    build_lists();
    load_presets();
    out_from_bus();
    reveal_current();
    // the control panel first; the page engine is loaded when the web page is asked for (View > Web page)
    if (os->version >= 6) show_mode(false);

    uint32_t last_sig = 0, last_check = 0, last_leds = 0, last_fps = 0, web_at = 0;
    unsigned busses = BusManager::getNumBusses();
    bool dirty = true, quit = false;
    while (!quit) {
        bv_event_t ev;
        bool web_due = false;
        if (os->event(&ev, 2)) {
            do {
                if (ev.type == BV_COMMAND) { command(ev.x, dirty); web_due = true; continue; }
                if (ev.type == BV_KEY_DOWN && os->version >= 8 && !web_failed) {
                    int alt = ev.mods & BV_MOD_ALT;
                    int c = ev.key == BV_K_F2 ? CMD_WEB : ev.key == BV_K_F3 ? CMD_PANEL : ev.key == BV_K_F5 ? CMD_RELOAD
                          : alt && ev.key == BV_K_HOME ? CMD_HOME : alt && ev.key == BV_K_LEFT ? CMD_BACK : 0;
                    if (c) { command(c, dirty); web_due = true; continue; }
                }
                if (web_mode && ev.type != BV_CLOSE) { web_view_event(view, &ev); web_due = true; continue; }
                switch (ev.type) {
                case BV_CLOSE: quit = true; break;
                case BV_MOUSE_DOWN: if (ev.button & 1) { mouse_down(ev.x, ev.y, ev.mods & BV_MOD_SHIFT); dirty = true; } break;
                case BV_MOUSE_MOVE: if (drag) { drag_to(ev.x, ev.y); dirty = true; } break;
                case BV_MOUSE_UP: drag = D_NONE; break;
                case BV_WHEEL: wheel_at(ev.x, ev.y, BV_WHEEL_STEPS(&ev)); dirty = true; break;
                case BV_KEY_DOWN:
                    if (ev.key == BV_K_SPACE) { toggleOnOff(); stateUpdated(CALL_MODE_BUTTON); dirty = true; }
                    break;
                }
            } while (!quit && os->event(&ev, 0));
        }
        bevel_http_poll();
        bevel_udp_poll();
        WLED::instance().loop();
        if (bevelRestartRequested) { os->relaunch(); quit = true; }

        uint32_t now = os->ticks_ms();
        if (web_mode) {
            // the page's turn: after events, and when its scripts want one
            if (web_due || (int32_t)(now - web_at) >= 0) {
                int next = web_view_update(view);
                web_at = os->ticks_ms() + (next < 0 ? 1000 : next);
            }
            dirty = true;       // the control panel is drawn afresh when it is shown again
            continue;
        }
        if (now - last_check >= 100) {          // changes from elsewhere: the web page, presets, a sync packet
            last_check = now;
            load_presets();
            if (BusManager::getNumBusses() != busses || (!out_dirty && BusManager::getNumBusses() &&
                strip.getLengthTotal() != (unsigned)out_count)) { busses = BusManager::getNumBusses(); out_from_bus(); }
            uint32_t sig = state_sig();
            if (sig != last_sig) { last_sig = sig; dirty = true; }
            if (now - last_fps >= 1000) { last_fps = now; dirty = true; }     // the frame rate
        }
        if (dirty) { dirty = false; draw(); last_leds = now; }
        else if (now - last_leds >= 40) {       // the LEDs, 25 times a second
            last_leds = now;
            draw_leds();
            os->flush16_rect(R_LEDS.x, R_LEDS.y, R_LEDS.w, R_LEDS.h);
        }
    }
    if (view) web_view_free(view);
    // leave the LEDs dark, and give the pins back
    strip.setBrightness(0, true);
    strip.show();
    os->sleep_ms(30);
    BusManager::removeAll();
    return 0;
}
