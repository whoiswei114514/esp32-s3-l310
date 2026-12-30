#pragma once

#include "config.h"
#include "rolling_log_core.h"

struct cJSON;
namespace app {
struct LogEntry;
namespace persistent_log {
#if APP_PRODUCTION
bool prepare();
bool begin(bool filesystemReady);
bool accepts(const char* level);
void capture(const LogEntry& entry);
unsigned level();
bool configure(unsigned level, bool enabled);
bool flush(uint32_t timeoutMs = 1500);
cJSON* json();
bool beginExport(l310::LogExport& plan);
bool readExport(const l310::LogExport& plan, size_t index, size_t offset,
                void* data, size_t bytes);
void endExport();
#else
inline bool prepare() { return true; }
inline bool begin(bool) { return true; }
inline bool accepts(const char*) { return true; }
inline void capture(const LogEntry&) {}
inline unsigned level() { return unsigned(l310::LogLevel::Info); }
inline bool configure(unsigned, bool) { return false; }
inline bool flush(uint32_t = 1500) { return true; }
inline cJSON* json() { return nullptr; }
#endif
}  // namespace persistent_log
}  // namespace app
