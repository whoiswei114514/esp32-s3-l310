#include "vendor_color.h"

namespace l310 {
namespace vendor {
namespace {

bool outside(int first, int second, unsigned tolerance) {
  return unsigned(first - second + int(tolerance)) > tolerance * 2;
}

uint32_t cellIndex(const Lut32View& lut, unsigned red, unsigned green,
                   unsigned blue, unsigned fraction) {
  const uint32_t r = (lut.pretable[red] + fraction) >> 8;
  const uint32_t g = (lut.pretable[green] + fraction) >> 8;
  const uint32_t b = (lut.pretable[blue] + fraction) >> 8;
  return (r * 32 + g) * 32 + b;
}

}  // namespace

uint32_t nextRandom(RandomState& state) {
  const uint32_t first = state.words[0];
  const uint32_t second = state.words[1];
  const uint32_t third = state.words[2];
  const uint32_t fourth = state.words[3];
  state.words[3] = third;
  state.words[2] = second;
  state.words[1] = first;
  state.words[0] = ((first >> 29) + second * 8) ^ ((third >> 31) + fourth * 2);
  return state.words[0];
}

uint32_t startRandom(RandomState& state) {
  uint32_t value = nextRandom(state);
  while (value - 0x01000000u > 0xfe000000u) value = value * 17 - 1;
  return value;
}

bool buildPreTable32(const uint16_t positions[32], uint32_t output[256]) {
  if (!positions || !output || positions[0] != 0 || positions[31] != 255) return false;
  for (unsigned index = 1; index < 32; ++index) {
    if (positions[index] <= positions[index - 1]) return false;
  }
  unsigned next = 0;
  for (unsigned value = 0; value < 256; ++value) {
    if (positions[next] == value) {
      output[value] = next++ << 8;
    } else {
      // Subtract before dividing: changing this to floor interpolation changes rounding.
      output[value] = (next << 8) -
          ((unsigned(positions[next]) - value) << 8) /
          (unsigned(positions[next]) - positions[next - 1]);
    }
  }
  return true;
}

bool buildHorizontalConversion(int32_t mode, HorizontalConversion& output) {
  HorizontalConversion value;
  value.mode = mode;
  switch (mode) {
    case -1:
      value.samplePattern = value.advancePattern = 0x44444444u;
      break;
    case 0:
      break;
    case 1:
      value.samplePattern = value.advancePattern = 0x11111111u;
      break;
    case 2:
      value.samplePattern = 0x00121121u;
      value.advancePattern = 0x00110110u;
      value.patternLength = 6;
      break;
    case 3:
      value.samplePattern = 0x11111111u;
      value.advancePattern = 0x10101010u;
      break;
    case 7:
      value.samplePattern = 0x11111111u;
      value.advancePattern = 0x10001000u;
      break;
    case 15:
      value.samplePattern = 0x11111111u;
      value.advancePattern = 0x10000000u;
      break;
    case 1027:
      value.samplePattern = value.advancePattern = 0x12121212u;
      break;
    case 2051:
      value.samplePattern = 0x11211121u;
      value.advancePattern = 0x11101110u;
      break;
    default:
      return false;
  }
  output = value;
  return true;
}

bool sampleQuad32(const Lut32View& lut, const Rgb8 samples[4],
                  uint32_t random, uint32_t packed[4]) {
  if (!lut.pretable || !lut.cells || lut.cellCount < 32768 || !samples || !packed) return false;
  const uint32_t fraction = random >> 24 & 0xfe;
  uint32_t selected[4];
  for (unsigned index = 0; index < 4; ++index) {
    const auto& sample = samples[index];
    if (lut.pretable[sample.red] > 31u * 256 ||
        lut.pretable[sample.green] > 31u * 256 ||
        lut.pretable[sample.blue] > 31u * 256) return false;
    const uint32_t red = (lut.pretable[sample.red] + fraction) >> 8;
    const uint32_t green = (lut.pretable[sample.green] + fraction) >> 8;
    const uint32_t blue = (lut.pretable[sample.blue] + fraction) >> 8;
    if (red >= 32 || green >= 32 || blue >= 32) return false;
    selected[index] = lut.cells[(red * 32 + green) * 32 + blue];
  }
  for (unsigned plane = 0; plane < 4; ++plane) {
    uint32_t word = 0;
    for (unsigned sample = 0; sample < 4; ++sample) {
      const uint32_t value = selected[sample] >> (24 - plane * 8) & 0xff;
      word |= value << (24 - sample * 8);
    }
    packed[plane] = word;
  }
  return true;
}

bool convertRow32(const Lut32View& lut, const HorizontalConversion& conversion,
                  RgbxRowPair& input, const InkRowView& output,
                  uint32_t begin, uint32_t end, uint32_t& random) {
  if ((begin & 1) || begin > end) return false;
  return convertNativeRow32Span(lut, conversion, input, output, begin, end, random);
}

bool measureNativeRow32Span(const Lut32View& lut, const HorizontalConversion& conversion,
                            const RgbxRowPair& input, const InkRowView& output,
                            uint32_t begin, uint32_t end, Row32Span& span) {
  if (begin > 0x7ffffffeu || end > 0x7ffffffeu) return false;
  Row32Span value;
  value.finish = begin < end ? begin + ((end - begin + 1) / 2) * 2 : begin;
  const uint32_t leftBits = ((begin + 1) >> 1) & 31;
  const size_t readEdges = leftBits ? size_t((begin + 1) >> 6) + 1 : 0;
  const size_t writtenEdges = value.finish > begin || (value.finish & 0x3e) ?
      size_t((value.finish - 2) >> 6) + 1 : 0;
  if ((readEdges || writtenEdges) &&
      (!output.edges || output.edgeWordCount < readEdges ||
       output.edgeWordCount < writtenEdges)) return false;
  if (begin >= end) {
    span = value;
    return true;
  }
  HorizontalConversion expected;
  if (!buildHorizontalConversion(conversion.mode, expected) ||
      conversion.samplePattern != expected.samplePattern ||
      conversion.advancePattern != expected.advancePattern ||
      conversion.patternLength != expected.patternLength) return false;
  if (!lut.pretable || !lut.cells || lut.cellCount < 32768 ||
      !input.rows[0] || !input.rows[1] || !output.edges) return false;
  for (unsigned value = 0; value < 256; ++value) {
    if (lut.pretable[value] > 31u * 256) return false;
  }
  if (output.wordCount < value.finish / 2) return false;
  for (const auto* plane : output.planes) {
    if (!plane) return false;
  }

  uint32_t samples = conversion.samplePattern;
  uint32_t advances = conversion.advancePattern;
  for (uint32_t position = begin; position < value.finish; position += 2) {
    const size_t needed = (samples & 15) == 1 ? 3 : 7;
    const size_t step = size_t(advances & 15) * 4;
    for (size_t available : input.bytes) {
      if (value.consumed > available || needed > available - value.consumed ||
          step > available - value.consumed) return false;
    }
    value.consumed += step;
    samples >>= 4;
    advances >>= 4;
    if (!samples) {
      samples = conversion.samplePattern;
      advances = conversion.advancePattern;
    }
  }
  span = value;
  return true;
}

bool convertNativeRow32Span(const Lut32View& lut, const HorizontalConversion& conversion,
                            RgbxRowPair& input, const InkRowView& output,
                            uint32_t begin, uint32_t end, uint32_t& random) {
  Row32Span span;
  if (!measureNativeRow32Span(lut, conversion, input, output, begin, end, span)) return false;
  const uint32_t leftBits = ((begin + 1) >> 1) & 31;
  uint32_t edge = leftBits ? output.edges[(begin + 1) >> 6] & ((1u << leftBits) - 1) : 0;
  uint32_t seed = random;
  unsigned baseFraction = seed >> 24 & 0xfe;
  uint32_t previousLow = 0;
  uint32_t previousHigh = 0;
  int previousRed = -9;
  int previousGreen = -9;
  int previousBlue = -9;
  bool resetFilter = true;
  size_t offset = 0;
  uint32_t samples = conversion.samplePattern;
  uint32_t advances = conversion.advancePattern;
  for (uint32_t position = begin; position < span.finish; position += 2) {
    if (!(position & 2)) baseFraction = seed >> 24 & 0xfe;
    const unsigned fraction = (position & 2) ? baseFraction ^ 128u : baseFraction;
    const auto* first = input.rows[0] + offset;
    const auto* second = input.rows[1] + offset;
    const size_t right = (samples & 15) == 1 ? 0 : 4;
    const Rgb8 colors[4] = {
        {first[0], first[1], first[2]}, {first[right], first[right + 1], first[right + 2]},
        {second[0], second[1], second[2]}, {second[right], second[right + 1], second[right + 2]}};
    bool sharp = false;
    for (unsigned channel = 0; channel < 3; ++channel) {
      if (!right) {
        sharp = sharp || outside(first[channel], second[channel], 25);
      } else {
        sharp = sharp || outside(first[channel], second[channel + 4], 25) ||
            outside(first[channel + 4], first[channel], 25) ||
            outside(first[channel + 4], second[channel], 25);
      }
    }
    uint32_t packed[4] = {};
    if (sharp) {
      edge |= 1u << ((position >> 1) & 31);
      resetFilter = true;
      uint32_t cells[4];
      for (unsigned index = 0; index < 4; ++index) {
        cells[index] = lut.cells[cellIndex(
            lut, colors[index].red, colors[index].green, colors[index].blue, fraction)];
      }
      for (unsigned plane = 0; plane < 4; ++plane) {
        for (unsigned index = 0; index < 4; ++index) {
          packed[plane] |= (cells[index] >> (24 - plane * 8) & 0xff) << (24 - index * 8);
        }
      }
    } else {
      const bool restart = resetFilter || outside(first[0], previousRed, 8) ||
          outside(first[1], previousGreen, 8) || outside(first[2], previousBlue, 20);
      const unsigned rounding = seed >> 23 & 3;
      const unsigned red = (unsigned(colors[0].red) + colors[1].red +
                            colors[2].red + colors[3].red + rounding) >> 2;
      const unsigned green = (unsigned(colors[0].green) + colors[1].green +
                              colors[2].green + colors[3].green + rounding) >> 2;
      const unsigned blue = (unsigned(colors[0].blue) + colors[1].blue +
                             colors[2].blue + colors[3].blue + rounding) >> 2;
      const uint32_t lower = cellIndex(lut, red, green, blue, fraction >> 1);
      const uint32_t upper = cellIndex(lut, red, green, blue, (fraction >> 1) + 128);
      const uint32_t cell = lut.cells[lower];
      uint32_t low = cell & 0x00ff00ffu;
      uint32_t high = cell >> 8 & 0x00ff00ffu;
      if (lower != upper) {
        const uint32_t other = lut.cells[upper];
        const uint32_t round = (seed >> 22 & 1) * 0x00010001u;
        low = (low + (other & 0x00ff00ffu) + round) >> 1 & 0x00ff00ffu;
        high = (high + (other >> 8 & 0x00ff00ffu) + round) >> 1 & 0x00ff00ffu;
      }
      if (!restart) {
        const uint32_t round = (seed >> 20 & 1) * 0x00010001u;
        low = (low + previousLow + round) >> 1 & 0x00ff00ffu;
        high = (high + previousHigh + round) >> 1 & 0x00ff00ffu;
      }
      previousLow = low;
      previousHigh = high;
      previousRed = first[0];
      previousGreen = first[1];
      previousBlue = first[2];
      resetFilter = false;
      packed[0] = high >> 16;
      packed[1] = low >> 16;
      packed[2] = high & 0xff;
      packed[3] = low & 0xff;
    }
    for (unsigned plane = 0; plane < 4; ++plane) {
      output.planes[plane][position >> 1] = packed[plane];
    }
    seed = seed * 17 - 1;
    if (!((position + 2) & 0x3e)) {
      output.edges[position >> 6] = edge;
      edge = 0;
    }
    offset += size_t(advances & 15) * 4;
    samples >>= 4;
    advances >>= 4;
    if (!samples) {
      samples = conversion.samplePattern;
      advances = conversion.advancePattern;
    }
  }
  if (span.finish & 0x3e) output.edges[(span.finish - 2) >> 6] = edge;
  if (span.consumed) {
    for (unsigned row = 0; row < 2; ++row) {
      input.rows[row] += span.consumed;
      input.bytes[row] -= span.consumed;
    }
  }
  random = seed;
  return true;
}

}  // namespace vendor
}  // namespace l310
