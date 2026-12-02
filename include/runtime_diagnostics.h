#pragma once

#include "config.h"
#include <stdint.h>

struct cJSON;
namespace app {
namespace runtime_diag {
#if APP_USB_DIAGNOSTIC
bool begin();
bool startTask();
void note(const char* tag, int32_t value = 0, int32_t detail = 0, const char* text = "");
void wifiEvent(unsigned kind, const uint8_t* mac = nullptr, unsigned aid = 0);
void loopHeartbeat();
bool takeUsbStartRequest();
bool cooperativeUsb();
bool classReadsEnabled();
void usbInstalled(int result);
void daemonEnter();
void daemonExit(int result);
void clientEnter();
void clientExit(int result);
void reportBusy(bool busy);
bool retry();
cJSON* json();
void printReport();
#else
inline bool begin() { return true; }
inline bool startTask() { return true; }
inline void note(const char*, int32_t = 0, int32_t = 0, const char* = "") {}
inline void wifiEvent(unsigned, const uint8_t* = nullptr, unsigned = 0) {}
inline void loopHeartbeat() {}
inline bool takeUsbStartRequest() { return false; }
inline bool cooperativeUsb() { return kPhotoTest || kProduction; }
inline bool classReadsEnabled() { return true; }
inline void usbInstalled(int) {}
inline void daemonEnter() {}
inline void daemonExit(int) {}
inline void clientEnter() {}
inline void clientExit(int) {}
inline void reportBusy(bool) {}
inline bool retry() { return false; }
inline cJSON* json() { return nullptr; }
inline void printReport() {}
#endif
}  // namespace runtime_diag
}  // namespace app
