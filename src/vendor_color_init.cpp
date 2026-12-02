#include "vendor_color_init.h"

#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

uint32_t read32(const uint8_t* value) {
  return uint32_t(value[0]) | uint32_t(value[1]) << 8 |
      uint32_t(value[2]) << 16 | uint32_t(value[3]) << 24;
}

struct Region {
  const void* pointer;
  size_t bytes;
};

bool valid(const Region& region) {
  const uintptr_t address = reinterpret_cast<uintptr_t>(region.pointer);
  return region.pointer && region.bytes &&
      region.bytes <= std::numeric_limits<uintptr_t>::max() - address;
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

bool wordAligned(const void* pointer) {
  return reinterpret_cast<uintptr_t>(pointer) % alignof(uint32_t) == 0;
}

bool supportedColor(uint8_t color) {
  return color <= 15;
}

bool validCumulative(const SmlTable& table) {
  if (table.maximum != 4080 || table.drops != 3) return false;
  for (size_t density = 0; density < 256; ++density) {
    const auto& row = table.rates[density];
    if (row[0] > 4080 || row[0] < row[1] || row[1] < row[2]) return false;
    if (density && (row[0] < table.rates[density - 1][0] ||
                    row[1] < table.rates[density - 1][1] ||
                    row[2] < table.rates[density - 1][2])) return false;
  }
  return true;
}

bool validInkBinding(const InkRowsState& state) {
  InkRowsLayout expected;
  if (!state.initialized || !measureInkRows(state.width, state.channelCount, expected) ||
      expected.wordStride != state.layout.wordStride ||
      expected.planeWords != state.layout.planeWords ||
      expected.edgeWords != state.layout.edgeWords ||
      state.storage.planeWords < expected.planeWords ||
      state.storage.edgeWords < expected.edgeWords ||
      !wordAligned(state.storage.planes) || !wordAligned(state.storage.edges)) return false;
  const Region regions[] = {
      {state.storage.planes, expected.planeWords * sizeof(uint32_t)},
      {state.storage.edges, expected.edgeWords * sizeof(uint32_t)}, {&state, sizeof(state)}};
  return disjoint(regions, sizeof(regions) / sizeof(regions[0]));
}

}  // namespace

LutStatus initializeCmyk4(const uint8_t* resource, size_t bytes,
                         const Cmyk4Options& options, const Cmyk4Storage& storage,
                         Cmyk4State& state, LutWorkspace& workspace) {
  if (!storage.cells || !storage.pretable ||
      storage.cellCount < 32768 || storage.pretableWords < 256) {
    return LutStatus::OutputTooSmall;
  }
  if (!resource || !bytes) return LutStatus::TruncatedInput;
  if (!wordAligned(storage.cells) || !wordAligned(storage.pretable)) {
    return LutStatus::Unsupported;
  }
  const Region regions[] = {
      {resource, bytes}, {storage.cells, 32768 * sizeof(uint32_t)},
      {storage.pretable, 256 * sizeof(uint32_t)}, {&state, sizeof(state)},
      {&workspace, sizeof(workspace)}, {&options, sizeof(options)}};
  if (!disjoint(regions, sizeof(regions) / sizeof(regions[0]))) {
    return LutStatus::Unsupported;
  }
  if (options.sourceFormat > 3 && options.sourceFormat != 7) return LutStatus::Unsupported;
  HorizontalConversion horizontal;
  if (options.horizontalMode < 0 ||
      !buildHorizontalConversion(options.horizontalMode, horizontal)) {
    return LutStatus::Unsupported;
  }
  const uint8_t sourceOrder[] = {1, 2, 3, 0};
  for (size_t channel = 0; channel < 4; ++channel) {
    size_t index = 0;
    while (index < 4 && sourceOrder[index] != options.colors[channel]) {
      ++index;
    }
    if (index == 4) return LutStatus::Unsupported;
  }
  LutResourceView source;
  auto status = parseLutResource(resource, bytes, source);
  if (status != LutStatus::Okay) return status;
  status = rebuildLut32(source, storage.cells, storage.cellCount, storage.pretable, workspace);
  if (status != LutStatus::Okay) return status;
  // The native four-channel constructor retains resource order, not logical color order.
  Cmyk4State value;
  value.lut.pretable = storage.pretable;
  value.lut.cells = storage.cells;
  value.lut.cellCount = 32768;
  value.horizontal = horizontal;
  value.sourceFormat = options.sourceFormat;
  std::memcpy(value.colors, options.colors, sizeof(value.colors));
  value.initialized = true;
  state = value;
  return LutStatus::Okay;
}

bool convertInitializedCmyk4(const Cmyk4State& state, RgbxRowPair& input,
                            const InkRowView& output, uint32_t begin,
                            uint32_t end, uint32_t& random) {
  if (!state.initialized || state.horizontal.mode < 0 ||
      (state.sourceFormat > 3 && state.sourceFormat != 7)) return false;
  if (begin == end && (begin & 0x3e)) {
    if (output.edgeWordCount > std::numeric_limits<size_t>::max() / sizeof(uint32_t) ||
        !wordAligned(output.edges)) return false;
    const Region target = {output.edges, output.edgeWordCount * sizeof(uint32_t)};
    const Region protectedRegions[] = {
        {&state, sizeof(state)}, {&output, sizeof(output)}, {&input, sizeof(input)},
        {&random, sizeof(random)}, {state.lut.cells, 32768 * sizeof(uint32_t)},
        {state.lut.pretable, 256 * sizeof(uint32_t)}};
    for (const auto& source : protectedRegions) {
      const Region pair[] = {target, source};
      if (!disjoint(pair, 2)) return false;
    }
    for (unsigned row = 0; row < 2; ++row) {
      if (!input.bytes[row]) continue;
      const Region pair[] = {target, {input.rows[row], input.bytes[row]}};
      if (!disjoint(pair, 2)) return false;
    }
  }
  if (begin != end) {
    if (output.wordCount > std::numeric_limits<size_t>::max() / sizeof(uint32_t) ||
        output.edgeWordCount > std::numeric_limits<size_t>::max() / sizeof(uint32_t)) {
      return false;
    }
    const Region writable[] = {
        {output.planes[0], output.wordCount * sizeof(uint32_t)},
        {output.planes[1], output.wordCount * sizeof(uint32_t)},
        {output.planes[2], output.wordCount * sizeof(uint32_t)},
        {output.planes[3], output.wordCount * sizeof(uint32_t)},
        {output.edges, output.edgeWordCount * sizeof(uint32_t)}, {&input, sizeof(input)},
        {&random, sizeof(random)}};
    if (!disjoint(writable, sizeof(writable) / sizeof(writable[0]))) return false;
    const Region readable[] = {
        {state.lut.cells, 32768 * sizeof(uint32_t)},
        {state.lut.pretable, 256 * sizeof(uint32_t)}, {&state, sizeof(state)},
        {&output, sizeof(output)}, {input.rows[0], input.bytes[0]},
        {input.rows[1], input.bytes[1]}};
    for (const auto& source : readable) {
      if (!valid(source)) return false;
      for (const auto& target : writable) {
        const Region pair[] = {source, target};
        if (!disjoint(pair, 2)) return false;
      }
    }
  }
  return convertRow32(state.lut, state.horizontal, input, output, begin, end, random);
}

HalftoneStatus initializeUbec2(const Ubec2Resources& resources,
                               const uint8_t* colors, size_t count,
                               Ubec2State& state, Ubec2InitWorkspace& workspace) {
  if (!colors || !count || count > 10) return HalftoneStatus::Unsupported;
  if (!resources.sml || !resources.matrix ||
      resources.smlBytes < 32 || resources.matrixBytes < 72) {
    return HalftoneStatus::TruncatedInput;
  }
  if (!resources.offsets && resources.offsetBytes) return HalftoneStatus::TruncatedInput;
  Region regions[] = {
      {resources.sml, resources.smlBytes}, {resources.matrix, resources.matrixBytes},
      {&state, sizeof(state)}, {&workspace, sizeof(workspace)}, {colors, count},
      {&resources, sizeof(resources)}, {resources.offsets, resources.offsetBytes}};
  if (!disjoint(regions, resources.offsets ? 7 : 6)) return HalftoneStatus::InvalidData;
  for (size_t channel = 0; channel < count; ++channel) {
    if (!supportedColor(colors[channel])) return HalftoneStatus::Unsupported;
  }
  const uint32_t horizontalAdvance = read32(resources.matrix + 52);
  const uint64_t cells = uint64_t(read32(resources.matrix + 32)) *
      read32(resources.matrix + 36);
  if (cells > 8 * 65536 || horizontalAdvance > 0x7fffffffu ||
      (horizontalAdvance & 3)) return HalftoneStatus::Unsupported;
  UbecMatrixView matrix;
  auto status = parseUbecV2(resources.matrix, resources.matrixBytes, matrix);
  if (status != HalftoneStatus::Okay) return status;
  if (matrix.verticalAdvance > 0x7fffffffu) return HalftoneStatus::Unsupported;
  uint32_t offsetX[10] = {}, offsetY[10] = {};
  if (resources.offsets) {
    if (resources.offsetBytes < 20) return HalftoneStatus::TruncatedInput;
    const auto* source = resources.offsets;
    if (read32(source + 4) != 0xff0dcbe7u) return HalftoneStatus::InvalidHeader;
    if (read32(source + 8) != 1 || read32(source + 12) != 20) {
      return HalftoneStatus::Unsupported;
    }
    const size_t required = 20 + count * 6;
    if (read32(source + 16) < count || read32(source) < required) {
      return HalftoneStatus::InvalidHeader;
    }
    if (resources.offsetBytes < read32(source)) return HalftoneStatus::TruncatedInput;
    const uint8_t order[] = {3, 0, 1, 2, 4, 5, 6, 7, 8, 9};
    for (size_t channel = 0; channel < count; ++channel) {
      const size_t index = count >= 4 ? order[channel] : channel;
      const auto* entry = source + 20 + channel * 6;
      offsetX[index] = entry[2] +
          (entry[1] ? uint32_t(matrix.columns * 4 * entry[0] / entry[1]) : 0);
      offsetY[index] = entry[5] +
          (entry[4] ? uint32_t(matrix.rows * 2 * entry[3] / entry[4]) : 0);
    }
  }
  status = parseSmlV3(resources.sml, resources.smlBytes, workspace.cumulative);
  if (status != HalftoneStatus::Okay) return status;
  if (workspace.cumulative.drops != 3) return HalftoneStatus::Unsupported;
  status = normalizeSml(workspace.cumulative, 2);
  if (status != HalftoneStatus::Okay) return status;
  if (!validCumulative(workspace.cumulative)) return HalftoneStatus::InvalidData;
  state.cumulative = workspace.cumulative;
  state.matrix = matrix;
  state.horizontalAdvance = horizontalAdvance;
  for (unsigned index = 0; index < 256; ++index) state.conversion[index] = index << 8;
  std::memcpy(state.offsetX, offsetX, sizeof(offsetX));
  std::memcpy(state.offsetY, offsetY, sizeof(offsetY));
  std::memset(state.colors, 0, sizeof(state.colors));
  std::memcpy(state.colors, colors, count);
  state.channelCount = uint8_t(count);
  state.working = RandomState();
  state.initialized = true;
  return HalftoneStatus::Okay;
}

HalftoneStatus renderInitializedUbec2(Ubec2State& state,
                                     const HalftoneRowView* input, size_t count,
                                     const TwoBitPlanesOutput& output,
                                     uint32_t x, uint32_t y, uint32_t width,
                                     uint32_t fraction, const RandomState& initial) {
  if (!state.initialized || !input || !count || count > 10 ||
      count != state.channelCount) return HalftoneStatus::Unsupported;
  const uint64_t positions = uint64_t(state.matrix.columns) * state.matrix.rows;
  if (!positions || positions > 65536) return HalftoneStatus::InvalidData;
  const Region protectedRegions[] = {
      {&state, sizeof(state)}, {state.matrix.cells, size_t(positions) * 16},
      {input, count * sizeof(*input)}, {&output, sizeof(output)}, {&initial, sizeof(initial)}};
  for (size_t row = 0; row < output.rowCount && row < 2; ++row) {
    if (!output.rowBytes) continue;
    for (const auto& source : protectedRegions) {
      const Region pair[] = {{output.rows[row], output.rowBytes}, source};
      if (!disjoint(pair, 2)) return HalftoneStatus::InvalidData;
    }
  }
  UbecBankView bank;
  bank.cumulative = &state.cumulative;
  bank.matrix = state.matrix;
  bank.horizontalAdvance = state.horizontalAdvance;
  UbecChannelView channels[10];
  for (size_t channel = 0; channel < count; ++channel) {
    channels[channel].bank = &bank;
    channels[channel].conversion = state.conversion;
    channels[channel].input = input[channel];
    channels[channel].offsetX = state.offsetX[channel];
    channels[channel].offsetY = state.offsetY[channel];
  }
  return halftoneChannels2(channels, count, output, x, y, width, fraction,
                           initial, state.working);
}

bool measureInkRows(uint32_t width, size_t channels, InkRowsLayout& layout) {
  if (width > 16384 || !channels || channels > 10) return false;
  InkRowsLayout value;
  value.wordStride = size_t((width + 12) & ~3u) / 2;
  value.planeWords = value.wordStride * channels;
  value.edgeWords = (value.wordStride + 31) / 32;
  layout = value;
  return true;
}

bool initializeInkRows(uint32_t width, size_t channels, const InkRowsStorage& storage,
                       InkRowsState& state) {
  InkRowsLayout layout;
  if (!measureInkRows(width, channels, layout) || !storage.planes || !storage.edges ||
      storage.planeWords < layout.planeWords || storage.edgeWords < layout.edgeWords ||
      !wordAligned(storage.planes) || !wordAligned(storage.edges)) return false;
  const Region regions[] = {
      {storage.planes, layout.planeWords * sizeof(uint32_t)},
      {storage.edges, layout.edgeWords * sizeof(uint32_t)}, {&state, sizeof(state)},
      {&storage, sizeof(storage)}};
  if (!disjoint(regions, sizeof(regions) / sizeof(regions[0]))) return false;
  InkRowsState value;
  value.storage = storage;
  value.layout = layout;
  value.width = width;
  value.channelCount = uint8_t(channels);
  value.initialized = true;
  state = value;
  return true;
}

bool getCmyk4InkView(const InkRowsState& state, InkRowView& view) {
  if (!validInkBinding(state) || state.channelCount != 4) return false;
  const Region regions[] = {
      {&view, sizeof(view)}, {&state, sizeof(state)},
      {state.storage.planes, state.layout.planeWords * sizeof(uint32_t)},
      {state.storage.edges, state.layout.edgeWords * sizeof(uint32_t)}};
  if (!disjoint(regions, sizeof(regions) / sizeof(regions[0]))) return false;
  InkRowView value;
  for (unsigned channel = 0; channel < 4; ++channel) {
    value.planes[channel] = state.storage.planes + channel * state.layout.wordStride;
  }
  value.wordCount = state.layout.wordStride;
  value.edges = state.storage.edges;
  value.edgeWordCount = state.layout.edgeWords;
  view = value;
  return true;
}

bool getHalftoneInkViews(const InkRowsState& state, size_t firstWord,
                         HalftoneRowView* views, size_t count) {
  if (!validInkBinding(state) || !views || count != state.channelCount ||
      (firstWord & 31) || firstWord > state.layout.wordStride) return false;
  const Region regions[] = {
      {views, count * sizeof(*views)}, {&state, sizeof(state)},
      {state.storage.planes, state.layout.planeWords * sizeof(uint32_t)},
      {state.storage.edges, state.layout.edgeWords * sizeof(uint32_t)}};
  if (!disjoint(regions, sizeof(regions) / sizeof(regions[0]))) return false;
  const size_t edge = firstWord / 32;
  for (size_t channel = 0; channel < count; ++channel) {
    views[channel].ink = state.storage.planes + channel * state.layout.wordStride + firstWord;
    views[channel].inkWords = state.layout.wordStride - firstWord;
    views[channel].edges = state.storage.edges + edge;
    views[channel].edgeWords = state.layout.edgeWords - edge;
  }
  return true;
}

}  // namespace vendor
}  // namespace l310
