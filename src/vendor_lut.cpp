#include "vendor_lut.h"
#include "vendor_color.h"

#include <string.h>

namespace l310 {
namespace vendor {
namespace {

constexpr uint16_t kPositions32[32] = {
    0, 8, 17, 26, 35, 44, 53, 62, 71, 80, 89, 98, 107, 116, 125, 134,
    143, 152, 161, 170, 179, 188, 197, 206, 215, 224, 233, 239, 244, 248, 252, 255};

uint16_t read16(const uint8_t* value) {
  return uint16_t(uint16_t(value[0]) | uint16_t(value[1]) << 8);
}

uint32_t read32(const uint8_t* value) {
  return uint32_t(value[0]) | uint32_t(value[1]) << 8 |
      uint32_t(value[2]) << 16 | uint32_t(value[3]) << 24;
}

bool bounded(size_t offset, size_t count, size_t bytes) {
  return offset <= bytes && count <= bytes - offset;
}

bool validGrid(const uint8_t* positions, size_t count) {
  if (!positions || count < 2 || count > 64 ||
      positions[0] != 0 || positions[count - 1] != 255) return false;
  for (size_t index = 1; index < count; ++index) {
    if (positions[index] <= positions[index - 1]) return false;
  }
  return true;
}

uint32_t doubleGamma(uint32_t first, uint32_t second, uint32_t value) {
  const uint32_t rest = 8160 - value;
  const uint32_t denominator = 8160 * second / 100 +
      rest * (rest * (first - second) / 100) / 8160;
  return 65280 * value / denominator;
}

bool buildInterpolation(const LutResourceView& source, LutWorkspace& workspace) {
  if (source.gammaSecond < 100 || source.gammaFirst < source.gammaSecond ||
      source.gammaFirst > 1000) return false;
  for (unsigned value = 0; value < 256; ++value) {
    workspace.encode[value] = doubleGamma(source.gammaFirst, source.gammaSecond, value * 32);
  }
  const uint32_t maximum = workspace.encode[255];
  uint32_t value = 0;
  uint32_t encoded = 0;
  for (unsigned index = 0; index < 256; ++index) {
    const uint32_t target = index * 256 < maximum ? index * 256 : maximum;
    while (encoded < target && value < 8160) {
      encoded = doubleGamma(source.gammaFirst, source.gammaSecond, ++value);
    }
    if (encoded < target) return false;
    workspace.decode[index] = value;
  }
  workspace.decode[256] = workspace.decode[255];
  unsigned segment = 0;
  for (unsigned input = 0; input < 255; ++input) {
    while (source.positions[segment + 1] <= input) ++segment;
    const unsigned span = unsigned(source.positions[segment + 1]) - source.positions[segment];
    workspace.grid[input] = {segment,
        ((input - source.positions[segment]) * 128 + span / 2) / span};
  }
  workspace.grid[255] = {uint32_t(source.gridCount - 1), 0};
  return true;
}

uint32_t decodeInterpolated(uint32_t value, const LutWorkspace& workspace) {
  const uint32_t lower = value >> 15;
  const uint32_t fraction = value >> 7 & 255;
  return (workspace.decode[lower] +
      (fraction * (workspace.decode[lower + 1] - workspace.decode[lower]) >> 8) + 16) >> 5;
}

uint32_t interpolate(const LutResourceView& source, const LutWorkspace& workspace,
                     unsigned red, unsigned green, unsigned blue) {
  const unsigned values[3] = {red, green, blue};
  uint32_t fractions[3];
  unsigned order[3] = {0, 1, 2};
  size_t cell = 0;
  for (unsigned axis = 0; axis < 3; ++axis) {
    const auto& coordinate = workspace.grid[values[axis]];
    fractions[axis] = coordinate.fraction;
    cell = cell * source.gridCount + coordinate.index;
  }
  for (unsigned first = 0; first < 2; ++first) {
    for (unsigned second = first + 1; second < 3; ++second) {
      if (fractions[order[second]] > fractions[order[first]]) {
        const unsigned temporary = order[first];
        order[first] = order[second];
        order[second] = temporary;
      }
    }
  }
  const uint32_t weights[4] = {
      128 - fractions[order[0]],
      fractions[order[0]] - fractions[order[1]],
      fractions[order[1]] - fractions[order[2]], fractions[order[2]]};
  const size_t strides[3] = {
      size_t(source.gridCount) * source.gridCount * 4, size_t(source.gridCount) * 4, 4};
  size_t vertices[4] = {cell * 4};
  for (unsigned vertex = 1; vertex < 4; ++vertex) {
    vertices[vertex] = vertices[vertex - 1] + strides[order[vertex - 1]];
  }
  uint32_t packed = 0;
  for (unsigned channel = 0; channel < 4; ++channel) {
    uint32_t encoded = 0;
    for (unsigned vertex = 0; vertex < 4; ++vertex) {
      // The original reads zero-weight corners beyond the last cell; they add nothing.
      if (weights[vertex]) {
        encoded += weights[vertex] * workspace.encode[source.cells[vertices[vertex] + channel]];
      }
    }
    packed |= decodeInterpolated(encoded, workspace) << (24 - channel * 8);
  }
  return packed;
}

uint32_t neutral(const LutResourceView& source, const LutWorkspace& workspace, unsigned value) {
  size_t upper = 0;
  while (source.gray.positions[upper] < value) ++upper;
  uint32_t packed = 0;
  for (unsigned channel = 0; channel < 4; ++channel) {
    const uint32_t high = read16(source.gray.cells + (upper * 4 + channel) * 2);
    uint32_t output = high;
    if (source.gray.positions[upper] != value) {
      const uint32_t low = read16(source.gray.cells + ((upper - 1) * 4 + channel) * 2);
      const uint32_t span = unsigned(source.gray.positions[upper]) - source.gray.positions[upper - 1];
      const uint32_t left = value - source.gray.positions[upper - 1];
      const uint32_t right = source.gray.positions[upper] - value;
      output = decodeInterpolated(
          ((left * workspace.encode[high] + right * workspace.encode[low]) / span) << 7, workspace);
    }
    packed |= output << (24 - channel * 8);
  }
  return packed;
}

}  // namespace

LutStatus parseLutResource(const uint8_t* resource, size_t bytes, LutResourceView& output) {
  if (!resource || bytes < 24) return LutStatus::TruncatedInput;
  if (resource[0] != 'E' || resource[1] != 'P' || resource[15] != '5' ||
      resource[16] != '5') return LutStatus::InvalidHeader;
  const size_t count = read32(resource + 20);
  if (!count || count > (bytes - 24) / 8) return LutStatus::InvalidHeader;
  const size_t directoryEnd = 24 + count * 8;
  LutResourceView view;
  bool foundEncoding = false;
  bool foundColor = false;
  bool foundGamma = false;
  for (size_t index = 0; index < count; ++index) {
    const auto* tag = resource + 24 + index * 8;
    const size_t offset = read32(tag + 4);
    if (offset < directoryEnd || !bounded(offset, 4, bytes)) return LutStatus::InvalidHeader;
    const auto* block = resource + offset;
    if (memcmp(tag, block, 4) != 0) return LutStatus::InvalidHeader;
    if (memcmp(tag, "cdbg", 4) == 0) {
      if (!bounded(offset, 8, bytes)) return LutStatus::TruncatedInput;
      view.gammaFirst = read16(block + 4);
      view.gammaSecond = read16(block + 6);
      foundGamma = true;
    } else if (memcmp(tag, "gama", 4) == 0) {
      if (!bounded(offset, 6, bytes)) return LutStatus::TruncatedInput;
      view.targetGamma = read16(block + 4);
    } else if (memcmp(tag, "encd", 4) == 0) {
      if (!bounded(offset, 7, bytes)) return LutStatus::TruncatedInput;
      view.encoding = block[4];
      view.encodingFlag = block[6];
      foundEncoding = true;
    } else if (memcmp(tag, "clut", 4) == 0) {
      if (!bounded(offset, 14, bytes)) return LutStatus::TruncatedInput;
      if (block[4] != 3 || block[5] != 4) return LutStatus::Unsupported;
      const unsigned grid = block[7];
      if (block[8] != grid || block[9] != grid || grid < 2 || grid > 64) {
        return LutStatus::InvalidGrid;
      }
      const size_t cellBytes = size_t(grid) * grid * grid * 4;
      if (!bounded(offset + 14, size_t(grid) * 3 + cellBytes, bytes)) {
        return LutStatus::TruncatedInput;
      }
      memcpy(view.colorOrder, block + 10, 4);
      view.gridCount = uint8_t(grid);
      view.positions = block + 14;
      if (!validGrid(view.positions, grid) ||
          memcmp(view.positions, view.positions + grid, grid) != 0 ||
          memcmp(view.positions, view.positions + grid * 2, grid) != 0) {
        return LutStatus::InvalidGrid;
      }
      view.cells = view.positions + grid * 3;
      view.cellBytes = cellBytes;
      foundColor = true;
    } else if (memcmp(tag, "egry", 4) == 0) {
      if (!bounded(offset, 14, bytes)) return LutStatus::TruncatedInput;
      if (block[5] != 4 || block[10] != 8) return LutStatus::Unsupported;
      const unsigned grid = block[7];
      if (!bounded(offset + 18, size_t(grid) * 9, bytes)) return LutStatus::TruncatedInput;
      view.gray.positions = block + 18;
      view.gray.cells = block + 18 + grid;
      view.gray.count = grid;
      view.gray.depth = block[10];
      view.gray.cellBytes = size_t(grid) * 8;
      view.gray.targetGamma = read16(block + 8);
      if (!validGrid(view.gray.positions, grid)) return LutStatus::InvalidGrid;
      for (size_t cell = 0; cell < size_t(grid) * 4; ++cell) {
        if (read16(view.gray.cells + cell * 2) > 255) return LutStatus::Unsupported;
      }
    }
  }
  if (!foundColor || !foundEncoding || !foundGamma) return LutStatus::InvalidHeader;
  const uint8_t cmyk[] = {1, 2, 3, 0};
  if (memcmp(view.colorOrder, cmyk, 4) != 0) {
    return LutStatus::Unsupported;
  }
  output = view;
  return LutStatus::Okay;
}

LutStatus rebuildLut32(const LutResourceView& source, uint32_t* output,
                      size_t cellCount, uint32_t pretable[256], LutWorkspace& workspace) {
  if (!output || !pretable || cellCount < 32768) return LutStatus::OutputTooSmall;
  if (!validGrid(source.positions, source.gridCount)) return LutStatus::InvalidGrid;
  if (!source.cells || source.cellBytes < size_t(source.gridCount) * source.gridCount *
      source.gridCount * 4) return LutStatus::TruncatedInput;
  const uint8_t cmyk[] = {1, 2, 3, 0};
  if (memcmp(source.colorOrder, cmyk, 4) != 0) return LutStatus::Unsupported;
  if (source.gray.count) {
    if (!validGrid(source.gray.positions, source.gray.count) || !source.gray.cells) {
      return LutStatus::InvalidGrid;
    }
    if (source.gray.cellBytes < source.gray.count * 8) return LutStatus::TruncatedInput;
    if (source.gray.depth != 8) return LutStatus::Unsupported;
    for (size_t cell = 0; cell < source.gray.count * 4; ++cell) {
      if (read16(source.gray.cells + cell * 2) > 255) return LutStatus::Unsupported;
    }
  }
  if (!buildInterpolation(source, workspace)) return LutStatus::InvalidGamma;
  size_t cell = 0;
  for (unsigned red : kPositions32) {
    for (unsigned green : kPositions32) {
      for (unsigned blue : kPositions32) {
        output[cell++] = interpolate(source, workspace, red, green, blue);
      }
    }
  }
  if (source.gray.count) {
    for (size_t value = 0; value < 32; ++value) {
      output[value * (32 * 32 + 32 + 1)] = neutral(source, workspace, kPositions32[value]);
    }
  }
  buildPreTable32(kPositions32, pretable);
  return LutStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
