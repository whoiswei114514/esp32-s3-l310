#pragma once

#include "config.h"
#include "cJSON.h"
#if APP_PHOTO_TEST
#include <FS.h>
#endif

namespace app {
namespace photo_test {
#if APP_PHOTO_TEST
bool begin();
cJSON* json();
bool beginUpload(File& file, size_t bytes, char* error, size_t capacity);
void hashUpload(const uint8_t* bytes, size_t length);
bool finishUpload(File& file, bool complete, char* error, size_t capacity);
bool requestDryRun();
bool rearm(char* error, size_t capacity);
bool confirm(bool passed, char* error, size_t capacity);
void printReport();
#endif
}  // namespace photo_test
}  // namespace app
