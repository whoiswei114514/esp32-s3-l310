#pragma once

#include <stddef.h>
#include <stdint.h>

#include "vendor_color.h"

namespace l310 {
namespace vendor {

enum class HalftoneStatus : uint8_t {
  Okay, InvalidHeader, TruncatedInput, Unsupported, InvalidData
};

struct SmlTable {
  uint32_t rates[256][6] = {};
  uint32_t maximum = 0;
  uint8_t drops = 0;
};

// Borrows a decoded UBEC v2 resource. Each 16-bit cell holds a threshold and rank.
struct UbecMatrixView {
  const uint8_t* cells = nullptr;
  uint32_t columns = 0;
  uint32_t rows = 0;
  uint32_t verticalAdvance = 0;
};

struct UbecBlock {
  uint16_t patterns[32] = {};
  uint8_t cutoffs[32] = {};
  uint8_t count = 0;
};

HalftoneStatus parseSmlV3(const uint8_t* resource, size_t bytes, SmlTable& output);
HalftoneStatus normalizeSml(SmlTable& table, unsigned bits);
HalftoneStatus parseUbecV2(const uint8_t* resource, size_t bytes, UbecMatrixView& output);

// Reconstructs the original three-drop 4x2 bank cell without dense lookup tables.
HalftoneStatus buildUbecBlock(const SmlTable& cumulative, const UbecMatrixView& matrix,
                             size_t position, UbecBlock& output);
uint8_t ubecDensityIndex(const UbecBlock& block, uint8_t density);

struct HalftoneRowView {
  const uint32_t* ink = nullptr;
  size_t inkWords = 0;
  const uint32_t* edges = nullptr;
  size_t edgeWords = 0;
};

struct TwoBitRowOutput {
  uint8_t* rows[2] = {};
  size_t bytes = 0;
};

// Native 4x2 two-bit callback. Ink includes two words per rounded-up block.
// Successful calls advance random once, even for width zero. Invalid calls
// leave output and random unchanged. Input/output storage must not overlap.
HalftoneStatus halftoneRow2(const SmlTable& cumulative, const UbecMatrixView& matrix,
                           const uint32_t conversion[256], const HalftoneRowView& input,
                           const TwoBitRowOutput& output, uint32_t position,
                           uint32_t width, RandomState* random);

struct UbecBankView {
  const SmlTable* cumulative = nullptr;
  UbecMatrixView matrix;
  uint32_t horizontalAdvance = 0;
};

struct UbecChannelView {
  const UbecBankView* bank = nullptr;
  const uint32_t* conversion = nullptr;
  HalftoneRowView input;
  uint32_t offsetX = 0;
  uint32_t offsetY = 0;
};

struct TwoBitPlanesOutput {
  uint8_t* rows[2] = {};
  size_t rowBytes = 0;
  size_t channelStride = 0;
  uint8_t rowCount = 2;
};

// Standard two-bit JFKDoUbec orchestration, for one to ten channels.
// x is the first active pixel; fraction is its offset within the first byte.
// Inputs start at that byte's processing block. One output row aliases the
// original callback's two row pointers, preserving its first-row overwrite.
// initial is copied into working, then advanced once per channel, even when
// width is zero. Rejection leaves output and working unchanged.
// Output rows may be interleaved, but active channel regions must not overlap.
// Input and output storage must not overlap.
HalftoneStatus halftoneChannels2(const UbecChannelView* channels, size_t count,
                               const TwoBitPlanesOutput& output,
                               uint32_t x, uint32_t y, uint32_t width,
                               uint32_t fraction, const RandomState& initial,
                               RandomState& working);

}  // namespace vendor
}  // namespace l310
