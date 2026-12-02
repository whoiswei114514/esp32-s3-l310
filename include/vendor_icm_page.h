#pragma once

#include "vendor_icm.h"

namespace l310 {
namespace vendor {

struct IcmPrintLayout {
  IcmJump jump;
  IcmJumpSizing jumpSizing;
  uint32_t alignment = 0;
  uint32_t pitch = 0;
  uint32_t rasterBytes = 0;
  uint32_t blankBytes = 0;
  int16_t headRows[2] = {};
};

struct IcmDisPolState {
  int16_t head = 0;
  int16_t firstPosition = 0;
  int16_t secondPosition = 0;
};

struct IcmBufferingState {
  int32_t position = 0;
  int32_t end = 0;
  int32_t height = 0;
  int32_t pass = 0;
  int16_t cycle = 1;
  int16_t maximumNozzle = 0;
  uint32_t monoMode = 1;
  uint8_t jobKind = 1;
  uint8_t pageState = 1;
};

// Restores the supported IRAC_StartJob row/jump/head layout calculations.
// This does not allocate buffers or implement the complete job lifecycle.
IcmStatus measureIcmPrintLayout(const PackedPrinterModel& model, uint32_t rowBytes,
                               IcmPrintLayout& output);

// Restores IRAC_StartJob's option/kind overrides and ordinary buffering-height
// recalculation. Flag 2 disables auto-bottom; flag 4 or kind 2 disables POL.
// The original packed resources remain borrowed. This does not allocate job
// storage or implement page construction. Rejections preserve output.
IcmStatus prepareIcmJobControls(const PackedWeaveModel& weave, const PackedIcmModel& source,
                                uint8_t kind, uint32_t flags, int16_t physicalAdjustment,
                                PackedIcmModel& output);

IcmStatus prepareIcmDisPol(const PackedIcmModel& model, int16_t nozzle,
                          int32_t firstPass, int32_t secondPass,
                          IcmDisPolState& output);
IcmStatus updateIcmBuffering(const PackedIcmModel& model, IcmBufferingState& state);

}  // namespace vendor
}  // namespace l310
