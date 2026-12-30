#pragma once

namespace app {
struct LogEntry;
namespace persistent_log {
inline bool prepare() { return true; }
inline bool accepts(const char*) { return true; }
inline void capture(const LogEntry&) {}
}  // namespace persistent_log
}  // namespace app
