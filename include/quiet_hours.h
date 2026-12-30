#pragma once

#include "config.h"
#include "quiet_hours_core.h"
struct cJSON;

namespace app {
namespace quiet_hours {
#if APP_PRODUCTION
bool begin();
void tick(bool stationConnected);
bool requestSync();
bool save(const l310::WeeklySchedule& next);
bool preview(unsigned& day, unsigned minute, bool& blocked);
uint64_t trustedUtcMs(uint64_t& uptimeMs);
cJSON* json();
#endif
}  // namespace quiet_hours
}  // namespace app
