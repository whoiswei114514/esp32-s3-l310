#pragma once

#include "config.h"
struct cJSON;

namespace app {
namespace quiet_hours {
#if APP_PRODUCTION
bool begin();
void tick(bool stationConnected);
bool requestSync();
uint64_t trustedUtcMs(uint64_t& uptimeMs);
cJSON* json();
#endif
}  // namespace quiet_hours
}  // namespace app
