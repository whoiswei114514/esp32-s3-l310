#pragma once

#include "config.h"

struct cJSON;
struct httpd_req;

namespace app {
namespace firmware_ota {
#if APP_PRODUCTION
cJSON* json();
bool upload(httpd_req* request, const char* expectedSha256, char* error, size_t capacity);
#endif
}  // namespace firmware_ota
}  // namespace app
