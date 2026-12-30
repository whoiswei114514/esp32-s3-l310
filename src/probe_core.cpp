#include "probe_core.h"
#include <string.h>
#include <new>
#include <type_traits>

namespace l310 {
void resetProbeRecord(ProbeRecord& record) {
  static_assert(std::is_trivially_copyable<ProbeRecord>::value,
                "Byte reset requires a non-owning record");
  // All record fields have zero defaults; clear padding in the same operation.
  memset(static_cast<void*>(&record), 0, sizeof(record));
}

bool inspectProbeConfiguration(const uint8_t* data, size_t length,
                               ProbeConfiguration& report, PrinterInterface& selected) {
  ::new (static_cast<void*>(&report)) ProbeConfiguration{};
  selected = PrinterInterface{};
  if (!data || length < 9 || data[0] < 9 || data[1] != 2) {
    report.malformed = true;
    return false;
  }
  const size_t total = data[2] | (data[3] << 8);
  if (total < data[0] || total > length) {
    report.malformed = true;
    return false;
  }
  uint8_t number = 0, alternate = 0;
  bool haveInterface = false;
  for (size_t offset = data[0]; offset < total;) {
    if (offset + 2 > total || data[offset] < 2 || offset + data[offset] > total) {
      report.malformed = true;
      selected = PrinterInterface{};
      return false;
    }
    const uint8_t* item = data + offset;
    const uint8_t size = item[0], type = item[1];
    if (type == 4) {
      if (size < 9) {
        report.malformed = true;
        selected = PrinterInterface{};
        return false;
      }
      number = item[2];
      alternate = item[3];
      haveInterface = true;
      if (report.interfaceCount < kProbeInterfaces) {
        auto& entry = report.interfaces[report.interfaceCount++];
        entry.number = number;
        entry.alternate = alternate;
        entry.deviceClass = item[5];
        entry.subclass = item[6];
        entry.protocol = item[7];
        entry.endpoints = item[4];
      } else {
        report.truncated = true;
      }
      if (!selected.valid && alternate == 0 && item[5] == 7 && item[6] == 1) {
        selected.valid = true;
        selected.number = number;
        selected.alternate = alternate;
        selected.protocol = item[7];
      }
    } else if (type == 5) {
      if (size < 7 || !haveInterface) {
        report.malformed = true;
        selected = PrinterInterface{};
        return false;
      }
      const uint16_t packet = (item[4] | (item[5] << 8)) & 0x07ff;
      if (report.endpointCount < kProbeEndpoints) {
        auto& entry = report.endpoints[report.endpointCount++];
        entry.interfaceNumber = number;
        entry.alternate = alternate;
        entry.address = item[2];
        entry.attributes = item[3];
        entry.maxPacket = packet;
        entry.interval = item[6];
      } else {
        report.truncated = true;
      }
      if (selected.valid && number == selected.number && alternate == selected.alternate &&
          (item[3] & 3) == 2) {
        if (item[2] & 0x80) {
          selected.inAddress = item[2];
          selected.inMaxPacket = packet;
        } else {
          selected.outAddress = item[2];
          selected.outMaxPacket = packet;
        }
      }
    }
    offset += size;
  }
  return true;
}

uint32_t probeCrc32(const uint8_t* data, size_t length) {
  uint32_t value = 0xffffffff;
  for (size_t i = 0; i < length; ++i) {
    value ^= data[i];
    for (unsigned bit = 0; bit < 8; ++bit) {
      value = (value >> 1) ^ (0xedb88320 & (0 - (value & 1)));
    }
  }
  return ~value;
}

void sealProbePacket(ProbePacket& packet) {
  packet.checksum = probeCrc32(reinterpret_cast<const uint8_t*>(&packet),
                             offsetof(ProbePacket, checksum));
}

bool validProbePacket(const ProbePacket& packet) {
  return packet.magic == 0x4c335042 && packet.schema == 1 &&
         packet.record.storedConfigurationBytes <= kProbeConfigBytes &&
         packet.record.rawIdBytes <= kProbeIdBytes &&
         packet.record.parsed.interfaceCount <= kProbeInterfaces &&
         packet.record.parsed.endpointCount <= kProbeEndpoints &&
         packet.checksum == probeCrc32(reinterpret_cast<const uint8_t*>(&packet),
                                      offsetof(ProbePacket, checksum));
}
}  // namespace l310
