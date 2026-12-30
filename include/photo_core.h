#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "core.h"

namespace l310 {
inline bool isPhotoTestL310(uint16_t vid, uint16_t pid, const char* model,
                           const PrinterInterface& interface) {
  if (model && strncmp(model, "EPSON ", 6) == 0) model += 6;
  return vid == 0x04b8 && pid == 0x007b && model &&
      (!strcmp(model, "L310") || !strcmp(model, "L310 Series")) &&
      interface.valid && interface.number == 0 && interface.alternate == 0 &&
      interface.protocol == 2 && interface.outAddress == 0x04 &&
      interface.inAddress == 0x83 && interface.outMaxPacket == 64 &&
      interface.inMaxPacket == 64;
}

inline bool validPhotoFrame(uint32_t offset, uint16_t length, uint32_t expected,
                            uint32_t total) {
  return offset == expected && length && length <= 4096 &&
      offset <= total && length <= total - offset;
}
}  // namespace l310
