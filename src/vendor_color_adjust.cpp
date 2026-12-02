#include "vendor_color_adjust.h"

#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

constexpr uint16_t kPrimes[] = {
    2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67,
    71, 73, 79, 83, 89, 97, 101, 103, 107, 109, 113, 127, 131, 137, 139, 149,
    151, 157, 163, 167, 173, 179, 181, 191, 193, 197, 199, 211, 223, 227, 229,
    233, 239, 241, 251, 257, 263, 269, 271, 277, 281, 283, 293, 307, 311, 313,
    317, 331, 337, 347, 349, 353, 359, 367, 373, 379, 383, 389, 397, 401, 409,
    419, 421, 431, 433, 439, 443, 449, 457, 461, 463, 467, 479, 487, 491,
    499, 503, 509};
// Pinned Windows 4.40 RVA 0x12b0 and Linux offset 0x983e0 contain identical constants.
constexpr uint16_t kPrimeLogs[] = {
    3466, 5493, 8047, 9730, 11989, 12825, 14166, 14722, 15677, 16836, 17170,
    18055, 18568, 18806, 19251, 19851, 20388, 20554, 21023, 21313, 21452, 21847,
    22094, 22443, 22874, 23076, 23174, 23364, 23457, 23637, 24221, 24376, 24600,
    24672, 25020, 25086, 25281, 25469, 25590, 25766, 25937, 25992, 26261, 26313,
    26416, 26467, 26759, 27036, 27125, 27169, 27255, 27382, 27424, 27627, 27745,
    27861, 27974, 28011, 28120, 28192, 28227, 28401, 28634, 28699, 28731, 28795,
    29011, 29100, 29247, 29275, 29332, 29417, 29527, 29608, 29688, 29740, 29818,
    29920, 29970, 30069, 30189, 30213, 30331, 30354, 30422, 30468, 30535, 30623,
    30667, 30689, 30732, 30859, 30941, 30982, 31063, 31103, 31162};
static_assert(sizeof(kPrimes) == sizeof(kPrimeLogs), "Complete prime logarithm constants");

struct Region {
  const void* pointer;
  size_t bytes;
};

bool valid(const Region& region) {
  return region.pointer && region.bytes &&
      region.bytes <= std::numeric_limits<uintptr_t>::max() -
          reinterpret_cast<uintptr_t>(region.pointer);
}

bool disjoint(const Region* regions, size_t count) {
  for (size_t first = 0; first < count; ++first) {
    if (!valid(regions[first])) return false;
    const uintptr_t a = reinterpret_cast<uintptr_t>(regions[first].pointer);
    for (size_t second = 0; second < first; ++second) {
      const uintptr_t b = reinterpret_cast<uintptr_t>(regions[second].pointer);
      if (a < b + regions[second].bytes && b < a + regions[first].bytes) return false;
    }
  }
  return true;
}

uint32_t clamp(int32_t value) {
  return value < 0 ? 0 : value > 255 ? 255 : uint32_t(value);
}

int32_t signedBits(uint32_t value) {
  return value <= uint32_t(std::numeric_limits<int32_t>::max()) ? int32_t(value) :
      int32_t(int64_t(value) - 0x100000000ll);
}

int32_t cubic(int32_t coefficient, int32_t value) {
  // Preserve native two's-complement products without C++ signed-overflow UB.
  return signedBits(uint32_t(coefficient) * uint32_t(value) *
                     uint32_t(value) * uint32_t(value));
}

void brightness(uint32_t* table, int32_t amount) {
  if (!amount) return;
  const int32_t scale = 10000 / (amount > 0 ? 100 - amount : 100 + amount);
  const int32_t boundary = amount > 0 ? (300 - scale) * 256 / (2 * scale) :
      (768 * scale - 76800) / (2 * scale);
  for (int32_t index = 0; index < 256; ++index) {
    const int32_t value = int32_t(table[index]);
    int32_t adjusted = 0;
    if (amount > 0) {
      adjusted = index < boundary ? scale * value / 100 :
          cubic(scale * 65536 / (3 * (boundary - 256) * (boundary - 256)),
                value - 256) / 6553600 + 256;
    } else {
      adjusted = index < boundary ?
          cubic(scale * 65536 / (3 * boundary * boundary), value) / 6553600 :
          ((100 - scale) * 256 + scale * value) / 100;
    }
    table[index] = clamp(adjusted);
  }
}

void contrast(uint32_t* table, int32_t amount) {
  if (!amount) return;
  const int32_t scale = amount > 0 ? 10000 / (100 - amount) : 100 + amount;
  const int32_t lower = amount > 0 ? (384 * scale - 38400) / (2 * scale) : 0;
  const int32_t upper = amount > 0 ? (scale + 300) * 128 / (2 * scale) : 0;
  for (int32_t index = 0; index < 256; ++index) {
    const int32_t value = int32_t(table[index]);
    int32_t adjusted = 0;
    if (amount < 0) {
      adjusted = (-128 * amount + scale * value) / 100;
    } else if (index < lower) {
      adjusted = cubic(scale * 65536 / (3 * lower * lower), value) / 6553600;
    } else if (index >= upper) {
      adjusted = cubic(scale * 65536 / (3 * (upper - 256) * (upper - 256)),
                       value - 256) / 6553600 + 256;
    } else {
      adjusted = ((100 - scale) * 128 + scale * value) / 100;
    }
    table[index] = clamp(adjusted);
  }
}

bool strengthGamma(const ColorAdjustmentOptions& options, uint32_t target,
                   ColorAdjustmentCurves& curves) {
  const uint32_t gamma = uint32_t(options.gamma == -1 ? 150 : options.gamma);
  const uint32_t factor = ((100 * gamma / target) * 2048) / 100;
  if (factor > uint32_t(std::numeric_limits<int32_t>::max()) / 31182) return false;
  const int32_t offset = int32_t(27706 * factor) - 63855256;
  for (uint32_t index = 0; index < 256; ++index) {
    int32_t delta = 0;
    if (gamma != target && index && index != 255) {
      uint32_t logarithm = 0;
      integerColorLog(index, logarithm);
      const int32_t encoded = int32_t(logarithm * factor);
      uint32_t result = 0;
      if (encoded >= offset) {
        uint32_t probe = 1;
        do {
          probe += 2;
          if (!integerColorLog(probe, logarithm)) return false;
        } while (encoded >= offset + int32_t(logarithm * 2048));
        result = probe / 2 < 256 ? probe / 2 : 255;
      }
      delta = int32_t(result) - int32_t(index);
    }
    for (unsigned channel = 0; channel < 3; ++channel) {
      curves.rgb[channel][index] =
          clamp(int32_t(curves.base[index]) + delta + options.strength[channel]);
    }
  }
  return true;
}

bool gridValid(const uint8_t* positions, size_t count) {
  if (!positions || count < 2 || count > 64 ||
      positions[0] || positions[count - 1] != 255) return false;
  for (size_t index = 1; index < count; ++index) {
    if (positions[index] <= positions[index - 1]) return false;
  }
  return true;
}

uint32_t read16(const uint8_t* source) {
  return uint32_t(source[0]) | uint32_t(source[1]) << 8;
}

void write16(uint8_t* target, uint32_t value) {
  target[0] = uint8_t(value);
  target[1] = uint8_t(value >> 8);
}

uint32_t duty(uint32_t value, int32_t factor, uint32_t maximum) {
  if (factor == -1 || factor == 1024) return value;
  const uint32_t scaled = (uint32_t(factor) * value + 512) >> 10;
  return scaled > maximum ? maximum : scaled;
}

void adjustedCoordinates(const ColorAdjustmentCurves& curves, int32_t saturation,
                         const unsigned position[3], bool anchor, unsigned output[3]) {
  unsigned values[3] = {position[0], position[1], position[2]};
  if (!anchor) {
    if (saturation && (values[0] != values[1] || values[1] != values[2])) {
      unsigned minimum = 0;
      if (values[1] < values[minimum]) minimum = 1;
      if (values[2] < values[minimum]) minimum = 2;
      const unsigned low = values[minimum];
      const int32_t factor = 100 + (minimum == 2 ? 80 * saturation / 100 : saturation);
      for (unsigned axis = 0; axis < 3; ++axis) {
        const unsigned adjusted = unsigned(factor) * (values[axis] - low) / 100 + low;
        values[axis] = adjusted > 255 ? 255 : adjusted;
      }
    }
    for (unsigned axis = 0; axis < 3; ++axis) {
      values[axis] = curves.rgb[axis][values[axis]];
    }
  }
  std::memcpy(output, values, sizeof(values));
}

void interpolate(const LutResourceView& source, const unsigned values[3], uint8_t* target) {
  unsigned lower[3], upper[3], fraction[3];
  unsigned order[3] = {0, 1, 2};
  for (unsigned axis = 0; axis < 3; ++axis) {
    upper[axis] = 1;
    while (source.positions[upper[axis]] < values[axis]) ++upper[axis];
    lower[axis] = upper[axis] - 1;
  }
  const unsigned span = unsigned(source.positions[upper[0]]) - source.positions[lower[0]];
  for (unsigned axis = 0; axis < 3; ++axis) {
    fraction[axis] = span * (values[axis] - source.positions[lower[axis]]) /
        (unsigned(source.positions[upper[axis]]) - source.positions[lower[axis]]);
  }
  for (unsigned first = 0; first < 2; ++first) {
    for (unsigned second = first + 1; second < 3; ++second) {
      if (fraction[order[second]] > fraction[order[first]]) {
        const unsigned temporary = order[first];
        order[first] = order[second];
        order[second] = temporary;
      }
    }
  }
  const uint32_t weights[4] = {
      span - fraction[order[0]], fraction[order[0]] - fraction[order[1]],
      fraction[order[1]] - fraction[order[2]], fraction[order[2]]};
  const size_t strides[3] = {
      size_t(source.gridCount) * source.gridCount * 4, size_t(source.gridCount) * 4, 4};
  size_t vertex = ((size_t(lower[0]) * source.gridCount + lower[1]) *
      source.gridCount + lower[2]) * 4;
  uint32_t accumulated[4] = {};
  for (unsigned corner = 0; corner < 4; ++corner) {
    for (unsigned channel = 0; channel < 4; ++channel) {
      accumulated[channel] += weights[corner] * source.cells[vertex + channel];
    }
    if (corner < 3) {
      vertex += (upper[order[corner]] - lower[order[corner]]) * strides[order[corner]];
    }
  }
  for (unsigned channel = 0; channel < 4; ++channel) {
    target[channel] = uint8_t(accumulated[channel] / span);
  }
}

}  // namespace

bool integerColorLog(uint32_t value, uint32_t& output) {
  if (!value || value > 511) return false;
  uint32_t result = 0;
  for (unsigned index = 0; index < 9 && value != 1; ++index) {
    while (value % kPrimes[index] == 0) {
      result += kPrimeLogs[index];
      value /= kPrimes[index];
    }
  }
  if (value != 1) {
    size_t lower = 9, upper = sizeof(kPrimes) / sizeof(kPrimes[0]);
    while (lower < upper) {
      const size_t middle = lower + (upper - lower) / 2;
      if (kPrimes[middle] < value) lower = middle + 1;
      else upper = middle;
    }
    if (lower == sizeof(kPrimes) / sizeof(kPrimes[0]) || kPrimes[lower] != value) return false;
    result += kPrimeLogs[lower];
  }
  output = result;
  return true;
}

LutStatus buildColorAdjustmentCurves(const ColorAdjustmentOptions& options,
                                     uint32_t targetGamma, ColorAdjustmentCurves& output,
                                     ColorAdjustmentWorkspace& workspace) {
  const Region regions[] = {
      {&options, sizeof(options)}, {&output, sizeof(output)}, {&workspace, sizeof(workspace)}};
  if (!disjoint(regions, 3)) return LutStatus::Unsupported;
  const int32_t gamma = options.gamma == -1 ? 150 : options.gamma;
  if (options.brightness < -50 || options.brightness > 50 ||
      options.contrast < -50 || options.contrast > 50 ||
      options.saturation < -50 || options.saturation > 50 ||
      gamma < 50 || gamma > 300) return LutStatus::Unsupported;
  for (int32_t strength : options.strength) {
    if (strength < -50 || strength > 50) return LutStatus::Unsupported;
  }
  if (!targetGamma || targetGamma > 65535) return LutStatus::InvalidGamma;
  for (unsigned index = 0; index < 256; ++index) workspace.curves.base[index] = index;
  brightness(workspace.curves.base, options.brightness);
  contrast(workspace.curves.base, options.contrast);
  if (!strengthGamma(options, targetGamma, workspace.curves)) return LutStatus::InvalidGamma;
  // Smoothing is sequential: the preceding entry has already been replaced.
  for (auto& channel : workspace.curves.rgb) {
    for (unsigned index = 1; index < 254; ++index) {
      channel[index] = (channel[index - 1] + channel[index] + channel[index + 1]) / 3;
    }
  }
  output = workspace.curves;
  return LutStatus::Okay;
}

LutStatus adjustColorLut4(const LutResourceView& source, const LutAdjustmentOptions& options,
                          const LutAdjustmentStorage& storage, LutResourceView& output,
                          LutAdjustmentWorkspace& workspace) {
  const uint8_t colors[4] = {1, 2, 3, 0};
  if (std::memcmp(source.colorOrder, colors, 4) || options.intent < 0 || options.intent > 4 ||
      options.intent == 2 || options.dutyFactor < -1 || options.dutyFactor > 65535 ||
      options.inputGamma) {
    return LutStatus::Unsupported;
  }
  if (!gridValid(source.positions, source.gridCount)) return LutStatus::InvalidGrid;
  const size_t bytes = size_t(source.gridCount) * source.gridCount * source.gridCount * 4;
  if (!source.cells || source.cellBytes < bytes) return LutStatus::TruncatedInput;
  if (!storage.cells || storage.cellBytes < bytes) return LutStatus::OutputTooSmall;
  const bool keepGray = source.gray.count && options.intent != 4 &&
      !options.color.strength[0] && !options.color.strength[1] && !options.color.strength[2];
  if (source.gray.count) {
    if (!gridValid(source.gray.positions, source.gray.count)) return LutStatus::InvalidGrid;
    if (!source.gray.cells || source.gray.cellBytes < source.gray.count * 8) {
      return LutStatus::TruncatedInput;
    }
    if (source.gray.depth != 8) return LutStatus::Unsupported;
    for (size_t index = 0; index < source.gray.count * 4; ++index) {
      if (read16(source.gray.cells + index * 2) > 255) return LutStatus::Unsupported;
    }
  }
  if (options.dutyFactor != -1 && options.dutyFactor != 1024 && source.encoding > 1) {
    return LutStatus::Unsupported;
  }
  if (keepGray && options.dutyFactor != -1 && options.dutyFactor != 1024 &&
      source.encodingFlag > 1) return LutStatus::Unsupported;
  if (keepGray && (!storage.grayCells || storage.grayCellBytes < source.gray.count * 8)) {
    return LutStatus::OutputTooSmall;
  }
  const Region descriptors[] = {
      {&source, sizeof(source)}, {&options, sizeof(options)}, {&storage, sizeof(storage)},
      {&output, sizeof(output)}, {&workspace, sizeof(workspace)}};
  if (!disjoint(descriptors, 5)) return LutStatus::Unsupported;
  const Region writable[] = {
      {storage.cells, bytes}, {storage.grayCells, keepGray ? source.gray.count * 8 : 0}};
  const Region readable[] = {
      {source.cells, bytes}, {source.positions, source.gridCount},
      {source.gray.cells, source.gray.count * 8}, {source.gray.positions, source.gray.count}};
  if (!disjoint(writable, keepGray ? 2 : 1)) return LutStatus::Unsupported;
  for (const auto& target : writable) {
    if (!target.bytes) continue;
    for (const auto& region : descriptors) {
      const Region pair[] = {target, region};
      if (!disjoint(pair, 2)) return LutStatus::Unsupported;
    }
    for (const auto& region : readable) {
      if (!region.bytes) continue;
      const Region pair[] = {target, region};
      if (!disjoint(pair, 2)) return LutStatus::Unsupported;
    }
  }
  for (const auto& region : readable) {
    if (!region.bytes) continue;
    for (const auto& descriptor : descriptors) {
      const Region pair[] = {region, descriptor};
      if (!disjoint(pair, 2)) return LutStatus::Unsupported;
    }
  }
  auto status = buildColorAdjustmentCurves(options.color, source.targetGamma,
                                           workspace.color, workspace.scratch);
  if (status != LutStatus::Okay) return status;
  if (keepGray) {
    ColorAdjustmentOptions grayOptions = options.color;
    grayOptions.saturation = 0;
    status = buildColorAdjustmentCurves(grayOptions, source.gray.targetGamma,
                                        workspace.gray, workspace.scratch);
    if (status != LutStatus::Okay) return status;
  }
  size_t cell = 0;
  for (unsigned red = 0; red < source.gridCount; ++red) {
    for (unsigned green = 0; green < source.gridCount; ++green) {
      for (unsigned blue = 0; blue < source.gridCount; ++blue) {
        const unsigned original[3] = {
            source.positions[red], source.positions[green], source.positions[blue]};
        const bool anchor = (!red && !green && !blue) ||
            (red + 1 == source.gridCount && green + 1 == source.gridCount &&
             blue + 1 == source.gridCount);
        unsigned adjusted[3];
        adjustedCoordinates(workspace.color, options.color.saturation, original, anchor, adjusted);
        interpolate(source, adjusted, storage.cells + cell);
        for (unsigned channel = 0; channel < 4; ++channel) {
          storage.cells[cell + channel] = uint8_t(duty(storage.cells[cell + channel],
                                                      options.dutyFactor, 255));
        }
        cell += 4;
      }
    }
  }
  LutResourceView value = source;
  value.cells = storage.cells;
  value.cellBytes = bytes;
  if (keepGray) {
    for (size_t index = 0; index < source.gray.count; ++index) {
      const unsigned density = index && index + 1 != source.gray.count ?
          workspace.gray.rgb[0][source.gray.positions[index]] : source.gray.positions[index];
      size_t upper = 1;
      while (source.gray.positions[upper] < density) ++upper;
      const unsigned lower = source.gray.positions[upper - 1];
      const unsigned high = source.gray.positions[upper];
      for (unsigned channel = 0; channel < 4; ++channel) {
        const uint32_t first = read16(source.gray.cells + ((upper - 1) * 4 + channel) * 2);
        const uint32_t second = read16(source.gray.cells + (upper * 4 + channel) * 2);
        const uint32_t interpolated = ((density - lower) * second + (high - density) * first) /
            (high - lower);
        write16(storage.grayCells + (index * 4 + channel) * 2,
                duty(interpolated, options.dutyFactor, source.encodingFlag ? 255 : 4079));
      }
    }
    value.gray.cells = storage.grayCells;
    value.gray.cellBytes = source.gray.count * 8;
  } else {
    value.gray = GrayLutView();
  }
  output = value;
  return LutStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
