#pragma once

#include "config.h"
#include "cJSON.h"

namespace app {
namespace network {
#if APP_PRODUCTION
bool begin(const ApSettings& settings);
void tick(const ApSettings& settings);
bool applyAccessPoint(const ApSettings& settings);
bool configure(const char* ssid, const char* password, bool enabled, bool open,
               char* error, size_t capacity);
bool requestScan();
cJSON* scanJson();
cJSON* stationJson(const StationStatus& status);
#else
inline bool begin(const ApSettings&) { return false; }
inline void tick(const ApSettings&) {}
inline bool applyAccessPoint(const ApSettings&) { return false; }
#endif
}  // namespace network
}  // namespace app
