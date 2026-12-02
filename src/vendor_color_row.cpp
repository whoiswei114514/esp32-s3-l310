#include "vendor_color_row.h"

#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

struct Region {
  const void* pointer;
  size_t bytes;
};

bool valid(const Region& region) {
  const uintptr_t address = reinterpret_cast<uintptr_t>(region.pointer);
  return region.pointer && region.bytes &&
      region.bytes <= std::numeric_limits<uintptr_t>::max() - address;
}

bool separate(const Region& first, const Region& second) {
  if (!valid(first) || !valid(second)) return false;
  const uintptr_t a = reinterpret_cast<uintptr_t>(first.pointer);
  const uintptr_t b = reinterpret_cast<uintptr_t>(second.pointer);
  return a + first.bytes <= b || b + second.bytes <= a;
}

bool advance(RgbxRowPair& input, size_t bytes) {
  for (unsigned row = 0; row < 2; ++row) {
    if (bytes > input.bytes[row] || (bytes && !input.rows[row])) return false;
  }
  if (bytes) {
    for (unsigned row = 0; row < 2; ++row) {
      input.rows[row] += bytes;
      input.bytes[row] -= bytes;
    }
  }
  return true;
}

bool hasPixel(const RgbxRowPair& input) {
  return input.rows[0] && input.rows[1] && input.bytes[0] >= 4 && input.bytes[1] >= 4;
}

void setPixel(const InkRowView& output, const uint32_t packed[4], uint32_t position) {
  const uint32_t mask = position & 1 ? 0xff00ffu : 0xff00ff00u;
  for (unsigned channel = 0; channel < 4; ++channel) {
    auto& word = output.planes[channel][position / 2];
    word = (word & ~mask) | (packed[channel] & mask);
  }
  output.edges[position / 64] |= 1u << ((position / 2) & 31);
}

void setDummy(const InkRowView& output, uint32_t position) {
  const uint32_t mask = position & 1 ? 0xff00ff00u : 0xff00ffu;
  for (auto* plane : output.planes) plane[position / 2] &= mask;
  output.edges[position / 64] |= 1u << ((position / 2) & 31);
}

void boundaryPixel(const Lut32View& lut, RgbxRowPair& input, const InkRowView& output,
                   uint32_t position, uint32_t limit, int32_t mode, uint32_t random) {
  const auto* first = input.rows[0];
  const auto* second = input.rows[1];
  const Rgb8 samples[] = {
      {first[0], first[1], first[2]}, {first[0], first[1], first[2]},
      {second[0], second[1], second[2]}, {second[0], second[1], second[2]}};
  uint32_t packed[4];
  sampleQuad32(lut, samples, random, packed);
  setPixel(output, packed, position);
  if (mode == 2 && position + 2 < limit) {
    setPixel(output, packed, position + 1);
    setPixel(output, packed, position + 2);
  }
  advance(input, 4);
}

}  // namespace

CmykRowStatus renderCmyk4Row(const Cmyk4State& state, const RgbxRowPair& input,
                            const InkRowsState& ink, uint32_t width, uint32_t offset,
                            uint8_t sourceRows, RandomState& random) {
  if (!state.initialized || !ink.initialized || ink.channelCount != 4 ||
      offset > ink.width || width > ink.width - offset) return CmykRowStatus::InvalidData;
  if (sourceRows != 1 && sourceRows != 2) return CmykRowStatus::Unsupported;
  HorizontalConversion expected;
  if (state.horizontal.mode < 0 ||
      !buildHorizontalConversion(state.horizontal.mode, expected) ||
      std::memcmp(&state.horizontal, &expected, sizeof(expected)) ||
      (state.sourceFormat > 3 && state.sourceFormat != 7)) return CmykRowStatus::Unsupported;
  const uint32_t alignment = state.horizontal.mode == 1027 ? 4u :
      state.horizontal.mode == 2051 ? 8u : uint32_t(state.horizontal.mode) + 1;
  if (width % alignment) return CmykRowStatus::InvalidAlignment;
  InkRowView output;
  if (!getCmyk4InkView(ink, output)) return CmykRowStatus::InvalidData;
  if (!state.lut.cells || !state.lut.pretable || state.lut.cellCount < 32768) {
    return CmykRowStatus::InvalidData;
  }
  const Region writable[] = {
      {output.planes[0], output.wordCount * sizeof(uint32_t)},
      {output.planes[1], output.wordCount * sizeof(uint32_t)},
      {output.planes[2], output.wordCount * sizeof(uint32_t)},
      {output.planes[3], output.wordCount * sizeof(uint32_t)},
      {output.edges, output.edgeWordCount * sizeof(uint32_t)}, {&random, sizeof(random)}};
  const Region protectedRegions[] = {
      {&state, sizeof(state)}, {&ink, sizeof(ink)}, {&input, sizeof(input)},
      {state.lut.cells, 32768 * sizeof(uint32_t)},
      {state.lut.pretable, 256 * sizeof(uint32_t)}};
  for (size_t index = 0; index < sizeof(writable) / sizeof(writable[0]); ++index) {
    for (size_t previous = 0; previous < index; ++previous) {
      if (!separate(writable[index], writable[previous])) return CmykRowStatus::InvalidData;
    }
    for (const auto& source : protectedRegions) {
      if (!separate(writable[index], source)) return CmykRowStatus::InvalidData;
    }
    for (unsigned row = 0; row < sourceRows; ++row) {
      if (input.bytes[row] &&
          !separate(writable[index], {input.rows[row], input.bytes[row]})) {
        return CmykRowStatus::InvalidData;
      }
    }
  }
  for (unsigned index = 0; index < 256; ++index) {
    if (state.lut.pretable[index] > 31u * 256) return CmykRowStatus::InvalidData;
  }
  const uint32_t limit = offset + width;
  const uint32_t padded = (limit + 3) & ~3u;
  const bool leading = (offset & 1) && width;
  const bool trailing = (limit & 1) && width;
  const uint32_t begin = leading ? offset + uint32_t(state.horizontal.mode) + 1 : offset;
  const uint32_t end = limit & ~1u;
  if (padded / 2 > output.wordCount ||
      (padded && (size_t(padded) + 63) / 64 > output.edgeWordCount)) {
    return CmykRowStatus::InvalidData;
  }
  RgbxRowPair rows = input;
  if (sourceRows == 1) {
    rows.rows[1] = rows.rows[0];
    rows.bytes[1] = rows.bytes[0];
  }
  if (leading && (!hasPixel(rows) || !advance(rows, 4))) return CmykRowStatus::InvalidData;
  Row32Span span;
  if (!measureNativeRow32Span(state.lut, state.horizontal, rows, output, begin, end, span) ||
      !advance(rows, span.consumed) || (trailing && !hasPixel(rows))) {
    return CmykRowStatus::InvalidData;
  }

  // Preflight covers the entire native call before random or ink is changed.
  uint32_t working = startRandom(random);
  rows = input;
  if (sourceRows == 1) {
    rows.rows[1] = rows.rows[0];
    rows.bytes[1] = rows.bytes[0];
  }
  for (uint32_t position = 0; position < offset; ++position) setDummy(output, position);
  if (leading) {
    boundaryPixel(state.lut, rows, output, offset, limit, state.horizontal.mode, working);
  }
  working = working * 17 - 1;
  convertNativeRow32Span(state.lut, state.horizontal, rows, output, begin, end, working);
  if (trailing) {
    boundaryPixel(state.lut, rows, output, end, limit, state.horizontal.mode, working);
  }
  for (uint32_t position = limit; position < padded; ++position) setDummy(output, position);
  return CmykRowStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
