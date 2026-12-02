#pragma once

#include <stddef.h>
#include <stdint.h>
#include "core.h"

namespace l310 {
constexpr size_t kProbeConfigBytes = 1024;
constexpr size_t kProbeIdBytes = 1024;
constexpr size_t kProbeInterfaces = 16;
constexpr size_t kProbeEndpoints = 32;

struct ProbeInterface {
  uint8_t number = 0;
  uint8_t alternate = 0;
  uint8_t deviceClass = 0;
  uint8_t subclass = 0;
  uint8_t protocol = 0;
  uint8_t endpoints = 0;
};

struct ProbeEndpoint {
  uint8_t interfaceNumber = 0;
  uint8_t alternate = 0;
  uint8_t address = 0;
  uint8_t attributes = 0;
  uint16_t maxPacket = 0;
  uint8_t interval = 0;
};

struct ProbeConfiguration {
  ProbeInterface interfaces[kProbeInterfaces] = {};
  ProbeEndpoint endpoints[kProbeEndpoints] = {};
  uint8_t interfaceCount = 0;
  uint8_t endpointCount = 0;
  bool truncated = false;
  bool malformed = false;
};

struct ProbeRecord {
  uint32_t capturedUptimeMs = 0;
  uint16_t vid = 0;
  uint16_t pid = 0;
  uint16_t configurationBytes = 0;
  uint16_t storedConfigurationBytes = 0;
  uint16_t rawIdBytes = 0;
  uint8_t address = 0;
  uint8_t speed = 0;
  uint8_t activeConfiguration = 0;
  uint8_t portBits = 0;
  bool idTruncated = false;
  bool statusValid = false;
  uint8_t deviceDescriptor[18] = {};
  uint8_t configuration[kProbeConfigBytes] = {};
  uint8_t rawDeviceId[kProbeIdBytes] = {};
  char manufacturer[96] = {};
  char product[96] = {};
  char serial[96] = {};
  char deviceId[kProbeIdBytes + 1] = {};
  char idError[96] = {};
  char statusError[96] = {};
  ProbeConfiguration parsed;
};

struct ProbePacket {
  uint32_t magic = 0x4c335042;
  uint32_t schema = 1;
  uint32_t sequence = 0;
  ProbeRecord record;
  uint32_t checksum = 0;
};

// Printer protocol 3 is inspected, but never treated as a RAW bulk stream.
void resetProbeRecord(ProbeRecord& record);
bool inspectProbeConfiguration(const uint8_t* data, size_t length,
                               ProbeConfiguration& report, PrinterInterface& selected);
uint32_t probeCrc32(const uint8_t* data, size_t length);
void sealProbePacket(ProbePacket& packet);
bool validProbePacket(const ProbePacket& packet);
}  // namespace l310
