#include "vendor_smb_resource.h"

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
  return region.pointer && region.bytes &&
      region.bytes <= std::numeric_limits<uintptr_t>::max() -
          reinterpret_cast<uintptr_t>(region.pointer);
}

bool separate(const Region& first, const Region& second) {
  if (!valid(first) || !valid(second)) return false;
  const uintptr_t a = reinterpret_cast<uintptr_t>(first.pointer);
  const uintptr_t b = reinterpret_cast<uintptr_t>(second.pointer);
  return a >= b + second.bytes || b >= a + first.bytes;
}

bool bounded(const uint8_t* resource, size_t bytes, size_t offset, size_t count) {
  return resource && offset <= bytes && count <= bytes - offset;
}

uint32_t read16(const uint8_t* source) {
  return uint32_t(source[0]) | uint32_t(source[1]) << 8;
}

uint32_t read32(const uint8_t* source) {
  return uint32_t(source[0]) | uint32_t(source[1]) << 8 |
      uint32_t(source[2]) << 16 | uint32_t(source[3]) << 24;
}

bool initialized(const SmbDensityState& state) {
  return state.initialized && state.channelCount <= 10;
}

HalftoneStatus copyName(const char* source, size_t bytes, bool required, char* output) {
  if (!source) return bytes || required ? HalftoneStatus::TruncatedInput : HalftoneStatus::Okay;
  if (!valid({source, bytes})) return HalftoneStatus::TruncatedInput;
  for (size_t index = 0; index < bytes && index < 16; ++index) {
    output[index] = source[index];
    if (!source[index]) {
      return required && !index ? HalftoneStatus::InvalidData : HalftoneStatus::Okay;
    }
  }
  return bytes < 16 ? HalftoneStatus::TruncatedInput : HalftoneStatus::Unsupported;
}

bool terminated(const char* name) {
  return std::memchr(name, 0, 16) != nullptr;
}

bool sameName(const uint8_t* resource, size_t count, const char* name) {
  const size_t length = std::strlen(name);
  return length < count && resource[length] == 0 &&
      !std::memcmp(resource, name, length);
}

int selectColor(const SmbDensityState& state, unsigned channel,
                const uint32_t* colors, size_t count) {
  int black = -1, fallback = -1;
  for (unsigned index = 0; index < count; ++index) {
    if (!colors[index]) black = int(index);
    if (colors[index] == 254) fallback = int(index);
  }
  for (unsigned index = 0; index < count; ++index) {
    if (colors[index] == state.colors[channel]) return int(index);
  }
  if (state.allowBlackFallback &&
      (state.colors[channel] == 12 || state.colors[channel] == 13) && black >= 0) return black;
  return fallback;
}

HalftoneStatus dictionaryIndex(const uint8_t* resource, size_t bytes,
                              size_t offset, const char* name, uint8_t& output) {
  if (!bounded(resource, bytes, offset, 1)) return HalftoneStatus::TruncatedInput;
  const unsigned count = resource[offset++];
  output = 254;
  for (unsigned index = 0; index < count; ++index) {
    if (!bounded(resource, bytes, offset, 1)) return HalftoneStatus::TruncatedInput;
    const size_t length = resource[offset++];
    if (!length) return HalftoneStatus::InvalidData;
    if (!bounded(resource, bytes, offset, length + 1)) return HalftoneStatus::TruncatedInput;
    if (!std::memchr(resource + offset, 0, length)) return HalftoneStatus::InvalidData;
    if (sameName(resource + offset, length, name)) {
      output = resource[offset + length];
      return HalftoneStatus::Okay;
    }
    offset += length + 1;
  }
  return HalftoneStatus::Okay;
}

HalftoneStatus parseV1(const uint8_t* resource, size_t bytes,
                      const SmbIdResponseView& response, const SmbDensityState& state,
                      SmbIdConfigSelection& output) {
  if (bytes < 12) return HalftoneStatus::TruncatedInput;
  const unsigned blocks = read16(resource + 10);
  if (!blocks) return HalftoneStatus::InvalidData;
  unsigned columns = 0, banks = 0, groups = 0, mappedCount = 0, width = 0;
  unsigned selectedBank = 255, selectedGroup = 0;
  uint8_t selectors[10][2] = {};
  bool mapped[10] = {};
  size_t offset = 12;
  for (unsigned index = 0; index < blocks; ++index) {
    if (!bounded(resource, bytes, offset, 3)) return HalftoneStatus::TruncatedInput;
    const size_t blockBytes = read16(resource + offset);
    if (blockBytes < 3) return HalftoneStatus::InvalidData;
    if (!bounded(resource, bytes, offset, blockBytes)) return HalftoneStatus::TruncatedInput;
    const uint8_t type = resource[offset + 2];
    const uint8_t* payload = resource + offset + 3;
    const size_t payloadBytes = blockBytes - 3;
    if (!type) {
      if (payloadBytes != 4 || payload[0] != 1) return HalftoneStatus::InvalidData;
      columns = payload[1];
      banks = payload[2];
      groups = payload[3];
    } else if (type == 1) {
      const uint8_t order[] = {2, 0, 1};
      if (payloadBytes != 3 || std::memcmp(payload, order, 3)) return HalftoneStatus::InvalidData;
    } else if (type == 2) {
      if (payloadBytes != groups) return HalftoneStatus::InvalidData;
      for (unsigned group = 0; group < groups; ++group) {
        if (payload[group] != group) return HalftoneStatus::InvalidData;
      }
    } else if (type == 3) {
      if (!payloadBytes) return HalftoneStatus::TruncatedInput;
      if (payload[0] == response.outputKind) {
        size_t position = 1;
        while (position < payloadBytes && position < 16 && payload[position]) ++position;
        if (position == payloadBytes) return HalftoneStatus::TruncatedInput;
        if (position == 16) return HalftoneStatus::InvalidData;
        const bool matches = position == 1 ||
            sameName(payload + 1, position, response.headName);
        ++position;
        if (matches) {
          if (payloadBytes - position < 2) return HalftoneStatus::TruncatedInput;
          mappedCount = payload[position++];
          width = payload[position++];
          if (mappedCount > columns || width < 1 || width > 2) return HalftoneStatus::InvalidData;
          if (mappedCount > 10) return HalftoneStatus::Unsupported;
          if (mappedCount > state.channelCount) return HalftoneStatus::Unsupported;
          const size_t rowBytes = width + 1;
          if (payloadBytes - position < size_t(mappedCount) * rowBytes) {
            return HalftoneStatus::TruncatedInput;
          }
          uint32_t colors[10] = {};
          for (unsigned item = 0; item < mappedCount; ++item) {
            colors[item] = smbResourceColorCode(payload[position + item * rowBytes]);
          }
          for (unsigned channel = 0; channel < state.channelCount; ++channel) {
            const int selected = selectColor(state, channel, colors, mappedCount);
            if (selected < 0) continue;
            mapped[channel] = true;
            const size_t row = position + size_t(selected) * rowBytes + 1;
            for (unsigned item = 0; item < width; ++item) {
              if (payload[row + item] >= 12) return HalftoneStatus::InvalidData;
              selectors[channel][item] = payload[row + item];
            }
          }
        }
      }
    } else if (type == 4) {
      if (payloadBytes < 2) return HalftoneStatus::TruncatedInput;
      const unsigned count = read16(payload);
      if (!count) return HalftoneStatus::InvalidData;
      size_t position = 2;
      bool found = false;
      for (unsigned item = 0; item < count; ++item) {
        const size_t start = position;
        while (position < payloadBytes && payload[position]) ++position;
        if (position == payloadBytes || payloadBytes - position < 2) {
          return HalftoneStatus::TruncatedInput;
        }
        if (sameName(payload + start, position - start + 1, response.printerName)) {
          const uint8_t selection = payload[position + 1];
          if (selection == 255) return HalftoneStatus::Okay;
          selectedBank = selection & 15;
          selectedGroup = selection >> 4;
          if (selectedBank > 6) return HalftoneStatus::InvalidData;
          found = true;
          break;
        }
        position += 2;
      }
      if (!found) return HalftoneStatus::InvalidData;
    } else if (type != 255 || index + 1 != blocks) {
      return HalftoneStatus::InvalidData;
    }
    offset += blockBytes;
  }
  if (!columns || columns > 12 || !banks || banks > 6 ||
      !groups || groups > 6 || selectedBank >= banks) return HalftoneStatus::InvalidData;
  if (!width) return HalftoneStatus::Okay;
  if (size_t(columns) * banks * groups != response.idBytes) return HalftoneStatus::InvalidData;
  if (response.dropMode == 1 && selectedGroup >= groups) return HalftoneStatus::InvalidData;
  for (unsigned channel = 0; channel < mappedCount; ++channel) {
    if (!mapped[channel]) return HalftoneStatus::Unsupported;
    auto& mapping = output.channels[channel];
    mapping.indexCount = uint8_t(width);
    mapping.groupCount = uint8_t(response.dropMode == 1 ? 1 : groups);
    for (unsigned group = 0; group < groups; ++group) {
      const unsigned sourceGroup = response.dropMode == 1 ? selectedGroup : group;
      const size_t base = size_t(columns) * (sourceGroup * banks + selectedBank);
      for (unsigned item = 0; item < width; ++item) {
        const size_t selector = base + selectors[channel][item];
        if (selector >= response.idBytes || selector >= 255) return HalftoneStatus::InvalidData;
        mapping.indices[group][item] = uint8_t(selector);
      }
    }
  }
  output.enabled = true;
  return HalftoneStatus::Okay;
}

HalftoneStatus parseV2(const uint8_t* resource, size_t bytes,
                      const SmbIdResponseView& response, const SmbDensityState& state,
                      SmbIdConfigSelection& output) {
  if (bytes < 26) return HalftoneStatus::TruncatedInput;
  uint8_t printer = 254, head = 254;
  auto status = dictionaryIndex(resource, bytes, read32(resource + 16),
                                response.printerName, printer);
  if (status != HalftoneStatus::Okay) return status;
  status = dictionaryIndex(resource, bytes, read16(resource + 20), response.headName, head);
  if (status != HalftoneStatus::Okay) return status;
  size_t offset = read16(resource + 24);
  if (!bounded(resource, bytes, offset, 1)) return HalftoneStatus::TruncatedInput;
  const unsigned count = resource[offset++];
  size_t selected = 0;
  for (unsigned index = 0; index < count; ++index) {
    if (!bounded(resource, bytes, offset, 8)) return HalftoneStatus::TruncatedInput;
    const uint8_t* entry = resource + offset;
    if (entry[0] == response.outputKind && entry[1] == response.dropMode &&
        (entry[2] == 255 || entry[2] == printer) && (entry[3] == 255 || entry[3] == head)) {
      selected = read32(entry + 4);
      break;
    }
    offset += 8;
  }
  if (!selected) return HalftoneStatus::Okay;
  SmbOutputLayout layout;
  status = describeSmbOutput(response.outputKind, response.dropMode, layout);
  if (status != HalftoneStatus::Okay || !layout.supported) return status;
  if (!bounded(resource, bytes, selected, 2)) return HalftoneStatus::TruncatedInput;
  if (resource[selected] != layout.totalGroups) return HalftoneStatus::InvalidData;
  const unsigned width = resource[selected + 1];
  if (width < 1 || width > 2) return HalftoneStatus::InvalidData;
  selected += 2;
  const size_t required = size_t(layout.totalGroups) * width;
  if (!bounded(resource, bytes, selected, required)) return HalftoneStatus::TruncatedInput;
  uint32_t colors[10] = {};
  size_t starts[10] = {};
  size_t position = selected;
  for (unsigned channel = 0; channel < layout.channelCount; ++channel) {
    colors[channel] = layout.colors[channel];
    starts[channel] = position;
    position += size_t(layout.groups[channel]) * width;
  }
  for (unsigned channel = 0; channel < state.channelCount; ++channel) {
    const int slot = selectColor(state, channel, colors, layout.channelCount);
    if (slot < 0) continue;
    auto& mapping = output.channels[channel];
    mapping.groupCount = layout.groups[slot];
    mapping.indexCount = uint8_t(width);
    for (unsigned group = 0; group < mapping.groupCount; ++group) {
      for (unsigned item = 0; item < width; ++item) {
        mapping.indices[group][item] =
            resource[starts[slot] + size_t(group) * width + item];
      }
    }
  }
  output.enabled = true;
  return HalftoneStatus::Okay;
}

}  // namespace

HalftoneStatus parseSmbIdResponse(const SmbIdCorrectionRequest& request,
                                SmbIdResponseView& output) {
  const Region target = {&output, sizeof(output)};
  if (!separate(target, {&request, sizeof(request)})) return HalftoneStatus::Unsupported;
  const Region inputs[] = {
      {request.response, request.responseBytes},
      {request.printerName, request.printerNameBytes}, {request.headName, request.headNameBytes}};
  for (const auto& input : inputs) {
    if (input.bytes && !separate(target, input)) return HalftoneStatus::Unsupported;
  }
  SmbIdResponseView value;
  if (request.rateIdentifier == 0xffffffffu || (!request.response && !request.responseBytes)) {
    output = value;
    return HalftoneStatus::Okay;
  }
  auto status = copyName(request.printerName, request.printerNameBytes, true, value.printerName);
  if (status != HalftoneStatus::Okay) return status;
  status = copyName(request.headName, request.headNameBytes, false, value.headName);
  if (status != HalftoneStatus::Okay) return status;
  if (!request.response || request.responseBytes < 3) return HalftoneStatus::TruncatedInput;
  const unsigned length = request.response[1];
  if (length < 2) return HalftoneStatus::InvalidData;
  if (request.responseBytes < size_t(length) + 2) return HalftoneStatus::TruncatedInput;
  value.ids = request.response + 3;
  value.idBytes = length - 1;
  value.outputKind = request.outputKind;
  value.dropMode = request.dropMode;
  for (unsigned index = 0; index < value.idBytes; ++index) {
    if (value.ids[index]) value.active = true;
  }
  output = value;
  return HalftoneStatus::Okay;
}

HalftoneStatus describeSmbOutput(uint32_t kind, uint32_t dropMode,
                               SmbOutputLayout& output) {
  static const uint8_t tables[29][11] = {
      {1, 0}, {4, 1, 2, 3, 0}, {3, 1, 2, 3}, {6, 1, 2, 3, 0, 4, 5},
      {7, 1, 2, 3, 0, 4, 5, 6}, {4, 1, 2, 3, 0}, {7, 1, 2, 3, 0, 4, 5, 7},
      {7, 1, 2, 3, 0, 8, 9, 10}, {6, 1, 2, 3, 0, 8, 9},
      {8, 1, 2, 3, 0, 4, 5, 7, 11}, {8, 1, 2, 3, 12, 8, 9, 10, 13},
      {4, 1, 2, 3, 0}, {7, 1, 2, 3, 0, 8, 14, 10}, {6, 1, 2, 3, 0, 8, 14},
      {8, 1, 2, 3, 12, 8, 14, 10, 13}, {8, 1, 2, 3, 0, 4, 5, 14, 15},
      {10, 1, 2, 3, 0, 4, 5, 7, 11, 14, 15}, {7, 1, 2, 3, 0, 15, 14, 10},
      {5, 1, 2, 3, 12, 13}, {8, 1, 2, 3, 12, 15, 14, 10, 13},
      {9, 1, 2, 3, 0, 4, 5, 14, 15, 16},
      {9, 129, 130, 131, 128, 132, 133, 142, 143, 144},
      {5, 132, 133, 131, 128, 144}, {1, 16}, {5, 1, 2, 3, 0, 17},
      {5, 1, 2, 3, 0, 17}, {4, 1, 2, 3, 0}, {8, 1, 2, 3, 0, 8, 14, 9, 10},
      {5, 1, 2, 3, 12, 13}};
  SmbOutputLayout value;
  if (kind < 29) {
    const bool special = (kind == 11 || kind == 25 || kind == 28) &&
        (dropMode == 34 || dropMode == 66);
    if (special || dropMode == 1 || dropMode == 2) {
      value.supported = true;
      value.channelCount = tables[kind][0];
      const uint8_t order[] = {3, 0, 1, 2};
      for (unsigned channel = 0;
           channel < value.channelCount && channel < sizeof(value.groups); ++channel) {
        const unsigned slot = value.channelCount >= 4 && channel < 4 ? order[channel] : channel;
        value.colors[channel] = tables[kind][slot + 1];
        value.groups[channel] = special && (channel == 1 || channel == 2) ?
            uint8_t(dropMode == 34 ? 5 : 6) : uint8_t(dropMode == 1 ? 1 : 3);
        value.totalGroups = uint8_t(value.totalGroups + value.groups[channel]);
      }
    }
  }
  output = value;
  return HalftoneStatus::Okay;
}

HalftoneStatus parseSmbIdConfig(const uint8_t* resource, size_t bytes,
                              const SmbIdResponseView& response,
                              const SmbDensityState& state,
                              SmbIdConfigSelection& output) {
  const Region target = {&output, sizeof(output)};
  const Region inputs[] = {{&response, sizeof(response)}, {&state, sizeof(state)},
                           {resource, bytes}, {response.ids, response.idBytes}};
  for (const auto& input : inputs) {
    if (input.bytes && !separate(target, input)) return HalftoneStatus::Unsupported;
  }
  if (!initialized(state) || !terminated(response.printerName) ||
      !terminated(response.headName) || response.idBytes > 254 ||
      (response.idBytes && !valid({response.ids, response.idBytes}))) return HalftoneStatus::Unsupported;
  SmbIdConfigSelection value;
  value.channelCount = state.channelCount;
  if (!response.active) {
    output = value;
    return HalftoneStatus::Okay;
  }
  if (!resource || bytes < 10) return HalftoneStatus::TruncatedInput;
  const uint8_t magic[] = {0x48, 0x4c, 0x3c, 0x63};
  if (std::memcmp(resource, magic, 4)) return HalftoneStatus::InvalidHeader;
  const unsigned version = read16(resource + 8);
  if (version != 1 && version != 2) return HalftoneStatus::InvalidHeader;
  value.version = uint8_t(version);
  const auto status = version == 1 ? parseV1(resource, bytes, response, state, value) :
      parseV2(resource, bytes, response, state, value);
  if (status == HalftoneStatus::Okay) output = value;
  return status;
}

HalftoneStatus parseSmbIdRates(const uint8_t* resource, size_t bytes,
                             const SmbDensityState& state,
                             const SmbIdConfigSelection& selection,
                             SmbIdRateView& output) {
  const Region target = {&output, sizeof(output)};
  const Region inputs[] = {{&state, sizeof(state)}, {&selection, sizeof(selection)}, {resource, bytes}};
  for (const auto& input : inputs) {
    if (input.bytes && !separate(target, input)) return HalftoneStatus::Unsupported;
  }
  if (!initialized(state) || selection.channelCount != state.channelCount) {
    return HalftoneStatus::Unsupported;
  }
  SmbIdRateView value;
  value.channelCount = state.channelCount;
  if (!selection.enabled) {
    output = value;
    return HalftoneStatus::Okay;
  }
  if (!resource || bytes < 32) return HalftoneStatus::TruncatedInput;
  const uint8_t magic[] = {0xa9, 0x81, 0x55, 0x27, 0x40, 0xaa, 0x35, 0x4a};
  if (std::memcmp(resource, magic, 8) || read16(resource + 8) != 1 ||
      read16(resource + 14) != 1 || read16(resource + 16) != 2) return HalftoneStatus::InvalidHeader;
  const unsigned slots = resource[18], groups = resource[19], linear = resource[20];
  if (slots > 10 || groups > 6 || linear > 1) return HalftoneStatus::Unsupported;
  const size_t rowBytes = size_t(groups) * 2 + 2;
  if (!bounded(resource, bytes, 32, size_t(slots) * rowBytes)) return HalftoneStatus::TruncatedInput;
  uint32_t colors[10] = {};
  for (unsigned slot = 0; slot < slots; ++slot) colors[slot] = read16(resource + 32 + slot * rowBytes);
  value.linear = linear != 0;
  for (unsigned channel = 0; channel < state.channelCount; ++channel) {
    const auto& mapping = selection.channels[channel];
    if (mapping.groupCount > groups || mapping.groupCount > 6 || mapping.indexCount > 2) {
      return HalftoneStatus::InvalidData;
    }
    value.groupCounts[channel] = mapping.groupCount;
    const int slot = selectColor(state, channel, colors, slots);
    for (unsigned group = 0; group < mapping.groupCount; ++group) {
      auto& view = value.channels[channel][group];
      view.indexCount = mapping.indexCount;
      view.indices[0] = mapping.indices[group][0];
      view.indices[1] = mapping.indices[group][1];
      view.linear = value.linear;
      if (slot < 0) continue;
      const size_t offset = read16(resource + 34 + size_t(slot) * rowBytes + group * 2);
      const size_t curveBytes = linear ? 8 : 512;
      if (!bounded(resource, bytes, offset, curveBytes)) return HalftoneStatus::TruncatedInput;
      if (linear && read16(resource + offset) == read16(resource + offset + 4)) {
        return HalftoneStatus::InvalidData;
      }
      view.curve = resource + offset;
      view.curveBytes = curveBytes;
    }
  }
  output = value;
  return HalftoneStatus::Okay;
}

HalftoneStatus applySmbIdCorrection(const SmbIdCorrectionRequest& request,
                                  const SmbIdCorrectionResources& resources,
                                  const SmbWeightTableView* tables, size_t tableCount,
                                  SmbDensityState& state,
                                  SmbIdCorrectionWorkspace& workspace) {
  const Region targets[] = {{&state, sizeof(state)}, {&workspace, sizeof(workspace)}};
  if (!separate(targets[0], targets[1]) || !initialized(state) || tableCount > 10) {
    return HalftoneStatus::Unsupported;
  }
  const Region inputs[] = {
      {&request, sizeof(request)}, {&resources, sizeof(resources)},
      {request.response, request.responseBytes},
      {request.printerName, request.printerNameBytes}, {request.headName, request.headNameBytes},
      {resources.config, resources.configBytes}, {resources.rate, resources.rateBytes},
      {tables, tableCount * sizeof(*tables)}};
  for (const auto& target : targets) {
    for (const auto& input : inputs) {
      if (input.bytes && !separate(target, input)) return HalftoneStatus::Unsupported;
    }
  }
  auto status = parseSmbIdResponse(request, workspace.response);
  if (status != HalftoneStatus::Okay || !workspace.response.active) return status;
  status = parseSmbIdConfig(resources.config, resources.configBytes, workspace.response,
                           state, workspace.selection);
  if (status != HalftoneStatus::Okay || !workspace.selection.enabled) return status;
  if (resources.rateIdentifier != request.rateIdentifier) return HalftoneStatus::InvalidData;
  status = parseSmbIdRates(resources.rate, resources.rateBytes, state, workspace.selection,
                          workspace.rates);
  if (status != HalftoneStatus::Okay) return status;
  if (tableCount < state.channelCount || (state.channelCount && !tables)) {
    return HalftoneStatus::TruncatedInput;
  }
  for (unsigned channel = 0; channel < state.channelCount; ++channel) {
    if (state.colors[channel] == 255) continue;
    const auto& table = tables[channel];
    if (table.drops > workspace.rates.groupCounts[channel] || table.drops > 6 ||
        !table.densityCount || table.densityCount > 65536) return HalftoneStatus::InvalidData;
    if (table.drops) {
      const size_t required = size_t(table.densityCount) * 6;
      if (!table.rates || table.rateWords < required) return HalftoneStatus::TruncatedInput;
      for (const auto& target : targets) {
        if (!separate(target, {table.rates, required * sizeof(uint32_t)})) {
          return HalftoneStatus::Unsupported;
        }
      }
    }
  }
  workspace.pending = state;
  SmbDensityAdjustmentView adjustment;
  adjustment.channelCount = state.channelCount;
  adjustment.entryBytes = 4;
  adjustment.fractionBits = 8;
  for (unsigned channel = 0; channel < state.channelCount; ++channel) {
    if (state.colors[channel] == 255) continue;
    SmbIdFactors factors;
    status = calculateSmbIdFactors(workspace.response.ids, workspace.response.idBytes,
                                  workspace.rates.channels[channel], tables[channel].drops, factors);
    if (status != HalftoneStatus::Okay) return status;
    status = buildSmbWeightIndices(tables[channel], workspace.pending.curves[channel], 256,
                                  factors, workspace.indices[channel], 256, workspace.weights);
    if (status != HalftoneStatus::Okay) return status;
    adjustment.curves[channel] = reinterpret_cast<const uint8_t*>(workspace.indices[channel]);
    adjustment.curveBytes[channel] = 1024;
    adjustment.enabledMask |= uint16_t(uint16_t(1) << channel);
  }
  status = mergeSmbDensity(adjustment, workspace.pending, workspace.density);
  if (status == HalftoneStatus::Okay) state = workspace.pending;
  return status;
}

}  // namespace vendor
}  // namespace l310
