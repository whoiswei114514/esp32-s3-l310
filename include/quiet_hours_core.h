#pragma once

#include <stdint.h>

namespace l310 {
constexpr uint64_t kTimeFreshMs = 24ULL * 60 * 60 * 1000;
constexpr uint64_t kHeldLimitMs = 24ULL * 60 * 60 * 1000;
constexpr uint64_t kConfirmationMs = 60000;
constexpr int32_t kChinaOffsetSeconds = 8 * 60 * 60;

// ISO weekday: Monday = 1. A spill into tomorrow belongs to the start day.
struct WeeklySchedule {
  uint16_t start = 60;
  uint16_t end = 480;
  uint8_t days = 0x1f;
  uint8_t enabled = 1;
  uint16_t version = 1;

  bool valid() const {
    return version == 1 && enabled <= 1 && days <= 127 && (!enabled || days) &&
        start < 1440 && end > start && end <= start + 1440;
  }
  bool selected(unsigned day) const {
    return day >= 1 && day <= 7 && (days & (1u << (day - 1)));
  }
  bool contains(unsigned day, unsigned minute) const {
    if (!enabled || day < 1 || day > 7 || minute >= 1440) return false;
    if (minute >= start) return selected(day) && minute < end;
    return selected(day == 1 ? 7 : day - 1) && minute + 1440 < end;
  }
  int32_t remaining(unsigned day, unsigned seconds) const {
    if (!contains(day, seconds / 60)) return 0;
    if (seconds < start * 60u) {
      day = day == 1 ? 7 : day - 1;
      seconds += 86400;
    }
    int32_t left = end * 60u - seconds;
    if (end == start + 1440) {
      if (days == 127) return -1;  // Continuous restriction.
      while (selected(day = day % 7 + 1)) left += 86400;
    }
    return left;
  }
};
static_assert(sizeof(WeeklySchedule) == 8, "Persist schedule as one NVS record");

struct QuietClock {
  int64_t syncEpoch = 0;
  uint64_t syncMs = 0;
  WeeklySchedule schedule;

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
  unsigned weekday(uint64_t ms) const {
    return (static_cast<uint64_t>(epoch(ms) + kChinaOffsetSeconds) / 86400 + 3) % 7 + 1;
  }
  bool blocked(uint64_t ms) const {
    return trusted(ms) && schedule.contains(weekday(ms), localMinute(ms));
  }
};
}  // namespace l310
