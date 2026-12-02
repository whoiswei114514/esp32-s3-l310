#include "state.h"
#include <cstdlib>
#include <iostream>

uint64_t testClockMs = 0;
unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << "FAIL " << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
app::Snapshot snapshot(app::State& s) { app::Snapshot v; s.snapshot(v); return v; }
void ready(app::State& s) {
  CHECK(s.begin());
  app::Printer p; p.connected = p.hostReady = p.ready = true; s.setPrinter(p);
  app::ApSettings a; s.setNetwork(a, true, 0); s.setPrintPolicy(true, false);
}
void boundaryAndPolling() {
  testClockMs = 0;
  app::State s; ready(s); s.restoreRecovery();
  CHECK(snapshot(s).recoveryRemainingMs == 900000);
  for (unsigned i=0; i<900; ++i) {
    testClockMs = i * 1000;
    CHECK(snapshot(s).recoveryCounting);
    CHECK(!s.tickRecovery());
    uint32_t rejected=0;
    CHECK(!s.startJob("automatic retry", rejected));
  }
  testClockMs = 899999; CHECK(!s.tickRecovery());
  CHECK(snapshot(s).recoveryRemainingMs == 1);
  testClockMs = 900000; CHECK(s.tickRecovery());
  CHECK(!snapshot(s).recoveryRequired && snapshot(s).recoveryAutoReleases == 1);
  CHECK(!s.tickRecovery());
  uint32_t id=0; CHECK(s.startJob("next",id));
}
void userActivityAndRollover() {
  testClockMs = UINT32_MAX - 100ULL;
  app::State s; ready(s); s.restoreRecovery();
  testClockMs += 899999; s.noteUserActivity();
  CHECK(snapshot(s).recoveryRemainingMs == 900000);
  testClockMs += 899999; CHECK(!s.tickRecovery());
  ++testClockMs; CHECK(s.tickRecovery());
}
void failedTransfers() {
  testClockMs = 100;
  app::State s; ready(s); uint32_t id=0, transfer=0;
  CHECK(s.startJob("failure",id));
  uint8_t b[4]={27,64,0,255}, out[4];
  CHECK(s.appendInput(id,b,4));
  CHECK(s.prepareOutput(out,4,transfer)==4);
  CHECK(s.prepareInput());
  s.abortJob("test USB interruption");
  testClockMs += 900001;
  CHECK(!s.tickRecovery()); CHECK(!snapshot(s).recoveryCounting);
  s.finishIfPossible(); CHECK(snapshot(s).active);
  s.completeOutput(id,false,0,4,"failure");
  s.completeInput(nullptr,0,false,true,nullptr);
  s.finishIfPossible(); CHECK(snapshot(s).active); // TCP owner still open
  testClockMs += 900001; CHECK(!s.tickRecovery());
  s.tcpClosed(id); s.finishIfPossible();
  CHECK(!snapshot(s).active && snapshot(s).queued == 0);
  CHECK(snapshot(s).history[0].phase == app::JobPhase::Failed);
  testClockMs += 899999; CHECK(!s.tickRecovery());
  ++testClockMs; CHECK(s.tickRecovery());
  CHECK(snapshot(s).history[0].phase == app::JobPhase::Failed);
  CHECK(snapshot(s).totalJobs==1 && snapshot(s).totalFailures==1);
  s.setPrintPolicy(true,true);
  CHECK(s.startJob("night",id));
  CHECK(s.jobPhase(id)==app::JobPhase::Held);
  testClockMs += 900001; CHECK(!s.tickRecovery());
  CHECK(s.jobPhase(id)==app::JobPhase::Held);
}
void disconnectedAndBusy() {
  testClockMs=500;
  app::State s; ready(s); s.restoreRecovery();
  CHECK(s.beginStorage());
  testClockMs += 900001; CHECK(!s.tickRecovery());
  s.endStorage();
  testClockMs += 899999; CHECK(!s.tickRecovery());
  app::Printer p; s.setPrinter(p);
  ++testClockMs; CHECK(s.tickRecovery());
  uint32_t id=0; CHECK(!s.startJob("USB absent",id));
  p.connected=p.ready=true; p.fault=true; s.setPrinter(p);
  CHECK(!s.startJob("USB fault",id));
  p.fault=false; s.setPrinter(p); CHECK(s.startJob("reconnected",id));
}
void activeAndManual() {
  testClockMs=100;
  app::State s; ready(s); uint32_t id=0;
  CHECK(s.startJob("slow but active",id));
  testClockMs += 900001; CHECK(!s.tickRecovery()); CHECK(snapshot(s).active);
  s.abortJob("empty canceled",true); s.tcpClosed(id); s.finishIfPossible();
  CHECK(!snapshot(s).recoveryRequired);
  s.restoreRecovery(); CHECK(s.clearRecovery());
  testClockMs += 900001; CHECK(!s.tickRecovery());
}
int main() {
  boundaryAndPolling(); userActivityAndRollover(); failedTransfers();
  disconnectedAndBusy(); activeAndManual();
  std::cout << "RECOVERY TESTS PASSED (" << checks << " checks)\n";
}
