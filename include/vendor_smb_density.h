#pragma once

#include "vendor_halftone.h"

namespace l310 {
namespace vendor {

struct SmbDensityState {
  uint32_t curves[10][256] = {};
  uint8_t colors[10] = {};
  uint8_t channelCount = 0;
  bool allowBlackFallback = true;
  bool initialized = false;
};

struct SmbDensityAdjustmentView {
  const uint8_t* curves[10] = {};
  size_t curveBytes[10] = {};
  uint16_t enabledMask = 0;
  uint8_t channelCount = 0;
  uint8_t entryBytes = 0;
  uint8_t fractionBits = 0;
};

struct SmbDensityWorkspace {
  uint32_t previous[256] = {};
};

uint8_t smbResourceColorCode(int32_t code);

// Restores the SMB constructor's identity density tables. Logical colors and
// destination must be disjoint; failure preserves destination.
HalftoneStatus initializeSmbDensity(const uint8_t* colors, size_t count,
                                    bool allowBlackFallback, SmbDensityState& output);

// Borrows 16-bit tables from the original format-400 calibration payload.
// Exact matches win; missing colors use the last black/default slot as native.
// Resource, state and output descriptor must be disjoint.
HalftoneStatus parseSmbDensityCalibration(const uint8_t* resource, size_t bytes,
                                         const SmbDensityState& state,
                                         SmbDensityAdjustmentView& output);

// Re-samples existing curves using mapped little-endian 16/32-bit indices.
// Fractional interpolation preserves the original unsigned wrapping arithmetic.
// Consumed input spans, state, descriptor and workspace must be disjoint.
// Rejection preserves state and input; workspace is caller-owned scratch.
HalftoneStatus mergeSmbDensity(const SmbDensityAdjustmentView& adjustment,
                               SmbDensityState& state, SmbDensityWorkspace& workspace);

// A missing payload is a no-op. Malformed payloads are rejected atomically;
// unlike the original wrapper, an invalid format is not silently ignored.
HalftoneStatus applySmbDensityCalibration(const uint8_t* resource, size_t bytes,
                                         SmbDensityState& state,
                                         SmbDensityWorkspace& workspace);

}  // namespace vendor
}  // namespace l310
