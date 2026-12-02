#pragma once

#include "vendor_icm_page.h"

namespace l310 {
namespace vendor {

struct IcmUnitRemap {
  uint16_t planes = 0;
  WeaveWords units;
};

struct IcmRasterDispatch {
  uint8_t functionSlot = 0;
  IcmJumpFamily family = IcmJumpFamily::Normal;
  uint8_t column = 0;
  bool patternUpdated = false;
  int16_t patternUnit = -1;
  uint32_t patternPhase = 0;
  uint16_t patternHead = 0;
  bool complement = false;
  int16_t patternPosition = 0;
};

// Restores the nozzle-flag/plane-remap selection in Windows RVA 0x4f68 and
// Linux ICM_OutputRastergraphicCommand. Unused pattern state is preserved.
IcmStatus selectIcmRasterDispatch(const PackedIcmModel& model, const IcmJump& jump,
                                  const IcmDisPolState& dis, const IcmUnitRemap& remap,
                                  const WeaveSchedule& schedule, size_t nozzle,
                                  uint8_t plane, int32_t sourceOffset,
                                  IcmRasterDispatch& state);

// Derives an executable compact program and, when needed, a 64-byte pattern
// from original resource words. Other pattern-generation families are rejected.
IcmStatus prepareIcmRasterProgram(const PackedIcmModel& model, const IcmJump& jump,
                                  const IcmRasterDispatch& selection,
                                  uint8_t* pattern, size_t patternBytes,
                                  IcmRasterProgram& output);

}  // namespace vendor
}  // namespace l310
