#include "core.h"
#include "state.h"
#include "network_core.h"
#include "photo_core.h"
#include "gp_memory_core.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

uint64_t testClockMs = 0;
int checks = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
  std::cerr << "FAIL line " << __LINE__ << ": " #condition "\n"; std::exit(1); \
} } while (false)

app::ApSettings fixtureAp() {
  app::ApSettings settings;
  std::strcpy(settings.ssid, "L310-Test");
  std::strcpy(settings.password, "fixture-pass");
  return settings;
}

void ringTest() {
  std::array<uint8_t, 11> storage{};
  l310::ByteRing ring;
  ring.init(storage.data(), storage.size());
  std::array<uint8_t, 16> source{};
  for (unsigned i = 0; i < source.size(); ++i) source[i] = i;
  std::array<uint8_t, 16> output{};
  CHECK(ring.write(source.data(), 16) == 11);
  CHECK(ring.free() == 0);
  CHECK(ring.peek(output.data(), 3) == 3);
  CHECK(ring.size() == 11);
  CHECK(ring.consume(7) == 7);
  CHECK(ring.write(source.data() + 11, 5) == 5);
  CHECK(ring.read(output.data(), 16) == 9);
  for (unsigned i = 0; i < 9; ++i) CHECK(output[i] == i + 7);
  CHECK(ring.free() == storage.size());
  ring.clear();
  l310::ByteRing empty;
  CHECK(empty.write(source.data(), 16) == 0);
  CHECK(empty.read(output.data(), 16) == 0);
}

void largeStreamTest() {
  std::mt19937 random(310);
  std::vector<uint8_t> input(40 * 1024 * 1024);
  for (auto& byte : input) byte = static_cast<uint8_t>(random());
  std::array<uint8_t, 128 * 1024> storage{};
  std::array<uint8_t, 4096> output{};
  l310::ByteRing ring;
  ring.init(storage.data(), storage.size());
  size_t written = 0, forwarded = 0, peak = 0;
  while (forwarded < input.size()) {
    const size_t requested = std::min(static_cast<size_t>(random() % 7000 + 1), input.size() - written);
    written += ring.write(input.data() + written, requested);
    peak = std::max(peak, ring.size());
    const size_t copied = ring.peek(output.data(), random() % output.size() + 1);
    const size_t confirmed = copied && random() % 5 == 0 ? std::max(size_t{1}, copied / 2) : copied;
    CHECK(confirmed <= input.size() - forwarded);
    CHECK(std::memcmp(output.data(), input.data() + forwarded, confirmed) == 0);
    CHECK(ring.consume(confirmed) == confirmed);
    forwarded += confirmed;
    CHECK(ring.size() <= storage.size());
  }
  CHECK(written == input.size());
  CHECK(ring.size() == 0);
  std::cout << "[PASS] 40 MiB exact streaming; bounded peak=" << peak << " bytes\n";
}

std::vector<uint8_t> configuration() {
  std::vector<uint8_t> result = {
    9,2,0,0,3,1,0,0x80,50,
    9,4,0,0,1,3,1,1,0, 7,5,0x81,3,8,0,10,
    9,4,3,0,1,7,1,1,0, 7,5,0x02,2,64,0,0,
    9,4,4,0,2,7,1,2,0, 7,5,0x07,2,64,0,0, 7,5,0x87,2,64,0,0
  };
  result[2] = static_cast<uint8_t>(result.size());
  result[3] = static_cast<uint8_t>(result.size() >> 8);
  return result;
}

void descriptorTest() {
  auto data = configuration();
  l310::PrinterInterface selected;
  CHECK(l310::findPrinterInterface(data.data(), data.size(), selected));
  CHECK(selected.number == 4 && selected.protocol == 2);
  CHECK(selected.outAddress == 7 && selected.inAddress == 0x87);
  data[9 + 16 + 16 + 3] = 1;
  CHECK(l310::findPrinterInterface(data.data(), data.size(), selected));
  CHECK(selected.number == 3 && selected.protocol == 1);
  data = configuration();
  data[9 + 16 + 16 + 7] = 3;
  CHECK(l310::findPrinterInterface(data.data(), data.size(), selected));
  CHECK(selected.protocol == 1);
  data = configuration();
  data[9] = 0;
  CHECK(!l310::findPrinterInterface(data.data(), data.size(), selected));
  data = configuration();
  CHECK(!l310::findPrinterInterface(data.data(), data.size() - 1, selected));
  data = configuration();
  data[2] = 255;
  CHECK(!l310::findPrinterInterface(data.data(), data.size(), selected));
  CHECK(!l310::findPrinterInterface(nullptr, 0, selected));
  std::cout << "[PASS] Printer Class selection / malformed descriptors / protocol 3 exclusion\n";
}

void statusAndTimerTest() {
  auto port = l310::decodePortStatus(0x18);
  CHECK(port.noError && port.selected && !port.paperEmpty);
  port = l310::decodePortStatus(0x38);
  CHECK(port.paperEmpty);
  port = l310::decodePortStatus(0x10);
  CHECK(!port.noError && port.selected);
  const std::string id = "MFG:EPSON;MDL:L310 Series;CMD:ESCPR;";
  std::vector<uint8_t> data{0, static_cast<uint8_t>(id.size() + 2)};
  data.insert(data.end(), id.begin(), id.end());
  char text[128], model[40];
  bool truncated = false;
  CHECK(l310::decodeDeviceId(data.data(), data.size(), text, sizeof(text), truncated) == id.size());
  CHECK(!truncated);
  CHECK(l310::deviceIdField(text, "MDL", model, sizeof(model)));
  CHECK(std::strcmp(model, "L310 Series") == 0);
  CHECK(!l310::deviceIdField(text, "MODEL", model, sizeof(model)));
  CHECK(l310::decodeDeviceId(data.data(), data.size() - 5, text, sizeof(text), truncated) == id.size() - 5);
  CHECK(truncated);
  CHECK(l310::decodeDeviceId(data.data(), data.size(), text, 3, truncated) == 2);
  CHECK(truncated);
  CHECK(l310::elapsed(16, UINT32_MAX - 16, 32));
  CHECK(l310::deadlineReached(5, UINT32_MAX - 3));
  CHECK(!l310::deadlineReached(UINT32_MAX - 3, 5));
  const uint64_t period = 72ULL * 3600000;
  CHECK(!l310::maintenanceDue(period - 1, 0, 72, true, false));
  CHECK(l310::maintenanceDue(period, 0, 72, true, false));
  CHECK(!l310::maintenanceDue(period, 0, 72, true, true));
  CHECK(!l310::maintenanceDue(period, 0, 72, false, false));
  CHECK(!l310::maintenanceDue(period, 1, 72, true, false));
  CHECK(!l310::maintenanceDue(period, 0, 0, true, false));
  CHECK(!l310::maintenanceDue(period, 0, 8761, true, false));
  CHECK(!l310::maintenanceDue(1, 10, 1, true, false));
  std::cout << "[PASS] IEEE1284 ID / status bits / millis wrap / 72h idle boundary\n";
}

void passwordTest() {
  CHECK(app::validApPassword("testpass"));
  CHECK(!app::validApPassword(nullptr));
  CHECK(!app::validApPassword(""));
  CHECK(!app::validApPassword("1234567"));
  CHECK(app::validApPassword(std::string(63, 'A').c_str()));
  CHECK(!app::validApPassword(std::string(64, 'A').c_str()));
  CHECK(!app::validApPassword("1234567\n"));
  CHECK(!app::validApPassword("1234567\xff"));
  CHECK(!app::validApPassword(app::ApSettings{}.password));
  std::cout << "[PASS] No shared WPA2 default / 8-63 printable ASCII / invalid password rejection\n";
}

void allocationTest() {
  CHECK(l310_gp_allocation_size(0, 12) == 0);
  CHECK(l310_gp_allocation_size(2032, 12) == 2032);
  CHECK(l310_gp_allocation_size(524288, 12) == 540660);
  CHECK(l310_gp_allocation_size(524280, 12) == l310_gp_allocation_size(524288, 12));
  CHECK(l310_gp_allocation_size(SIZE_MAX, 12) == 0);
  for (const size_t overhead : {size_t{0}, size_t{12}, size_t{16}, size_t{20}}) {
    for (size_t bytes = 32768; bytes < 8 * 1024 * 1024; bytes += 811) {
      const size_t padded = l310_gp_allocation_size(bytes, overhead);
      CHECK(padded >= bytes);
      size_t quantum = 1024;
      while (quantum <= (bytes + overhead) / 64) quantum *= 2;
      CHECK((padded + overhead) % quantum == 0);
      CHECK(padded - bytes < quantum);
    }
  }
  std::cout << "[PASS] TLSF-bin padding / heap poison overhead / large curve block reuse sizes\n";
}

void ready(app::State& state) {
  CHECK(state.begin());
  state.setPrintPolicy(true, false);
  app::ApSettings settings;
  std::strcpy(settings.ssid, "L310-Direct-Test");
  state.setNetwork(settings, true, 1);
  app::Printer printer;
  printer.hostReady = true;printer.connected = true;printer.ready = true;
  std::strcpy(printer.model, "L310 Series");
  state.setPrinter(printer);
}

void stateTest() {
  app::State state;
  ready(state);
  uint32_t id = 0, other = 0;
  uint8_t input[8000], output[4096];
  for (size_t i = 0; i < sizeof(input); ++i) input[i] = static_cast<uint8_t>(i);
  CHECK(state.startJob("192.168.4.2", id));
  CHECK(!state.startJob("192.168.4.3", other));
  CHECK(state.appendInput(id, input, 13));
  CHECK(state.prepareOutput(output, sizeof(output), other) == 13);
  CHECK(std::memcmp(output, input, 13) == 0);
  state.inputEof(id);
  state.finishIfPossible();
  app::Snapshot view;
  state.snapshot(view);
  CHECK(view.active && view.outBusy && view.queued == 13);
  state.completeOutput(id, true, 13, 13, nullptr);
  testClockMs += 100;
  state.finishIfPossible();
  state.snapshot(view);
  CHECK(!view.active && view.job.phase == app::JobPhase::Forwarded);
  CHECK(view.job.received == 13 && view.job.forwarded == 13);
  CHECK(!state.startJob("192.168.4.2", other));
  state.tcpClosed(id);
  CHECK(state.startJob("192.168.4.2", id));
  CHECK(state.appendInput(id, input, sizeof(input)));
  CHECK(state.prepareOutput(output, sizeof(output), other) == sizeof(output));
  state.abortJob("cancel", true);
  state.completeOutput(id, true, 3000, sizeof(output), nullptr);
  state.finishIfPossible();
  state.snapshot(view);
  CHECK(view.active && view.job.forwarded == 3000 && view.queued == 5000);
  state.tcpClosed(id);
  state.finishIfPossible();
  state.snapshot(view);
  CHECK(!view.active && view.queued == 0 && view.recoveryRequired);
  CHECK(view.job.phase == app::JobPhase::Canceled);
  CHECK(!state.startJob("192.168.4.2", other));
  CHECK(state.clearRecovery());
  CHECK(state.startJob("192.168.4.2", id));
  CHECK(state.appendInput(id, input, sizeof(output)));
  CHECK(state.prepareOutput(output, sizeof(output), other) == sizeof(output));
  state.completeOutput(id, false, 2048, sizeof(output), "failed");
  state.tcpClosed(id);
  state.finishIfPossible();
  state.snapshot(view);
  CHECK(view.job.phase == app::JobPhase::Failed && view.job.forwarded == 0);
  CHECK(view.queued == 0 && view.recoveryRequired);
  CHECK(state.clearRecovery());
  CHECK(state.startJob("192.168.4.2", id));
  CHECK(state.prepareInput());
  CHECK(!state.prepareInput());
  state.completeInput(input, 512, true, false, nullptr);
  CHECK(state.peekReply(output, sizeof(output)) == 512);
  state.consumeReply(id, 15);
  CHECK(state.peekReply(output, sizeof(output)) == 497);
  CHECK(std::memcmp(output, input + 15, 497) == 0);
  state.inputEof(id);
  state.finishIfPossible();
  state.tcpClosed(id);
  CHECK(state.startJob("auto", id, app::JobSource::Maintenance));
  CHECK(!state.prepareInput());
  CHECK(!state.startJob("192.168.4.2", other));
  CHECK(state.appendInput(id, input, 13));
  CHECK(state.prepareOutput(output, sizeof(output), other) == 13);
  state.completeOutput(id, true, 13, 13, nullptr);
  state.inputEof(id);
  state.finishIfPossible();
  state.snapshot(view);
  CHECK(!view.active && view.tcpClosed && view.job.source == app::JobSource::Maintenance);
  CHECK(state.beginStorage());
  CHECK(!state.startJob("192.168.4.2", other));
  CHECK(!state.scheduleSettings(fixtureAp()));
  state.endStorage();
  CHECK(state.scheduleSettings(fixtureAp()));
  CHECK(!state.startJob("192.168.4.2", other));
  state.settingsApplied();
  CHECK(state.startJob("192.168.4.2", other));
  CHECK(view.lastActivityMs == testClockMs);
  std::cout << "[PASS] EOF draining / no replay / cancel barrier / bidirectional bytes / maintenance exclusion / storage barrier\n";
}

void completionTest() {
  app::State state;
  ready(state);
  uint32_t id = 0, transfer = 0;
  uint8_t bytes[32] = {};
  CHECK(state.jobPhase(0) == app::JobPhase::Idle);
  CHECK(state.startJob("IPP", id, app::JobSource::Ipp));
  CHECK(state.jobPhase(id) == app::JobPhase::Receiving);
  CHECK(state.appendInput(id, bytes, sizeof(bytes)));
  CHECK(state.prepareOutput(bytes, sizeof(bytes), transfer) == sizeof(bytes));
  state.inputEof(id);
  CHECK(state.jobPhase(id) == app::JobPhase::Draining);
  state.completeOutput(id, false, 0, sizeof(bytes), "Final USB transfer failed");
  CHECK(!state.jobActive(id));
  CHECK(state.jobPhase(id) == app::JobPhase::Draining);
  state.finishIfPossible();
  CHECK(state.jobPhase(id) == app::JobPhase::Failed);
  CHECK(state.clearRecovery());
  const uint32_t failedId = id;
  CHECK(state.startJob("next IPP", id, app::JobSource::Ipp));
  CHECK(state.jobPhase(failedId) == app::JobPhase::Failed);
  state.abortJob(failedId, "Stale job must not cancel the next one");
  CHECK(state.jobActive(id));
  state.inputEof(id);
  state.finishIfPossible();
  CHECK(state.jobPhase(id) == app::JobPhase::Forwarded);
  CHECK(state.jobPhase(UINT32_MAX) == app::JobPhase::Idle);
  std::cout << "[PASS] Late USB failure / settled completion / ID-scoped archived result\n";
}

void networkTest() {
  app::StationSettings station;
  CHECK(app::validStationSettings(station));
  station.enabled = true;
  CHECK(!app::validStationSettings(station));
  std::strcpy(station.ssid, "Internal WiFi");
  std::strcpy(station.password, "fixture-pass");
  CHECK(app::validStationSettings(station));
  station.open = true;
  CHECK(!app::validStationSettings(station));
  station.password[0] = '\0';
  CHECK(app::validStationSettings(station));
  station.open = false;
  std::memset(station.password, 'a', 64);
  station.password[64] = '\0';
  CHECK(app::validStationSettings(station));
  station.password[0] = 'z';
  CHECK(!app::validStationSettings(station));
  CHECK(l310::provisioningApAddress(0xc0a81f5a, 0xffffff00) == 0xc0a80401);
  CHECK(l310::provisioningApAddress(0xc0a80402, 0xffffff00) == 0xac1e0401);
  CHECK(l310::provisioningApAddress(0xac1e0002, 0xffff0000) == 0xc0a80401);
  CHECK(l310::provisioningApAddress(0, 0) == 0xc0a80401);
  CHECK(l310::ipv4SubnetsOverlap(0xc0a80001, 0xffff0000, 0xc0a80401, 0xffffff00));
  CHECK(l310::stationRetryDelay(0) == 2000);
  CHECK(l310::stationRetryDelay(20) == 60000);
  app::State state;
  ready(state);
  state.setNetwork(app::ApSettings{}, false, 0);
  app::StationStatus status;
  uint32_t id = 0;
  CHECK(!state.startJob("LAN", id));
  status.connected = true;
  state.setStation(status);
  CHECK(state.startJob("LAN", id));
  state.inputEof(id);
  state.tcpClosed(id);
  state.finishIfPossible();
  CHECK(state.scheduleStationSettings(station) == false);
  std::strcpy(station.password, "fixture-pass");
  CHECK(state.scheduleStationSettings(station));
  app::ApSettings ap = fixtureAp();
  CHECK(!state.takeSettings(ap));
  app::StationSettings queued;
  CHECK(state.takeStationSettings(queued));
  CHECK(!state.takeStationSettings(queued));
  CHECK(!state.scheduleSettings(ap));
  CHECK(!state.startJob("LAN", id));
  state.settingsApplied();
  CHECK(state.scheduleSettings(ap));
  CHECK(!state.takeStationSettings(queued));
  CHECK(state.takeSettings(ap));
  state.settingsApplied();
  CHECK(state.beginNetwork());
  CHECK(!state.beginNetwork());
  CHECK(!state.startJob("LAN", id));
  CHECK(!state.beginStorage());
  CHECK(!state.scheduleSettings(ap));
  CHECK(!state.scheduleStationSettings(station));
  CHECK(!state.scheduleReboot());
  state.endNetwork();
  for (unsigned trial = 0; trial < 100; ++trial) {
    std::atomic<bool> go{false};
    bool networkWon = false, printWon = false;
    std::thread scanner([&] {
      while (!go.load()) std::this_thread::yield();
      networkWon = state.beginNetwork();
    });
    std::thread printer([&] {
      while (!go.load()) std::this_thread::yield();
      printWon = state.startJob("LAN", id);
    });
    go.store(true);
    scanner.join();
    printer.join();
    CHECK(networkWon != printWon);
    if (networkWon) state.endNetwork();
    else {
      state.inputEof(id);
      state.tcpClosed(id);
      state.finishIfPossible();
    }
  }
  std::cout << "[PASS] STA validation / overlapping subnets / retry limits / LAN-only job / config exclusion\n";
}

void photoTest() {
  CHECK(l310::validPhotoFrame(0, 4096, 0, 6049319));
  CHECK(!l310::validPhotoFrame(1, 4096, 0, 6049319));
  CHECK(!l310::validPhotoFrame(0, 4097, 0, 6049319));
  CHECK(!l310::validPhotoFrame(0, 0, 0, 6049319));
  CHECK(!l310::validPhotoFrame(6049000, 512, 6049000, 6049319));
  CHECK(!l310::validPhotoFrame(UINT32_MAX, 16, UINT32_MAX, 6049319));
  l310::PrinterInterface interface;
  interface.valid = true;
  interface.number = interface.alternate = 0;
  interface.protocol = 2;
  interface.outAddress = 0x04;
  interface.inAddress = 0x83;
  interface.outMaxPacket = interface.inMaxPacket = 64;
  CHECK(l310::isPhotoTestL310(0x04b8, 0x007b, "EPSON L310 Series", interface));
  CHECK(!l310::isPhotoTestL310(0x04b8, 0x007b, "Another Epson", interface));
  CHECK(!l310::isPhotoTestL310(0x04b8, 0x0001, "L310 Series", interface));
  interface.protocol = 3;
  CHECK(!l310::isPhotoTestL310(0x04b8, 0x007b, "L310 Series", interface));
  app::State state;
  ready(state);
  uint32_t id = 0, other = 0;
  if (app::kProduction) {
    CHECK(!state.startJob("obsolete photo", id, app::JobSource::PhotoTest));
    CHECK(state.startJob("IPP raster", id, app::JobSource::Ipp));
    CHECK(state.prepareInput());
    state.completeInput(nullptr, 0, true, false, nullptr);
    state.inputEof(id);
    state.finishIfPossible();
    CHECK(!state.jobActive(id));
    std::cout << "[PASS] Production excludes fixed photo replay / IPP transport and replies\n";
    return;
  }
  uint8_t bytes[13] = {}, reply[512] = {};
  CHECK(state.startJob("photo", id, app::JobSource::PhotoTest));
  CHECK(!state.startJob("LAN", other));
  CHECK(!state.scheduleSettings(fixtureAp()));
  CHECK(!state.scheduleStationSettings(app::StationSettings{}));
  CHECK(state.prepareInput());
  state.completeInput(bytes, sizeof(bytes), true, false, nullptr);
  CHECK(state.peekReply(reply, sizeof(reply)) == sizeof(bytes));
  state.consumeReply(id, sizeof(bytes));
  CHECK(state.appendInput(id, bytes, sizeof(bytes)));
  state.abortJob(id + 1, "wrong owner");
  app::Snapshot view;
  state.snapshot(view);
  CHECK(!view.abortRequested);
  state.abortJob(id, "photo interrupted");
  state.finishIfPossible();
  state.snapshot(view);
  CHECK(view.recoveryRequired && !view.active && view.tcpClosed);
  CHECK(!state.startJob("photo replay", other, app::JobSource::PhotoTest));
  CHECK(state.clearRecovery());
  CHECK(state.startJob("LAN", other));
  state.abortJob(id, "stale photo worker");
  state.snapshot(view);
  CHECK(!view.abortRequested && view.job.id == other);
  std::cout << "[PASS] L310 identity gate / UART frame bounds / photo exclusivity / replies / owned cancellation / no replay\n";
}

void standalonePhotoTest() {
  app::State state;
  ready(state);
  state.setNetwork(app::ApSettings{}, false, 0);
  uint32_t id = 0;
  CHECK(!state.startJob("offline TCP", id, app::JobSource::Tcp));
  CHECK(!state.startJob("offline maintenance", id, app::JobSource::Maintenance));
  CHECK(state.startJob("offline photo", id, app::JobSource::PhotoTest) == app::kPhotoTest);
  if (app::kPhotoTest) {
    app::Snapshot view;
    state.snapshot(view);
    CHECK(view.active && view.tcpClosed && !view.networkReady());
    state.inputEof(id);
    state.finishIfPossible();
    CHECK(state.beginStorage());
    CHECK(!state.startJob("photo during upload", id, app::JobSource::PhotoTest));
    state.endStorage();
    app::Printer printer;
    state.setPrinter(printer);
    CHECK(!state.startJob("photo without printer", id, app::JobSource::PhotoTest));
  }
  std::cout << "[PASS] Standalone photo network exemption scoped to test firmware / transport guards\n";
}

int main() {
  ringTest();
  largeStreamTest();
  descriptorTest();
  statusAndTimerTest();
  passwordTest();
  allocationTest();
  stateTest();
  completionTest();
  networkTest();
  photoTest();
  standalonePhotoTest();
  std::cout << "ALL TESTS PASSED (" << checks << " checks)\n";
}
