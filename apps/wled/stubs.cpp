// What the WLED sources left out of this build would have provided: WebSockets (the page polls /json
// instead), OTA (the program is a file on the drive), Hue sync, the serial protocols and Improv Wi-Fi.
#include "wled.h"
#include <new>
#include <pthread.h>

void handleWs() {}
void sendDataWs(AsyncWebSocketClient *) {}
void markOTAvalid() {}
void reconnectHue() {}
void updateBaudRate(uint32_t) {}
void handleImprovWifiScan() {}

namespace std { const nothrow_t nothrow{}; }

// one thread: the C++ library's locks have nothing to wait for
extern "C" {
int pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *) { return 0; }
int pthread_mutex_destroy(pthread_mutex_t *) { return 0; }
int pthread_mutex_lock(pthread_mutex_t *) { return 0; }
int pthread_mutex_unlock(pthread_mutex_t *) { return 0; }
}
