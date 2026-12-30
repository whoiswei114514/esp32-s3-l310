#include "test_printer.h"
#include "quiet_hours_core.h"
#include "state.h"

#include <cstdlib>
#include <cstring>
#include <iostream>

uint64_t testClockMs = 0;
unsigned checks = 0;
l310::QuietClock admissionClock;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
  std::cerr << "FAIL line " << __LINE__ << ": " #condition "\n"; std::exit(1); \
} } while (false)

void timeTest() {
  l310::QuietClock clock;
  CHECK(!clock.trusted(0));
  CHECK(!clock.blocked(0));
  CHECK(!clock.synchronize(0, 0));
  CHECK(!clock.synchronize(2145916800LL, 0));
  // 2026-11-10 00:00 CST, independent of the host timezone.
  constexpr int64_t midnight = 1794240000LL;
  CHECK(clock.synchronize(midnight, 1000));
  CHECK(!clock.trusted(999));
  for (unsigned minute = 0; minute < 1440; ++minute) {
    const uint64_t now = 1000 + minute * 60000ULL;
    CHECK(clock.trusted(now));
    CHECK(clock.localMinute(now) == minute);
    CHECK(clock.blocked(now) == (minute >= 60 && minute < 480));
  }
  CHECK(clock.trusted(1000 + l310::kTimeFreshMs - 1));
  CHECK(!clock.trusted(1000 + l310::kTimeFreshMs));
  CHECK(!clock.blocked(1000 + l310::kTimeFreshMs));
  CHECK(clock.synchronize(midnight + 8 * 3600, UINT32_MAX - 50ULL));
  CHECK(clock.trusted(UINT32_MAX + 50ULL));
  CHECK(!clock.blocked(UINT32_MAX + 50ULL));
  for (unsigned day = 1; day <= 7; ++day) {
    CHECK(clock.synchronize(midnight - 86400 + (day-1)*86400, 0));
    CHECK(clock.weekday(0) == day);
    for (unsigned minute = 0; minute < 1440; ++minute)
      CHECK(clock.blocked(minute*60000ULL) == (day <= 5 && minute >= 60 && minute < 480));
  }
  auto& schedule = clock.schedule;
  schedule.days = 16;
  schedule.start = 23*60;
  schedule.end = 30*60;
  CHECK(schedule.valid());
  CHECK(clock.synchronize(midnight+3*86400+23*3600-1, 0));
  CHECK(!clock.blocked(0));
  CHECK(clock.blocked(1000));
  CHECK(clock.blocked(7*3600000));
  CHECK(clock.weekday(7*3600000) == 6);
  CHECK(!clock.blocked(7*3600000+1000));
  CHECK(schedule.remaining(5, 23*3600) == 7*3600);
  CHECK(schedule.remaining(6, 6*3600-1) == 1);
  CHECK(!schedule.contains(5, 300));
  CHECK(!schedule.contains(6, 1380));
  schedule.days = 64;
  CHECK(schedule.contains(1, 359));
  CHECK(!schedule.contains(1, 360));
  schedule.enabled = 0;
  CHECK(!schedule.contains(1, 359));
  schedule.enabled = 1;
  schedule.end = 47*60;
  schedule.days = 65;
  CHECK(schedule.valid());
  CHECK(schedule.remaining(7, 23*3600) == 2*86400);
  schedule.days = 127;
  CHECK(schedule.remaining(7, 23*3600) == -1);
  ++schedule.end;
  CHECK(!schedule.valid());
  schedule.end = schedule.start;
  CHECK(!schedule.valid());
  schedule.end = 30*60;
  schedule.days = 0;
  CHECK(!schedule.valid());
  schedule.days = 128;
  CHECK(!schedule.valid());
  schedule.days = 16;
  schedule.version = 0;
  CHECK(!schedule.valid());
}

void ready(app::State& state) {
  CHECK(state.begin());
  app::ApSettings settings;
  std::strcpy(settings.ssid, "quiet-test");
  state.setNetwork(settings, true, 1);
  auto printer = testPrinter();
  state.setPrinter(printer);
}

void finish(app::State& state, uint32_t id) {
  uint8_t input[] = {27, 64, 0, 255}, output[4] = {};
  uint32_t transfer = 0;
  CHECK(state.appendInput(id, input, sizeof(input)));
  CHECK(state.prepareOutput(output, sizeof(output), transfer) == sizeof(input));
  CHECK(std::memcmp(input, output, sizeof(input)) == 0 && transfer == id);
  state.completeOutput(id, true, sizeof(input), sizeof(input), nullptr);
  state.inputEof(id);
  state.tcpClosed(id);
  state.finishIfPossible();
  CHECK(state.jobPhase(id) == app::JobPhase::Forwarded);
}

void gateTest() {
  for (auto source : {app::JobSource::Tcp, app::JobSource::Ipp, app::JobSource::Maintenance}) {
    testClockMs = 1000;
    app::State state;
    ready(state);
    uint32_t id = 0, other = 0;
    CHECK(state.startJob("unsynced", id, source));
    finish(state, id);
    state.setPrintPolicy(true, true);
    CHECK(state.startJob("source", id, source));
    CHECK(state.jobPhase(id) == app::JobPhase::Held);
    uint8_t byte = 27;
    CHECK(!state.appendInput(id, &byte, 1));
    CHECK(state.inputSpace() == 0);
    CHECK(state.prepareOutput(&byte, 1, other) == 0);
    CHECK(!state.prepareInput());
    CHECK(!state.startJob("second", other, source));
    CHECK(!state.scheduleReboot());
    CHECK(!state.beginStorage());
    state.finishIfPossible();
    CHECK(state.jobActive(id));
    state.setPrintPolicy(true, true);
    CHECK(state.jobPhase(id) == app::JobPhase::Held);
    CHECK(!state.confirmHeld(id, 123));
    CHECK(!state.heldChallenge(id + 1, 123));
    CHECK(!state.heldChallenge(id, 0));
    CHECK(state.heldChallenge(id, 123));
    CHECK(!state.confirmHeld(id + 1, 123));
    CHECK(!state.confirmHeld(id, 124));
    CHECK(state.heldChallenge(id, 456));
    CHECK(!state.confirmHeld(id, 123));
    testClockMs += l310::kConfirmationMs;
    CHECK(!state.confirmHeld(id, 456));
    CHECK(state.heldChallenge(id, 789));
    testClockMs += l310::kConfirmationMs - 1;
    CHECK(state.confirmHeld(id, 789));
    CHECK(!state.confirmHeld(id, 789));
    app::Snapshot view;
    state.snapshot(view);
    CHECK(view.job.quietConfirmed);
    state.setPrintPolicy(false, false);
    CHECK(state.jobPhase(id) == app::JobPhase::Receiving);
    finish(state, id);
    state.setPrintPolicy(true, true);
    CHECK(state.startJob("next", other, source));
    CHECK(state.jobPhase(other) == app::JobPhase::Held);
    CHECK(!state.confirmHeld(other, 789));
    state.abortJob(id, "wrong id", true);
    CHECK(state.jobActive(other));
    state.abortJob(other, "cancel held", true);
    state.tcpClosed(other);
    state.finishIfPossible();
    state.snapshot(view);
    CHECK(!view.active && !view.recoveryRequired);
    CHECK(view.job.phase == app::JobPhase::Canceled);
    state.setPrintPolicy(true, false);
    CHECK(state.startJob("daytime", id, source));
    state.setPrintPolicy(true, true);
    CHECK(state.jobPhase(id) == app::JobPhase::Receiving);
    finish(state, id);
    CHECK(state.startJob("night", id, source));
    state.setPrintPolicy(true, false);
    CHECK(state.jobPhase(id) == app::JobPhase::Receiving);
    CHECK(!state.confirmHeld(id, 789));
    finish(state, id);
  }
}

void timeoutTest() {
  testClockMs = UINT32_MAX - 500ULL;
  app::State state;
  ready(state);
  state.setPrintPolicy(true, true);
  uint32_t id = 0;
  CHECK(state.startJob("held", id, app::JobSource::Ipp));
  testClockMs += l310::kHeldLimitMs - 1;
  state.setPrintPolicy(true, true);
  CHECK(state.jobActive(id));
  ++testClockMs;
  state.setPrintPolicy(true, false);
  CHECK(!state.jobActive(id));
  state.finishIfPossible();
  app::Snapshot view;
  state.snapshot(view);
  CHECK(!view.active && !view.recoveryRequired && view.job.forwarded == 0);
  CHECK(view.job.phase == app::JobPhase::Canceled);
  state.restoreRecovery();
  CHECK(!state.startJob("locked", id, app::JobSource::Ipp));
  CHECK(state.clearRecovery());
  CHECK(state.startJob("resumed", id, app::JobSource::Ipp));
}

void admissionBoundaryTest() {
  testClockMs = 1000;
  app::State state;
  ready(state);
  state.setPrintPolicy(true, false);
  CHECK(admissionClock.synchronize(1794240000LL + 3599, testClockMs));
  state.setPrintPolicyCheck([]() { return admissionClock.blocked(testClockMs); });
  ++testClockMs;
  uint32_t id = 0;
  CHECK(state.startJob("00:59:59", id, app::JobSource::Ipp));
  finish(state, id);
  testClockMs += 999;
  // The policy tick still says daytime; admission must use the current second.
  CHECK(state.startJob("01:00:00", id, app::JobSource::Ipp));
  CHECK(state.jobPhase(id) == app::JobPhase::Held);
  testClockMs += 7*3600000;
  state.setPrintPolicy(true, false);
  CHECK(state.jobPhase(id) == app::JobPhase::Receiving);
  finish(state, id);
}

int main() {
  timeTest();
  gateTest();
  timeoutTest();
  admissionBoundaryTest();
  std::cout << "QUIET HOURS TESTS PASSED (" << checks << " checks)\n";
}
