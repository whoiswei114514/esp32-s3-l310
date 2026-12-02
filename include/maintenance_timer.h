#pragma once

#include <stdint.h>

namespace l310 {
enum class MaintenanceClock { Waiting, Saving, Ready };

struct MaintenanceTime {
  MaintenanceTime(MaintenanceClock state = MaintenanceClock::Waiting,
                  uint64_t idle = 0, uint64_t activity = 0)
      : clock(state), idleMs(idle), activityUtcMs(activity) {}
  MaintenanceClock clock;
  uint64_t idleMs;
  uint64_t activityUtcMs;
};

class MaintenanceTimer {
 public:
  // A print completed without a usable clock. A later boot must not reuse an
  // older timestamp and fire maintenance early.
  static constexpr uint64_t kUnclockedActivity = UINT64_MAX;

  void restore(uint64_t record) {
    record_ = record;
    savedActivityMs_ = 0;
  }

  uint64_t pendingRecord(uint64_t utcMs, uint64_t uptimeMs, uint64_t activityMs) const {
    if (activityMs > uptimeMs) return 0;
    const bool updated = activityMs != savedActivityMs_;
    if (!utcMs) return updated && record_ != kUnclockedActivity ? kUnclockedActivity : 0;
    if (!updated && activityUtcMs()) return 0;
    const uint64_t age = uptimeMs - activityMs;
    return utcMs > age ? utcMs - age : 0;
  }

  void committed(uint64_t record, uint64_t activityMs) {
    record_ = record;
    savedActivityMs_ = activityMs;
  }

  MaintenanceTime view(uint64_t utcMs, uint64_t activityMs, bool active) const {
    const uint64_t anchor = activityUtcMs();
    // A backward clock correction must not underflow into an overdue timer.
    if (!utcMs || anchor > utcMs) return {MaintenanceClock::Waiting, 0, anchor};
    if (!anchor || activityMs != savedActivityMs_) return {MaintenanceClock::Saving, 0, anchor};
    return {MaintenanceClock::Ready, active ? 0 : utcMs - anchor, anchor};
  }

 private:
  uint64_t activityUtcMs() const { return record_ == kUnclockedActivity ? 0 : record_; }
  uint64_t record_ = 0;
  uint64_t savedActivityMs_ = 0;
};
}  // namespace l310
