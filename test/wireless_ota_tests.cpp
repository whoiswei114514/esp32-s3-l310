#include "ota_image_core.h"
#include "state.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

uint64_t testClockMs = 0;
namespace {
unsigned checks = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
  std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #condition); std::exit(1); \
} } while (false)

void le32(uint8_t* bytes, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) bytes[i] = value >> (8 * i);
}

void imageTests() {
  std::array<uint8_t, l310::kOtaPrefixBytes> bytes{};
  bytes[0] = 0xe9;
  bytes[1] = 5;
  bytes[12] = 9;
  bytes[23] = 1;
  le32(bytes.data() + 28, 1024);
  le32(bytes.data() + 32, 0xabcd5432);
  std::memcpy(bytes.data() + 288, l310::kOtaProduct, 16);
  le32(bytes.data() + 304, l310::kOtaSlotBytes);
  le32(bytes.data() + 308, l310::kOtaStorageAddress);
  le32(bytes.data() + 312, l310::kOtaStorageBytes);
  le32(bytes.data() + 316, l310::kOtaSecondSlotAddress);
  CHECK(l310::validOtaPrefix(bytes.data(), bytes.size(), 2048));
  CHECK(l310::validOtaPrefix(bytes.data(), bytes.size(), l310::kOtaSlotBytes));
  CHECK(!l310::validOtaPrefix(bytes.data(), bytes.size(), l310::kOtaSlotBytes + 1));
  CHECK(!l310::validOtaPrefix(bytes.data(), bytes.size(), bytes.size()));
  CHECK(!l310::validOtaPrefix(nullptr, bytes.size(), 2048));
  for (size_t count = 0; count < bytes.size(); ++count) {
    CHECK(!l310::validOtaPrefix(bytes.data(), count, 2048));
  }
  for (size_t at : {size_t(0), size_t(12), size_t(13), size_t(23), size_t(32),
                   size_t(288), size_t(303), size_t(304), size_t(308), size_t(312), size_t(316)}) {
    const uint8_t saved = bytes[at];
    for (unsigned bit = 0; bit < 8; ++bit) {
      bytes[at] = saved ^ (1u << bit);
      CHECK(!l310::validOtaPrefix(bytes.data(), bytes.size(), 2048));
    }
    bytes[at] = saved;
  }
  bytes[1] = 0;
  CHECK(!l310::validOtaPrefix(bytes.data(), bytes.size(), 2048));
  bytes[1] = 17;
  CHECK(!l310::validOtaPrefix(bytes.data(), bytes.size(), 2048));
  bytes[1] = 1;
  le32(bytes.data() + 28, 287);
  CHECK(!l310::validOtaPrefix(bytes.data(), bytes.size(), 2048));
  le32(bytes.data() + 28, 2048);
  CHECK(!l310::validOtaPrefix(bytes.data(), bytes.size(), 2048));
  CHECK(l310::otaPasswordsEqual("testpass", "testpass"));
  CHECK(!l310::otaPasswordsEqual("testpas", "testpass"));
  CHECK(!l310::otaPasswordsEqual("testpassx", "testpass"));
  CHECK(!l310::otaPasswordsEqual(nullptr, "testpass"));
  CHECK(!l310::otaPasswordsEqual("", ""));
  std::array<char, 65> longPassword;
  longPassword.fill('a');
  longPassword.back() = 0;
  CHECK(!l310::otaPasswordsEqual(longPassword.data(), longPassword.data()));
  longPassword[63] = 0;
  CHECK(l310::otaPasswordsEqual(longPassword.data(), longPassword.data()));
}

void transportTests() {
  app::State state;
  CHECK(state.begin());
  state.setPrintPolicy(true, false);
  app::ApSettings ap;
  std::strcpy(ap.ssid, "L310-OTA-test");
  state.setNetwork(ap, true, 0);
  app::Printer printer;
  printer.ready = printer.connected = printer.hostReady = true;
  state.setPrinter(printer);
  CHECK(!state.finishStorageForReboot());
  uint32_t id = 0;
  CHECK(state.startJob("test", id, app::JobSource::Ipp));
  CHECK(!state.beginStorage());
  CHECK(!state.finishStorageForReboot());
  const uint8_t input[] = {0, 27, 64, 1, 2, 3, 4};
  CHECK(state.appendInput(id, input, sizeof(input)));
  uint8_t output[16];
  uint32_t outputId = 0;
  testClockMs = UINT32_MAX - 9;
  CHECK(state.prepareOutput(output, sizeof(output), outputId) == sizeof(input));
  CHECK(!std::memcmp(input, output, sizeof(input)));
  testClockMs += 30;
  state.completeOutput(id, true, sizeof(input), sizeof(input), nullptr);
  CHECK(state.prepareInput());
  const uint8_t reply[] = {0, 255, 27, 0};
  state.completeInput(reply, sizeof(reply), true, false, nullptr);
  state.inputEof(id);
  state.finishIfPossible();
  app::Snapshot full;
  app::TransportSnapshot small;
  state.snapshot(full);
  state.transportSnapshot(small);
  CHECK(small.job.id == full.job.id && small.job.phase == full.job.phase);
  CHECK(small.queued == full.queued && small.capacity == full.capacity);
  CHECK(small.inputClosed == full.inputClosed && small.active == full.active);
  CHECK(full.job.usbOutWaitMs == 30 && full.job.usbOutMaxMs == 30);
  CHECK(full.job.usbOutTransfers == 1 && full.job.forwarded == sizeof(input));
  CHECK(full.job.usbReplyBytes == sizeof(reply) && full.job.usbInTransfers == 1);
  CHECK(full.history[0].usbOutWaitMs == 30 && full.history[0].usbReplyBytes == sizeof(reply));
  CHECK(state.beginStorage());
  app::StationSettings station;
  CHECK(!state.scheduleStationSettings(station));
  CHECK(!state.startJob("blocked", id));
  CHECK(state.finishStorageForReboot());
  state.snapshot(full);
  CHECK(full.rebootPending && !full.storageBusy);
  CHECK(!state.startJob("blocked", id));
  CHECK(!state.beginStorage());
  CHECK(sizeof(app::TransportSnapshot) < sizeof(app::Snapshot) / 4);
}
}  // namespace

int main() {
  imageTests();
  transportTests();
  std::printf("WIRELESS OTA TESTS PASSED (%u checks)\n", checks);
}
