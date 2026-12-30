#pragma once

#include "config.h"

struct cJSON;
namespace app {
namespace raster_print {
#if APP_PRODUCTION
bool begin();
bool prepareMaintenanceTemplate();
void tickDiscovery();
bool requestDryRun(bool stress = false);
cJSON* json();
void printReport();
#endif
}  // namespace raster_print
}  // namespace app
