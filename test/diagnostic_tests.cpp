#include "diagnostic_core.h"
#include "config.h"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

namespace {
unsigned checks = 0;
void check(bool condition) {
  ++checks;
  if (!condition) {
    std::cerr << "Diagnostic check " << checks << " failed\n";
    std::exit(1);
  }
}
}

int main() {
  check(app::kUsbDiagnostic && app::kProbeOnly);
  check(std::string(app::kFirmwareVersion) == "0.4.2-usbdiag");
  check(app::kUsbClientStackBytes == 12288);
  l310::DiagnosticPacket packet;
  l310::sealDiagnosticPacket(packet);
  check(l310::validDiagnosticPacket(packet));
  packet.boot = 10;
  check(!l310::validDiagnosticPacket(packet));
  packet.stage = l310::DiagnosticStage::EnumerateOriginal;
  for (unsigned i = 0; i < 200; ++i) {
    l310::appendDiagnosticEvent(packet, i, "usb_event", i, -1, "test");
    check(packet.next < l310::kDiagnosticEvents);
    check(packet.count <= l310::kDiagnosticEvents);
  }
  check(packet.count == l310::kDiagnosticEvents);
  check(packet.next == 200 % l310::kDiagnosticEvents);
  const unsigned first = (packet.next + l310::kDiagnosticEvents - packet.count) %
      l310::kDiagnosticEvents;
  for (unsigned i = 0; i < packet.count; ++i) {
    const auto& event = packet.events[(first + i) % l310::kDiagnosticEvents];
    check(event.ms == 200 - l310::kDiagnosticEvents + i);
    check(event.stage == l310::DiagnosticStage::EnumerateOriginal);
  }
  const std::string longText(300, 'x');
  l310::appendDiagnosticEvent(packet, 201, longText.c_str(), 0, 0, longText.c_str());
  const auto& truncated = packet.events[(packet.next + l310::kDiagnosticEvents - 1) %
      l310::kDiagnosticEvents];
  check(truncated.tag[sizeof(truncated.tag) - 1] == '\0');
  check(truncated.text[sizeof(truncated.text) - 1] == '\0');
  l310::sealDiagnosticPacket(packet);
  check(l310::validDiagnosticPacket(packet));
  auto corrupt = packet;
  corrupt.events[first].text[0] ^= 1;
  check(!l310::validDiagnosticPacket(corrupt));
  corrupt = packet;
  corrupt.schema = 1;
  l310::sealDiagnosticPacket(corrupt);
  check(!l310::validDiagnosticPacket(corrupt));
  corrupt = packet;
  corrupt.count = l310::kDiagnosticEvents + 1;
  l310::sealDiagnosticPacket(corrupt);
  check(!l310::validDiagnosticPacket(corrupt));
  corrupt = packet;
  corrupt.next = l310::kDiagnosticEvents;
  l310::sealDiagnosticPacket(corrupt);
  check(!l310::validDiagnosticPacket(corrupt));
  corrupt = packet;
  corrupt.stage = static_cast<l310::DiagnosticStage>(99);
  l310::sealDiagnosticPacket(corrupt);
  check(!l310::validDiagnosticPacket(corrupt));

  l310::DiagnosticMetrics metrics;
  metrics.ms = 10000;
  metrics.loopMs = 9990;
  metrics.hostInstalled = true;
  metrics.daemonInCall = true;
  metrics.daemonEnteredMs = 9990;
  metrics.clientInCall = true;
  metrics.clientEnteredMs = 9990;
  metrics.idleHooksReady = true;
  metrics.idle0Ms = 9990;
  check(l310::diagnosticFaults(metrics, false) == 0);
  metrics.loopMs = metrics.daemonEnteredMs = metrics.clientEnteredMs = metrics.idle0Ms = 10001;
  check(l310::diagnosticFaults(metrics, false) == 0);
  check(!l310::diagnosticOverdue(10000, 10001, 2000));
  check(!l310::diagnosticOverdue(10000, 12001, 2000));
  metrics.loopMs = metrics.daemonEnteredMs = metrics.clientEnteredMs = metrics.idle0Ms = 9990;
  metrics.daemonEnteredMs = 7000;
  check(l310::diagnosticFaults(metrics, false) == l310::DiagnosticDaemonStall);
  metrics.clientEnteredMs = 7000;
  metrics.idle0Ms = 7000;
  check(l310::diagnosticFaults(metrics, false) ==
        (l310::DiagnosticDaemonStall | l310::DiagnosticClientStall |
         l310::DiagnosticIdle0Starved));
  metrics.loopMs = 6000;
  check(l310::diagnosticFaults(metrics, false) ==
        (l310::DiagnosticLoopStall | l310::DiagnosticDaemonStall |
         l310::DiagnosticClientStall | l310::DiagnosticIdle0Starved));
  check(!(l310::diagnosticFaults(metrics, true) & l310::DiagnosticLoopStall));
  metrics.hostInstalled = false;
  check(!(l310::diagnosticFaults(metrics, true) & l310::DiagnosticDaemonStall));
  check(!(l310::diagnosticFaults(metrics, true) & l310::DiagnosticIdle0Starved));

  metrics = l310::DiagnosticMetrics{};
  metrics.ms = 1500;
  metrics.loopMs = std::numeric_limits<uint32_t>::max() - 3000;
  check(l310::diagnosticFaults(metrics, false) == l310::DiagnosticLoopStall);
  for (unsigned i = 0; i <= static_cast<unsigned>(l310::DiagnosticStage::Recovery); ++i) {
    check(std::string(l310::diagnosticStageName(static_cast<l310::DiagnosticStage>(i))) != "invalid");
  }
  std::cout << "Diagnostic tests passed: " << checks << " checks\n";
}
