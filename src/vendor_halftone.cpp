#include "vendor_halftone.h"

#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {
uint32_t read32(const uint8_t* value) {
  return uint32_t(value[0]) | uint32_t(value[1]) << 8 |
      uint32_t(value[2]) << 16 | uint32_t(value[3]) << 24;
}

uint16_t read16(const uint8_t* value) {
  return uint16_t(uint16_t(value[0]) | uint16_t(value[1]) << 8);
}

uint32_t mask(unsigned bits) {
  return (uint32_t(1) << bits) - 1;
}
}  // namespace

HalftoneStatus parseSmlV3(const uint8_t* resource, size_t bytes, SmlTable& output) {
  if (!resource || bytes < 32) return HalftoneStatus::TruncatedInput;
  if (read32(resource + 4) != 0xdcf769fb) return HalftoneStatus::InvalidHeader;
  if (read32(resource + 8) != 3) return HalftoneStatus::Unsupported;
  const unsigned drops = read16(resource + 16);
  const unsigned densities = read16(resource + 18);
  const unsigned depth = read16(resource + 20);
  const unsigned shift = read16(resource + 22);
  const unsigned inclusive = read16(resource + 24);
  if (!drops || drops > 6 || densities != 256 || depth != 16 || shift > 8 ||
      inclusive > 1) return HalftoneStatus::Unsupported;
  const size_t expected = 32 + size_t(drops) * 256 * 2 + 4 + drops * 2;
  if (read32(resource) < expected) return HalftoneStatus::InvalidHeader;
  if (bytes < read32(resource)) return HalftoneStatus::TruncatedInput;
  output = {};
  output.maximum = inclusive ? (256u << shift) - 1 : 255u << shift;
  output.drops = uint8_t(drops);
  for (unsigned density = 0; density < 256; ++density) {
    for (unsigned drop = 0; drop < drops; ++drop) {
      output.rates[density][drop] =
          read16(resource + 32 + (size_t(density) * drops + drop) * 2);
    }
  }
  return HalftoneStatus::Okay;
}

HalftoneStatus normalizeSml(SmlTable& table, unsigned bits) {
  if ((bits != 1 && bits != 2) || !table.drops || table.drops > 6)
    return HalftoneStatus::Unsupported;
  if (!table.maximum) return HalftoneStatus::InvalidData;
  // The original uses unsigned 32-bit arithmetic; reject overflow rather than wrap.
  for (const auto& row : table.rates) {
    uint64_t total = 0;
    for (uint32_t value : row) {
      const uint64_t scaled = table.maximum == 4080 ? value :
          (uint64_t(table.maximum / 2) + uint64_t(4080) * value) / table.maximum;
      if (scaled > std::numeric_limits<uint32_t>::max() ||
          (table.maximum != 4080 &&
           uint64_t(table.maximum / 2) + uint64_t(4080) * value >
               std::numeric_limits<uint32_t>::max())) return HalftoneStatus::InvalidData;
      total += scaled;
    }
    if (total > std::numeric_limits<uint32_t>::max()) return HalftoneStatus::InvalidData;
  }
  for (auto& row : table.rates) {
    if (table.maximum != 4080) {
      for (auto& value : row) value = (table.maximum / 2 + 4080 * value) / table.maximum;
    }
    if (bits == 2) {
      for (unsigned drop = table.drops - 1; drop > 0; --drop)
        row[drop - 1] += row[drop];
    } else if (table.drops == 1) {
      row[1] = row[2] = row[0];
    } else if (table.drops == 2) {
      row[0] += row[1];
      row[2] = 0;
    }
  }
  table.maximum = 4080;
  return HalftoneStatus::Okay;
}

HalftoneStatus parseUbecV2(const uint8_t* resource, size_t bytes, UbecMatrixView& output) {
  if (!resource || bytes < 72) return HalftoneStatus::TruncatedInput;
  if (read32(resource + 4) != 0x1e0dcbe7) return HalftoneStatus::InvalidHeader;
  if (read32(resource + 8) != 2 || read32(resource + 16) != 8 ||
      read32(resource + 20) != 4 || read32(resource + 24) != 2 ||
      read32(resource + 40) != 4080) return HalftoneStatus::Unsupported;
  const uint32_t offset = read32(resource + 12);
  const uint32_t width = read32(resource + 32);
  const uint32_t height = read32(resource + 36);
  if (!width || !height || width % 4 || height % 2 ||
      offset < 72 || uint64_t(read32(resource + 68)) + 72 != offset ||
      (read32(resource + 52) && read32(resource + 56)) ||
      (read32(resource + 52) & 1) || (read32(resource + 56) & 1))
    return HalftoneStatus::InvalidData;
  const uint64_t cells = uint64_t(width) * height;
  if (cells / 8 != read32(resource + 28) ||
      uint64_t(offset) + cells * 2 != read32(resource)) return HalftoneStatus::InvalidHeader;
  if (bytes < read32(resource)) return HalftoneStatus::TruncatedInput;
  // Each processing block is a permutation of eight threshold ranks.
  for (size_t position = 0; position < size_t(cells / 8); ++position) {
    unsigned seen = 0;
    for (unsigned cell = 0; cell < 8; ++cell) {
      const unsigned rank = read16(resource + offset + (position * 8 + cell) * 2) >> 12;
      if (rank >= 8 || (seen & (1u << rank))) return HalftoneStatus::InvalidData;
      seen |= 1u << rank;
    }
  }
  output.cells = resource + offset;
  output.columns = width / 4;
  output.rows = height / 2;
  output.verticalAdvance = read32(resource + 56);
  return HalftoneStatus::Okay;
}

HalftoneStatus buildUbecBlock(const SmlTable& cumulative, const UbecMatrixView& matrix,
                             size_t position, UbecBlock& output) {
  if (cumulative.drops != 3 || cumulative.maximum != 4080)
    return HalftoneStatus::Unsupported;
  if (!matrix.cells || position >= uint64_t(matrix.columns) * matrix.rows)
    return HalftoneStatus::InvalidData;
  uint16_t thresholds[8];
  uint8_t ranks[8];
  unsigned seen = 0;
  for (unsigned cell = 0; cell < 8; ++cell) {
    const uint16_t packed = read16(matrix.cells + (position * 8 + cell) * 2);
    thresholds[cell] = packed & 0xfff;
    ranks[cell] = uint8_t(packed >> 12);
    if (ranks[cell] >= 8 || (seen & (1u << ranks[cell]))) return HalftoneStatus::InvalidData;
    seen |= 1u << ranks[cell];
  }
  for (unsigned density = 0; density < 256; ++density) {
    const auto& row = cumulative.rates[density];
    if (row[0] > 4080 || row[0] < row[1] || row[1] < row[2] ||
        (density && (row[0] < cumulative.rates[density - 1][0] ||
                     row[1] < cumulative.rates[density - 1][1] ||
                     row[2] < cumulative.rates[density - 1][2])))
      return HalftoneStatus::InvalidData;
  }
  UbecBlock block{};
  unsigned transitions = 0;
  unsigned density = 2;
  uint32_t committed = 0, previous = 0;
  unsigned pending = 0;
  // Match the vendor's two-density probe and one-density backtrack, including
  // its terminal probe at 255. Direct threshold comparisons at every density
  // are not equivalent to the original transition table.
  for (unsigned iteration = 0; iteration < 768; ++iteration) {
    uint32_t histogram = 0;
    for (uint16_t threshold : thresholds) {
      const auto& row = cumulative.rates[density];
      if (threshold < row[2]) histogram += 4097;
      else if (threshold < row[1]) histogram += 257;
      else if (threshold < row[0]) histogram += 17;
    }
    if (histogram > committed && !pending) {
      pending = 1;
      --density;
      previous = histogram;
      continue;
    }
    if (pending) {
      if (histogram <= committed) {
        if (pending == 2) {
          block.count = uint8_t(transitions + 1);
          output = block;
          return HalftoneStatus::Okay;
        }
        ++density;
        committed = previous;
      } else {
        committed = histogram;
      }
      if (transitions >= 31) return HalftoneStatus::InvalidData;
      const unsigned small = (committed >> 3) & 0x1e;
      const unsigned medium = (committed >> 7) & 0x1e;
      const unsigned large = (committed >> 11) & 0x1e;
      if (small + medium + large > 16) return HalftoneStatus::InvalidData;
      const uint32_t packed =
          ((mask(medium) & 0xaaaaaaaau) +
           ((mask(small) & 0x55555555u) << medium)) << large |
          mask(large);
      uint32_t pattern = 0;
      for (uint8_t rank : ranks) pattern = (pattern << 2) | ((packed >> (2 * rank)) & 3);
      block.cutoffs[transitions] = uint8_t(density - 1);
      block.patterns[++transitions] = uint16_t(pattern);
    }
    if (density == 254) {
      pending = 2;
      density = 255;
    } else {
      density += 2;
      pending = 0;
      previous = histogram;
      if (density > 255) {
        block.count = uint8_t(transitions + 1);
        output = block;
        return HalftoneStatus::Okay;
      }
    }
  }
  return HalftoneStatus::InvalidData;
}

uint8_t ubecDensityIndex(const UbecBlock& block, uint8_t density) {
  if (!block.count || block.count > 32) return 0;
  for (uint8_t index = 0; index + 1 < block.count; ++index)
    if (density <= block.cutoffs[index]) return index;
  return uint8_t(block.count - 1);
}

namespace {
uint32_t advancePosition(const UbecMatrixView& matrix, uint32_t current) {
  ++current;
  if (current % matrix.columns == 0) {
    if (!matrix.verticalAdvance) current -= matrix.columns;
    else current = uint32_t((uint64_t(current) +
        uint64_t(matrix.columns) * (matrix.verticalAdvance / 2 - 1)) %
        (uint64_t(matrix.columns) * matrix.rows));
  }
  return current;
}

HalftoneStatus validateRow2(const SmlTable& cumulative, const UbecMatrixView& matrix,
                           const uint32_t* conversion, const HalftoneRowView& input,
                           const TwoBitRowOutput& output, uint32_t position, uint32_t width) {
  const size_t blocks = width / 4 + (width % 4 != 0);
  const uint64_t positions = uint64_t(matrix.columns) * matrix.rows;
  if (!conversion || !matrix.columns || !matrix.rows || positions > 0x7fffffff ||
      position >= positions || matrix.verticalAdvance > 0x7fffffff ||
      (matrix.verticalAdvance & 1)) return HalftoneStatus::InvalidData;
  if (blocks > output.bytes || (blocks && (!input.ink || !input.edges ||
      !output.rows[0] || !output.rows[1] || input.inkWords < blocks * 2 ||
      input.edgeWords < blocks / 16 + (blocks % 16 != 0))))
    return HalftoneStatus::TruncatedInput;
  for (unsigned index = 0; index < 256; ++index)
    if (conversion[index] > 65535) return HalftoneStatus::Unsupported;
  // Validate every visited block before touching caller-owned output or state.
  UbecBlock block;
  uint32_t checkedPosition = position;
  for (size_t index = 0; index < blocks; ++index) {
    const auto status = buildUbecBlock(cumulative, matrix, checkedPosition, block);
    if (status != HalftoneStatus::Okay) return status;
    checkedPosition = advancePosition(matrix, checkedPosition);
  }
  return HalftoneStatus::Okay;
}

void renderRow2(const SmlTable& cumulative, const UbecMatrixView& matrix,
                const uint32_t* conversion, const HalftoneRowView& input,
                const TwoBitRowOutput& output, uint32_t position,
                uint32_t width, RandomState* random) {
  const size_t blocks = width / 4 + (width % 4 != 0);
  UbecBlock block;
  RandomState state;
  if (random) state = *random;
  uint32_t started = random ? startRandom(state) : 0;
  auto density = [&](uint8_t value, uint32_t seed) -> uint8_t {
    const uint32_t adjusted = conversion[value];
    return adjusted >= 65280 ? uint8_t(255) :
        uint8_t((adjusted + (seed >> 24)) >> 8);
  };
  for (size_t index = 0; index < blocks; ++index) {
    buildUbecBlock(cumulative, matrix, position, block);
    const uint32_t firstSeed = started * 17 - 1;
    const uint32_t secondSeed = (firstSeed * 17 - 1) * 17 - 1;
    const unsigned edge = (input.edges[index / 16] >> ((index % 16) * 2)) & 3;
    uint16_t pattern = 0;
    if (!edge) {
      const uint8_t first = density(uint8_t(input.ink[index * 2]), firstSeed);
      const uint8_t second = density(uint8_t(input.ink[index * 2 + 1]), secondSeed);
      pattern = uint16_t((block.patterns[ubecDensityIndex(block, first)] & 0xf0f0) |
                        (block.patterns[ubecDensityIndex(block, second)] & 0x0f0f));
    } else {
      const unsigned shifts[8] = {24, 16, 24, 16, 8, 0, 8, 0};
      const uint16_t masks[8] = {0xc000, 0x3000, 0x0c00, 0x0300,
                                0x00c0, 0x0030, 0x000c, 0x0003};
      for (unsigned sample = 0; sample < 8; ++sample) {
        const unsigned half = (sample / 2) % 2;
        const uint32_t word = input.ink[index * 2 + half];
        const unsigned shift = shifts[sample];
        const uint8_t value = (edge & (1u << half)) ?
            uint8_t(word >> shift) : uint8_t(word);
        const uint8_t ink = density(value, half ? secondSeed : firstSeed);
        pattern = uint16_t(pattern |
            uint16_t(block.patterns[ubecDensityIndex(block, ink)] & masks[sample]));
      }
    }
    output.rows[1][index] = uint8_t(pattern);
    output.rows[0][index] = uint8_t(pattern >> 8);
    position = advancePosition(matrix, position);
    started = secondSeed * 17 - 1;
  }
  if (random) *random = state;
}
}  // namespace

HalftoneStatus halftoneRow2(const SmlTable& cumulative, const UbecMatrixView& matrix,
                           const uint32_t conversion[256], const HalftoneRowView& input,
                           const TwoBitRowOutput& output, uint32_t position,
                           uint32_t width, RandomState* random) {
  const auto status = validateRow2(cumulative, matrix, conversion, input, output, position, width);
  if (status != HalftoneStatus::Okay) return status;
  renderRow2(cumulative, matrix, conversion, input, output, position, width, random);
  return HalftoneStatus::Okay;
}

HalftoneStatus halftoneChannels2(const UbecChannelView* channels, size_t count,
                               const TwoBitPlanesOutput& output,
                               uint32_t x, uint32_t y, uint32_t width,
                               uint32_t fraction, const RandomState& initial,
                               RandomState& working) {
  if (!channels || !count || count > 10 ||
      (output.rowCount != 1 && output.rowCount != 2))
    return HalftoneStatus::Unsupported;
  const uint64_t total = uint64_t(width) + fraction;
  if (fraction > 3 || x < fraction || total > 0x7fffffff)
    return HalftoneStatus::InvalidData;
  const size_t blocks = size_t(total / 4 + (total % 4 != 0));
  if (output.channelStride < blocks ||
      (count > 1 && output.channelStride >
          (std::numeric_limits<size_t>::max() - blocks) / (count - 1)))
    return HalftoneStatus::TruncatedInput;
  const size_t needed = (count - 1) * output.channelStride + blocks;
  if (needed > output.rowBytes || (needed &&
      (!output.rows[0] || (output.rowCount == 2 && !output.rows[1]))))
    return HalftoneStatus::TruncatedInput;
  uint32_t positions[10] = {};
  TwoBitRowOutput rows[10];
  // Reject native signed-arithmetic overflow instead of reproducing undefined
  // coordinates. Matrix wrapping itself uses the original nonnegative formula.
  for (size_t channel = 0; channel < count; ++channel) {
    const auto& value = channels[channel];
    if (!value.bank || !value.bank->cumulative) return HalftoneStatus::InvalidData;
    const auto& bank = *value.bank;
    const uint64_t pixelColumns = uint64_t(bank.matrix.columns) * 4;
    const uint64_t pixelRows = uint64_t(bank.matrix.rows) * 2;
    if (!pixelColumns || !pixelRows || pixelColumns > 0x7fffffff ||
        pixelRows > 0x7fffffff) return HalftoneStatus::InvalidData;
    const uint64_t originX = uint64_t(x - fraction) + value.offsetX;
    const uint64_t originY = uint64_t(y) + value.offsetY;
    const uint64_t movedX = originX + bank.horizontalAdvance * (originY / pixelRows);
    const uint64_t movedY = originY + bank.matrix.verticalAdvance * (originX / pixelColumns);
    if (originX > 0x7fffffff || originY > 0x7fffffff ||
        movedX > 0x7fffffff || movedY > 0x7fffffff)
      return HalftoneStatus::InvalidData;
    positions[channel] = uint32_t((movedX % pixelColumns) / 4 +
        bank.matrix.columns * (((movedY % pixelRows) & ~uint64_t(1)) / 2));
    rows[channel].bytes = blocks;
    for (unsigned row = 0; row < 2; ++row) {
      auto* pointer = output.rows[output.rowCount == 1 ? 0 : row];
      rows[channel].rows[row] = pointer ? pointer + channel * output.channelStride : nullptr;
    }
    const auto status = validateRow2(*bank.cumulative, bank.matrix, value.conversion,
        value.input, rows[channel], positions[channel], uint32_t(total));
    if (status != HalftoneStatus::Okay) return status;
  }
  uint8_t leading[10][2] = {}, trailing[10][2] = {};
  for (size_t channel = 0; channel < count; ++channel) {
    for (unsigned row = 0; row < 2; ++row) {
      if (fraction) leading[channel][row] = rows[channel].rows[row][0];
      if (total % 4) trailing[channel][row] = rows[channel].rows[row][total / 4];
    }
  }
  RandomState state = initial;
  for (size_t channel = 0; channel < count; ++channel) {
    const auto& value = channels[channel];
    renderRow2(*value.bank->cumulative, value.bank->matrix, value.conversion,
        value.input, rows[channel], positions[channel], uint32_t(total), &state);
  }
  for (size_t channel = 0; channel < count; ++channel) {
    // Read both aliased bytes before either write, as the native merge does.
    if (fraction) {
      const uint8_t keep = uint8_t(0xffu << (8 - 2 * fraction));
      for (unsigned row = 0; row < 2; ++row)
        rows[channel].rows[row][0] &= uint8_t(~keep);
      for (unsigned row = 0; row < 2; ++row)
        rows[channel].rows[row][0] |= uint8_t(leading[channel][row] & keep);
    }
    if (total % 4) {
      const uint8_t keep = uint8_t(0xffu << (8 - 2 * (total % 4)));
      for (unsigned row = 0; row < 2; ++row)
        rows[channel].rows[row][total / 4] &= keep;
      for (unsigned row = 0; row < 2; ++row)
        rows[channel].rows[row][total / 4] |= uint8_t(trailing[channel][row] & uint8_t(~keep));
    }
  }
  working = state;
  return HalftoneStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
