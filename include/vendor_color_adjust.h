#pragma once

#include "vendor_lut.h"

namespace l310 {
namespace vendor {

struct ColorAdjustmentOptions {
  int32_t brightness = 0;
  int32_t contrast = 0;
  int32_t saturation = 0;
  int32_t strength[3] = {};
  int32_t gamma = -1;
};

struct ColorAdjustmentCurves {
  uint32_t base[256] = {};
  uint32_t rgb[3][256] = {};
};

struct ColorAdjustmentWorkspace {
  ColorAdjustmentCurves curves;
};

// The original fixed integer logarithm is defined here only for its bounded
// gamma-search domain. It does not use libm or import a native lookup buffer.
bool integerColorLog(uint32_t value, uint32_t& output);
// Failure preserves output; workspace is caller-owned scratch.
LutStatus buildColorAdjustmentCurves(const ColorAdjustmentOptions& options,
                                     uint32_t targetGamma, ColorAdjustmentCurves& output,
                                     ColorAdjustmentWorkspace& workspace);

struct LutAdjustmentOptions {
  ColorAdjustmentOptions color;
  int32_t intent = 0;
  int32_t dutyFactor = -1;
  int32_t inputGamma = 0;
};

struct LutAdjustmentStorage {
  uint8_t* cells = nullptr;
  size_t cellBytes = 0;
  uint8_t* grayCells = nullptr;
  size_t grayCellBytes = 0;
};

struct LutAdjustmentWorkspace {
  ColorAdjustmentCurves color;
  ColorAdjustmentCurves gray;
  ColorAdjustmentWorkspace scratch;
};

// Restores ordinary three-dimensional CMYK user adjustment and optional
// neutral-axis adjustment. All views borrow bounded, decoded resource bytes.
// Device-graph intent 2, nonzero input gamma, other channel/grid layouts and
// 4D LUTs are rejected.
// Resources, output storage, descriptors/options and workspace must be disjoint.
// Failure preserves output and storage; workspace is scratch.
LutStatus adjustColorLut4(const LutResourceView& source, const LutAdjustmentOptions& options,
                          const LutAdjustmentStorage& storage, LutResourceView& output,
                          LutAdjustmentWorkspace& workspace);

}  // namespace vendor
}  // namespace l310
