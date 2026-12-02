#pragma once

#include <stddef.h>
#include <stdint.h>

namespace l310 {
namespace vendor {

struct GrayLutView {
  const uint8_t* positions = nullptr;
  const uint8_t* cells = nullptr;
  size_t count = 0;
  uint8_t depth = 0;
  size_t cellBytes = 0;
  uint16_t targetGamma = 0;
};

struct LutResourceView {
  uint16_t gammaFirst = 0;
  uint16_t gammaSecond = 0;
  uint16_t targetGamma = 0;
  uint8_t colorOrder[4] = {};
  uint8_t gridCount = 0;
  const uint8_t* positions = nullptr;
  const uint8_t* cells = nullptr;
  size_t cellBytes = 0;
  uint8_t encoding = 0;
  uint8_t encodingFlag = 0;
  GrayLutView gray;
};

struct LutWorkspace {
  struct GridPosition {
    uint32_t index;
    uint32_t fraction;
  } grid[256];
  uint32_t decode[257];
  uint32_t encode[256];
};

enum class LutStatus : uint8_t {
  Okay, InvalidHeader, TruncatedInput, Unsupported, InvalidGrid,
  InvalidGamma, OutputTooSmall
};

// Views borrow an already decompressed resource, without allocating or copying its cells.
LutStatus parseLutResource(const uint8_t* resource, size_t bytes, LutResourceView& output);

// Rebuild the original four-channel CMYK 32-cube, including its neutral-axis override.
LutStatus rebuildLut32(const LutResourceView& source, uint32_t* output,
                      size_t cellCount, uint32_t pretable[256], LutWorkspace& workspace);

}  // namespace vendor
}  // namespace l310
