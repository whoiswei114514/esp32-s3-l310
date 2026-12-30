#include "core.h"
#include "maintenance_timer.h"
#include <cstdlib>
#include <iostream>

using l310::MaintenanceClock;
using l310::MaintenanceTimer;
constexpr uint64_t kHour = 3600000ULL;
constexpr uint64_t kEpoch = 1795970000000ULL;

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (0)

bool due(const l310::MaintenanceTime& time, bool enabled = true, bool active = false) {
  return time.clock == MaintenanceClock::Ready &&
      l310::maintenanceDue(time.idleMs, 0, 72, enabled, active);
}

void preservesIdleAcrossPowerLoss() {
  MaintenanceTimer original;
  CHECK(original.pendingRecord(0, 5000, 0) == 0);
  const auto installed = original.pendingRecord(kEpoch + 5000, 5000, 0);
  CHECK(installed == kEpoch);
  original.committed(installed, 0);
  const uint64_t activity = 2 * kHour;
  const auto record = original.pendingRecord(kEpoch + activity + 300, activity + 300, activity);
  CHECK(record == kEpoch + activity);
  original.committed(record, activity);
  CHECK(original.pendingRecord(kEpoch + 72 * kHour, 72 * kHour, activity) == 0);
  CHECK(original.view(kEpoch + 72 * kHour, activity, false).idleMs == 70 * kHour);

  MaintenanceTimer afterPowerLoss;
  afterPowerLoss.restore(record);
  CHECK(!due(afterPowerLoss.view(0, 0, false)));
  CHECK(afterPowerLoss.pendingRecord(kEpoch + 75 * kHour, 8000, 0) == 0);
  const auto resumed = afterPowerLoss.view(kEpoch + 75 * kHour, 0, false);
  CHECK(resumed.activityUtcMs == record && resumed.idleMs == 73 * kHour);
  CHECK(due(resumed));
  CHECK(!due(resumed, false));
  CHECK(!due(afterPowerLoss.view(kEpoch + 75 * kHour, 0, true), true, true));

  // The due maintenance is one real job. Its new activity begins a full period.
  const auto maintenance = afterPowerLoss.pendingRecord(kEpoch + 75 * kHour + 1000, 9000, 8500);
  afterPowerLoss.committed(maintenance, 8500);
  CHECK(afterPowerLoss.view(kEpoch + 75 * kHour + 1000, 8500, false).idleMs == 500);
  CHECK(!due(afterPowerLoss.view(kEpoch + 75 * kHour + 1000, 8500, false)));
}

void waitsForClockAndDurableWrite() {
  MaintenanceTimer timer;
  timer.restore(kEpoch);
  CHECK(!due(timer.view(0, 0, false)));
  CHECK(timer.view(kEpoch - 1000, 0, false).clock == MaintenanceClock::Waiting);
  CHECK(!due(timer.view(kEpoch - 1000, 0, false)));
  CHECK(timer.pendingRecord(kEpoch - 1000, 10000, 0) == 0);
  CHECK(timer.view(kEpoch + 73 * kHour + 500, 3500, false).clock == MaintenanceClock::Saving);
  const auto written = timer.pendingRecord(kEpoch + 73 * kHour + 500, 4500, 3500);
  CHECK(written != 0);
  // A failed flash write leaves the timer unsaved and cannot admit a print.
  CHECK(!due(timer.view(kEpoch + 73 * kHour + 500, 3500, false)));
  timer.committed(written, 3500);
  CHECK(timer.view(kEpoch + 73 * kHour + 500, 3500, false).idleMs == 1000);
}

void handlesAJobWithoutClock() {
  MaintenanceTimer running;
  running.restore(kEpoch);
  const auto marker = running.pendingRecord(0, 20000, 15000);
  CHECK(marker == MaintenanceTimer::kUnclockedActivity);
  running.committed(marker, 15000);
  CHECK(running.pendingRecord(0, 25000, 24000) == 0);  // One offline marker is enough.
  const auto resolved = running.pendingRecord(kEpoch + 80 * kHour, 30000, 24000);
  running.committed(resolved, 24000);
  CHECK(running.view(kEpoch + 80 * kHour, 24000, false).idleMs == 6000);

  // If it lost power before syncing, do not revert to the pre-job timestamp.
  MaintenanceTimer restarted;
  restarted.restore(marker);
  CHECK(restarted.view(kEpoch + 80 * kHour, 0, false).clock == MaintenanceClock::Saving);
  const auto conservative = restarted.pendingRecord(kEpoch + 80 * kHour, 4000, 0);
  restarted.committed(conservative, 0);
  CHECK(restarted.view(kEpoch + 80 * kHour, 0, false).idleMs == 4000);
  CHECK(!due(restarted.view(kEpoch + 80 * kHour, 0, false)));
}

int main() {
  preservesIdleAcrossPowerLoss();
  waitsForClockAndDurableWrite();
  handlesAJobWithoutClock();
  std::cout << "Maintenance timer: power loss, printing, clocks and storage checks passed\n";
}
