// Wi-Fi: the board's network belongs to Bevel OS (its Network window and Settings), so WLED has no
// Wi-Fi of its own. This class answers WLED's questions with what the OS says and does nothing else.
#pragma once
#include "Arduino.h"
#include "IPAddress.h"

typedef enum { WL_IDLE_STATUS = 0, WL_NO_SSID_AVAIL, WL_SCAN_COMPLETED, WL_CONNECTED, WL_CONNECT_FAILED,
               WL_CONNECTION_LOST, WL_DISCONNECTED, WL_NO_SHIELD = 255 } wl_status_t;
typedef enum { WIFI_MODE_NULL = 0, WIFI_MODE_STA, WIFI_MODE_AP, WIFI_MODE_APSTA } wifi_mode_t;
#define WIFI_OFF WIFI_MODE_NULL
#define WIFI_STA WIFI_MODE_STA
#define WIFI_AP WIFI_MODE_AP
#define WIFI_AP_STA WIFI_MODE_APSTA
#define WIFI_SCAN_RUNNING (-1)
#define WIFI_SCAN_FAILED (-2)
typedef enum { WIFI_AUTH_OPEN = 0, WIFI_AUTH_WEP, WIFI_AUTH_WPA_PSK, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA_WPA2_PSK,
               WIFI_AUTH_WPA2_ENTERPRISE } wifi_auth_mode_t;
typedef enum { WIFI_POWER_19_5dBm = 78, WIFI_POWER_19dBm = 76, WIFI_POWER_18_5dBm = 74, WIFI_POWER_17dBm = 68,
               WIFI_POWER_15dBm = 60, WIFI_POWER_13dBm = 52, WIFI_POWER_11dBm = 44, WIFI_POWER_8_5dBm = 34,
               WIFI_POWER_7dBm = 28, WIFI_POWER_5dBm = 20, WIFI_POWER_2dBm = 8, WIFI_POWER_MINUS_1dBm = -4 } wifi_power_t;
typedef enum { WIFI_PHY_MODE_11B = 1, WIFI_PHY_MODE_11G, WIFI_PHY_MODE_11N } wifi_phy_mode_t;
typedef enum { WIFI_IF_STA = 0, WIFI_IF_AP } wifi_interface_t;
typedef enum { WIFI_BW_HT20 = 1, WIFI_BW_HT40 } wifi_bandwidth_t;
typedef enum { WIFI_FAST_SCAN = 0, WIFI_ALL_CHANNEL_SCAN } wifi_scan_method_t;
typedef enum { WIFI_STORAGE_FLASH, WIFI_STORAGE_RAM } wifi_storage_t;
typedef enum {
    ARDUINO_EVENT_WIFI_READY = 0, ARDUINO_EVENT_WIFI_SCAN_DONE, ARDUINO_EVENT_WIFI_STA_START, ARDUINO_EVENT_WIFI_STA_STOP,
    ARDUINO_EVENT_WIFI_STA_CONNECTED, ARDUINO_EVENT_WIFI_STA_DISCONNECTED, ARDUINO_EVENT_WIFI_STA_AUTHMODE_CHANGE,
    ARDUINO_EVENT_WIFI_STA_GOT_IP, ARDUINO_EVENT_WIFI_STA_LOST_IP, ARDUINO_EVENT_WIFI_AP_START, ARDUINO_EVENT_WIFI_AP_STOP,
    ARDUINO_EVENT_WIFI_AP_STACONNECTED, ARDUINO_EVENT_WIFI_AP_STADISCONNECTED, ARDUINO_EVENT_ETH_START,
    ARDUINO_EVENT_ETH_STOP, ARDUINO_EVENT_ETH_CONNECTED, ARDUINO_EVENT_ETH_DISCONNECTED, ARDUINO_EVENT_ETH_GOT_IP,
} arduino_event_id_t;
typedef arduino_event_id_t WiFiEvent_t;
typedef struct { int num; } wifi_sta_list_t;
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1

class WiFiClass {
public:
    wl_status_t status();
    IPAddress localIP();
    IPAddress subnetMask() { return IPAddress(255, 255, 255, 0); }
    IPAddress gatewayIP() { return IPAddress(); }
    IPAddress dnsIP(int = 0) { return IPAddress(); }
    IPAddress softAPIP() { return IPAddress(); }
    String macAddress();
    uint8_t *macAddress(uint8_t *mac);
    int8_t RSSI() { return 0; }
    String SSID() { return String(); }
    String SSID(int) { return String(); }
    String BSSIDstr() { return String(); }
    String BSSIDstr(int) { return String(); }
    uint8_t *BSSID(int = 0) { return nullptr; }
    int32_t RSSI(int) { return 0; }
    int32_t channel() { return 0; }
    int32_t channel(int) { return 0; }
    wifi_auth_mode_t encryptionType(int) { return WIFI_AUTH_OPEN; }
    wifi_mode_t getMode() { return WIFI_MODE_STA; }
    bool mode(wifi_mode_t) { return true; }
    bool persistent(bool) { return true; }
    bool disconnect(bool = false, bool = false) { return true; }
    bool softAPdisconnect(bool = false) { return true; }
    bool softAP(const char *, const char * = nullptr, int = 1, int = 0, int = 4) { return false; }
    bool softAPConfig(IPAddress, IPAddress, IPAddress) { return false; }
    uint8_t softAPgetStationNum() { return 0; }
    wl_status_t begin(const char *, const char * = nullptr, int32_t = 0, const uint8_t * = nullptr, bool = true) { return status(); }
    bool config(IPAddress, IPAddress, IPAddress, IPAddress = IPAddress(), IPAddress = IPAddress()) { return true; }
    bool setHostname(const char *) { return true; }
    const char *getHostname() { return "wled"; }
    bool hostname(const String &) { return true; }
    bool setSleep(bool) { return true; }
    bool getSleep() { return false; }
    bool setTxPower(wifi_power_t) { return true; }
    wifi_power_t getTxPower() { return WIFI_POWER_19_5dBm; }
    void setScanMethod(wifi_scan_method_t) {}
    bool setPhyMode(wifi_phy_mode_t) { return true; }
    int16_t scanNetworks(bool = false, bool = false, bool = false, uint32_t = 300, uint8_t = 0) { return 0; }
    int16_t scanComplete() { return 0; }
    void scanDelete() {}
    int hostByName(const char *host, IPAddress &result);
    void onEvent(void (*)(WiFiEvent_t)) {}
    bool isConnected() { return status() == WL_CONNECTED; }
};
extern WiFiClass WiFi;

class WiFiClient : public Stream {
public:
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    size_t write(uint8_t) override { return 0; }
    using Print::write;
    int connect(IPAddress, uint16_t) { return 0; }
    int connect(const char *, uint16_t) { return 0; }
    void stop() {}
    uint8_t connected() { return 0; }
    operator bool() { return false; }
};
static inline esp_err_t esp_wifi_ap_get_sta_list(wifi_sta_list_t *l) { l->num = 0; return ESP_OK; }
static inline esp_err_t esp_wifi_set_storage(wifi_storage_t) { return ESP_OK; }
static inline esp_err_t esp_wifi_start(void) { return ESP_OK; }
static inline esp_err_t esp_wifi_stop(void) { return ESP_OK; }
#define MACSTR "%02x:%02x:%02x:%02x:%02x:%02x"
#define MAC2STR(a) (a)[0], (a)[1], (a)[2], (a)[3], (a)[4], (a)[5]
