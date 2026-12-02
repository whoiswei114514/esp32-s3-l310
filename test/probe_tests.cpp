#include "probe_core.h"
#include "state.h"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

uint64_t testClockMs = 0;
int checks = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
  std::cerr << "FAIL line " << __LINE__ << ": " #condition "\n"; std::exit(1); \
} } while (false)

int main() {
  std::vector<uint8_t> data = {
    9,2,48,0,2,1,0,0x80,50,
    9,4,0,0,1,3,1,1,0, 7,5,0x81,3,8,0,10,
    9,4,1,0,2,7,1,3,0, 7,5,0x02,2,64,0,0, 7,5,0x82,2,64,0,0
  };
  data[2] = static_cast<uint8_t>(data.size());
  l310::ProbeConfiguration parsed;
  l310::PrinterInterface selected;
  CHECK(l310::inspectProbeConfiguration(data.data(), data.size(), parsed, selected));
  CHECK(parsed.interfaceCount == 2 && parsed.endpointCount == 3);
  CHECK(selected.valid && selected.number == 1 && selected.protocol == 3);
  CHECK(selected.outAddress == 2 && selected.inAddress == 0x82);
  CHECK(!l310::findPrinterInterface(data.data(), data.size(), selected));
  CHECK(parsed.endpoints[0].attributes == 3 && parsed.endpoints[0].maxPacket == 8);
  data[9] = 0;
  CHECK(!l310::inspectProbeConfiguration(data.data(), data.size(), parsed, selected));
  CHECK(parsed.malformed && !selected.valid);
  CHECK(!l310::inspectProbeConfiguration(nullptr, 0, parsed, selected));
  CHECK(parsed.interfaceCount == 0 && parsed.endpointCount == 0);
  CHECK(l310::probeCrc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xcbf43926);
  l310::ProbePacket packet;
  std::memset(static_cast<void*>(&packet.record), 0xa5, sizeof(packet.record));
  l310::resetProbeRecord(packet.record);
  const auto* recordBytes = reinterpret_cast<const uint8_t*>(&packet.record);
  for (size_t i = 0; i < sizeof(packet.record); ++i) CHECK(recordBytes[i] == 0);
  packet.sequence = 8;
  packet.record.vid = 0x04b8;
  l310::sealProbePacket(packet);
  CHECK(l310::validProbePacket(packet));
  packet.sequence++;
  CHECK(!l310::validProbePacket(packet));
  l310::sealProbePacket(packet);
  CHECK(l310::validProbePacket(packet));
  packet.record.rawIdBytes = 1025;
  l310::sealProbePacket(packet);
  CHECK(!l310::validProbePacket(packet));

  app::State state;
  CHECK(state.begin());
  app::ApSettings settings;
  std::strcpy(settings.ssid, "L310-Probe-Test");
  std::strcpy(settings.password, "fixture-pass");
  state.setNetwork(settings, true, 1);
  app::Printer printer;
  printer.connected = true;
  printer.ready = true;
  state.setPrinter(printer);
  uint32_t id = 0;
  CHECK(!state.startJob("tcp", id, app::JobSource::Tcp));
  CHECK(!state.startJob("maintenance", id, app::JobSource::Maintenance));
  CHECK(!state.startJob("photo", id, app::JobSource::PhotoTest));
  uint8_t bytes[] = {27,64};
  CHECK(!state.appendInput(0, bytes, sizeof(bytes)));
  CHECK(state.prepareOutput(bytes, sizeof(bytes), id) == 0);
  CHECK(state.scheduleSettings(settings));
  std::cout << "PROBE TESTS PASSED (" << checks
            << " checks): descriptors, protocol 3 inspection, CRC, print isolation\n";
}
