#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "probe_core.h"

namespace l310 {
enum class DiagnosticStage : uint32_t {
  Baseline, UsbStarting, EnumerateOriginal, EnumerateYield, ClassQueries, Recovery
};

inline const char* diagnosticStageName(DiagnosticStage stage) {
  switch (stage) {
    case DiagnosticStage::Baseline: return "usb_off";
    case DiagnosticStage::UsbStarting: return "usb_install";
    case DiagnosticStage::EnumerateOriginal: return "enum_original_schedule";
    case DiagnosticStage::EnumerateYield: return "enum_cooperative_schedule";
    case DiagnosticStage::ClassQueries: return "printer_class_reads";
    case DiagnosticStage::Recovery: return "usb_off_recovery";
  }
  return "invalid";
}

enum DiagnosticFault : uint32_t {
  DiagnosticLoopStall = 1, DiagnosticDaemonStall = 2,
  DiagnosticClientStall = 4, DiagnosticIdle0Starved = 8,
  DiagnosticInstallFailed = 16
};

struct DiagnosticMetrics {
  uint32_t ms = 0;
  uint32_t loopMs = 0;
  uint32_t daemonEnteredMs = 0;
  uint32_t daemonReturnedMs = 0;
  uint32_t daemonCalls = 0;
  uint32_t daemonTimeouts = 0;
  uint32_t daemonErrors = 0;
  uint32_t daemonMaxUs = 0;
  uint32_t daemonFastReturns = 0;
  uint32_t clientEnteredMs = 0;
  uint32_t clientReturnedMs = 0;
  uint32_t clientCalls = 0;
  uint32_t clientErrors = 0;
  uint32_t clientMaxUs = 0;
  uint32_t idle0Calls = 0;
  uint32_t idle1Calls = 0;
  uint32_t idle0Ms = 0;
  uint32_t idle1Ms = 0;
  uint32_t internalFree = 0;
  uint32_t internalMinimum = 0;
  uint32_t largestDmaBlock = 0;
  uint32_t daemonStackFree = 0;
  uint32_t clientStackFree = 0;
  uint32_t usbInterruptStatus = 0;
  uint32_t usbPort = 0;
  uint32_t usbConfiguration = 0;
  uint32_t wifiConnected = 0;
  uint32_t wifiDisconnected = 0;
  uint32_t dhcpAssigned = 0;
  uint32_t wifiMode = 0;
  uint32_t wifiStations = 0;
  uint32_t faultFlags = 0;
  bool hostInstalled = false;
  bool daemonInCall = false;
  bool clientInCall = false;
  bool idleHooksReady = false;
  bool apReady = false;
  bool deviceSeen = false;
};

constexpr size_t kDiagnosticEvents = 64;
struct DiagnosticEvent {
  uint32_t ms = 0;
  DiagnosticStage stage = DiagnosticStage::Baseline;
  int32_t value = 0;
  int32_t detail = 0;
  char tag[24] = {};
  char text[64] = {};
};

struct DiagnosticPacket {
  uint32_t magic = 0x4c334447;
  uint32_t schema = 2;
  uint32_t sequence = 0;
  uint32_t boot = 0;
  uint32_t resetReason = 0;
  uint32_t terminationResetReason = 0;
  DiagnosticStage stage = DiagnosticStage::Baseline;
  uint32_t count = 0;
  uint32_t next = 0;
  DiagnosticMetrics metrics;
  DiagnosticEvent events[kDiagnosticEvents];
  uint32_t checksum = 0;
};

inline void appendDiagnosticEvent(DiagnosticPacket& packet, uint32_t ms,
                                  const char* tag, int32_t value, int32_t detail,
                                  const char* text) {
  auto& event = packet.events[packet.next];
  event = DiagnosticEvent{};
  event.ms = ms;
  event.stage = packet.stage;
  event.value = value;
  event.detail = detail;
  snprintf(event.tag, sizeof(event.tag), "%s", tag ? tag : "");
  snprintf(event.text, sizeof(event.text), "%s", text ? text : "");
  packet.next = (packet.next + 1) % kDiagnosticEvents;
  if (packet.count < kDiagnosticEvents) ++packet.count;
}

inline void sealDiagnosticPacket(DiagnosticPacket& packet) {
  packet.checksum = probeCrc32(reinterpret_cast<const uint8_t*>(&packet),
                              offsetof(DiagnosticPacket, checksum));
}

inline bool validDiagnosticPacket(const DiagnosticPacket& packet) {
  return packet.magic == 0x4c334447 && packet.schema == 2 &&
      packet.count <= kDiagnosticEvents && packet.next < kDiagnosticEvents &&
      static_cast<uint32_t>(packet.stage) <=
          static_cast<uint32_t>(DiagnosticStage::Recovery) &&
      packet.checksum == probeCrc32(reinterpret_cast<const uint8_t*>(&packet),
                                    offsetof(DiagnosticPacket, checksum));
}

inline bool diagnosticOverdue(uint32_t now, uint32_t then, uint32_t timeout) {
  // A concurrently refreshed heartbeat can be slightly ahead of a sampled clock.
  return static_cast<int32_t>(now - then) > static_cast<int32_t>(timeout);
}

inline uint32_t diagnosticFaults(const DiagnosticMetrics& metrics, bool reportBusy) {
  uint32_t faults = 0;
  if (!reportBusy && metrics.loopMs && diagnosticOverdue(metrics.ms, metrics.loopMs, 3000)) {
    faults |= DiagnosticLoopStall;
  }
  if (metrics.hostInstalled && metrics.daemonInCall &&
      diagnosticOverdue(metrics.ms, metrics.daemonEnteredMs, 2000)) faults |= DiagnosticDaemonStall;
  if (metrics.clientInCall && diagnosticOverdue(metrics.ms, metrics.clientEnteredMs, 2000)) {
    faults |= DiagnosticClientStall;
  }
  if (metrics.hostInstalled && metrics.idleHooksReady &&
      diagnosticOverdue(metrics.ms, metrics.idle0Ms, 2000)) faults |= DiagnosticIdle0Starved;
  return faults;
}
}  // namespace l310
