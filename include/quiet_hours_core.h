#pragma once

#include <stdint.h>

namespace l310 {
constexpr uint64_t kTimeFreshMs = 24ULL * 60 * 60 * 1000;
constexpr uint64_t kHeldLimitMs = 9ULL * 60 * 60 * 1000;
constexpr uint64_t kConfirmationMs = 60000;
constexpr int32_t kChinaOffsetSeconds = 8 * 60 * 60;

inline bool quietMinute(unsigned minute) {
  return minute >= 60 && minute < 8 * 60;
}

struct QuietClock {
  int64_t syncEpoch = 0;
  uint64_t syncMs = 0;

  bool synchronize(int64_t epoch, uint64_t ms) {
    if (epoch < 1704067200LL || epoch >= 2145916800LL) return false;
    syncEpoch = epoch;
    syncMs = ms;
    return true;
  }
  bool trusted(uint64_t ms) const {
    return syncEpoch && ms >= syncMs && ms - syncMs < kTimeFreshMs;
  }
  int64_t epoch(uint64_t ms) const {
    return syncEpoch && ms >= syncMs ? syncEpoch + (ms - syncMs) / 1000 : 0;
  }
  unsigned localMinute(uint64_t ms) const {
    return static_cast<unsigned>((epoch(ms) + kChinaOffsetSeconds) % 86400 / 60);
  }
  bool blocked(uint64_t ms) const {
    return !trusted(ms) || quietMinute(localMinute(ms));
  }
};
}  // namespace l310
