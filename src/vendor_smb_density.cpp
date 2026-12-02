#include "vendor_smb_density.h"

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

uint32_t read16(const uint8_t* source) {
  return uint32_t(source[0]) | uint32_t(source[1]) << 8;
}

uint32_t read32(const uint8_t* source) {
  return uint32_t(source[0]) | uint32_t(source[1]) << 8 |
      uint32_t(source[2]) << 16 | uint32_t(source[3]) << 24;
}

int32_t signedBits(uint32_t value) {
  return value <= uint32_t(std::numeric_limits<int32_t>::max()) ? int32_t(value) :
      int32_t(int64_t(value) - 0x100000000ll);
}

bool initialized(const SmbDensityState& state) {
  return state.initialized && state.channelCount <= 10;
}

}  // namespace

uint8_t smbResourceColorCode(int32_t code) {
  if ((code >= 0 && code <= 18) || (code >= 128 && code <= 133) ||
      (code >= 142 && code <= 144)) return uint8_t(code);
  return 254;
}

HalftoneStatus initializeSmbDensity(const uint8_t* colors, size_t count,
                                    bool allowBlackFallback, SmbDensityState& output) {
  if (count > 10) return HalftoneStatus::Unsupported;
  const Region regions[] = {{&output, sizeof(output)}, {colors, count}};
  if (!disjoint(regions, count ? 2 : 1)) return HalftoneStatus::Unsupported;
  for (auto& curve : output.curves) {
    for (unsigned index = 0; index < 256; ++index) curve[index] = index << 8;
  }
  std::memset(output.colors, 255, sizeof(output.colors));
  if (count) std::memcpy(output.colors, colors, count);
  output.channelCount = uint8_t(count);
  output.allowBlackFallback = allowBlackFallback;
  output.initialized = true;
  return HalftoneStatus::Okay;
}

HalftoneStatus parseSmbDensityCalibration(const uint8_t* resource, size_t bytes,
                                         const SmbDensityState& state,
                                         SmbDensityAdjustmentView& output) {
  if (!resource || bytes < 32) return HalftoneStatus::TruncatedInput;
  const Region regions[] = {
      {resource, bytes}, {&state, sizeof(state)}, {&output, sizeof(output)}};
  if (!disjoint(regions, 3) || !initialized(state)) return HalftoneStatus::Unsupported;
  if (read32(resource + 8) != 400 || read32(resource + 16) != 256 ||
      read32(resource + 20) != 12) return HalftoneStatus::Unsupported;
  const uint32_t slots = read32(resource + 24);
  if (slots > 12) return HalftoneStatus::Unsupported;
  const size_t declared = read32(resource);
  if (declared < 128 + size_t(slots) * 512) return HalftoneStatus::InvalidHeader;
  if (bytes < declared) return HalftoneStatus::TruncatedInput;

  uint8_t colors[12] = {};
  int black = -1, fallback = -1;
  for (unsigned index = 0; index < slots; ++index) {
    colors[index] = smbResourceColorCode(signedBits(read32(resource + 36 + index * 8)));
    if (!colors[index]) black = int(index);
    if (colors[index] == 254) fallback = int(index);
  }
  SmbDensityAdjustmentView view;
  view.channelCount = state.channelCount;
  view.entryBytes = 2;
  view.fractionBits = 4;
  for (unsigned channel = 0; channel < state.channelCount; ++channel) {
    int selected = -1;
    for (unsigned index = 0; index < slots; ++index) {
      if (colors[index] == state.colors[channel]) {
        selected = int(index);
        break;
      }
    }
    if (selected < 0 && state.allowBlackFallback &&
        (state.colors[channel] == 12 || state.colors[channel] == 13)) selected = black;
    if (selected < 0) selected = fallback;
    if (selected < 0 || state.colors[channel] == 255) continue;
    const size_t offset = read32(resource + 32 + unsigned(selected) * 8);
    if (offset > declared || declared - offset < 512) return HalftoneStatus::TruncatedInput;
    view.curves[channel] = resource + offset;
    view.curveBytes[channel] = 512;
    view.enabledMask |= uint16_t(uint16_t(1) << channel);
  }
  output = view;
  return HalftoneStatus::Okay;
}

HalftoneStatus mergeSmbDensity(const SmbDensityAdjustmentView& adjustment,
                               SmbDensityState& state, SmbDensityWorkspace& workspace) {
  const Region descriptors[] = {
      {&adjustment, sizeof(adjustment)}, {&state, sizeof(state)}, {&workspace, sizeof(workspace)}};
  if (!disjoint(descriptors, 3) || !initialized(state) ||
      adjustment.channelCount != state.channelCount || adjustment.fractionBits > 8 ||
      (adjustment.entryBytes != 2 && adjustment.entryBytes != 4) ||
      (adjustment.enabledMask & ~((uint32_t(1) << state.channelCount) - 1))) {
    return HalftoneStatus::Unsupported;
  }
  const size_t required = size_t(adjustment.entryBytes) * 256;
  for (unsigned channel = 0; channel < state.channelCount; ++channel) {
    if (!(adjustment.enabledMask & (uint16_t(1) << channel)) ||
        state.colors[channel] == 255) continue;
    if (!adjustment.curves[channel] || adjustment.curveBytes[channel] < required) {
      return HalftoneStatus::TruncatedInput;
    }
    for (const auto& descriptor : descriptors) {
      const Region pair[] = {{adjustment.curves[channel], required}, descriptor};
      if (!disjoint(pair, 2)) return HalftoneStatus::Unsupported;
    }
  }

  const unsigned bits = adjustment.fractionBits;
  const uint32_t mask = (uint32_t(1) << bits) - 1;
  for (unsigned channel = 0; channel < state.channelCount; ++channel) {
    if (!(adjustment.enabledMask & (uint16_t(1) << channel)) ||
        state.colors[channel] == 255) continue;
    std::memcpy(workspace.previous, state.curves[channel], sizeof(workspace.previous));
    for (unsigned index = 0; index < 256; ++index) {
      const uint8_t* entry = adjustment.curves[channel] + size_t(index) * adjustment.entryBytes;
      const uint32_t position = adjustment.entryBytes == 2 ? read16(entry) : read32(entry);
      const uint32_t lower = position >> bits;
      uint32_t value = workspace.previous[255];
      if (lower < 255) {
        const uint32_t fraction = (position & mask) << (8 - bits);
        value = workspace.previous[lower] +
            ((workspace.previous[lower + 1] - workspace.previous[lower]) * fraction >> 8);
      }
      state.curves[channel][index] = value;
    }
  }
  return HalftoneStatus::Okay;
}

HalftoneStatus applySmbDensityCalibration(const uint8_t* resource, size_t bytes,
                                         SmbDensityState& state,
                                         SmbDensityWorkspace& workspace) {
  const Region descriptors[] = {{&state, sizeof(state)}, {&workspace, sizeof(workspace)}};
  if (!disjoint(descriptors, 2) || !initialized(state)) return HalftoneStatus::Unsupported;
  if (!resource) return bytes ? HalftoneStatus::TruncatedInput : HalftoneStatus::Okay;
  const Region regions[] = {
      {resource, bytes}, {&state, sizeof(state)}, {&workspace, sizeof(workspace)}};
  if (bytes && !disjoint(regions, 3)) return HalftoneStatus::Unsupported;
  SmbDensityAdjustmentView view;
  const auto result = parseSmbDensityCalibration(resource, bytes, state, view);
  return result == HalftoneStatus::Okay ? mergeSmbDensity(view, state, workspace) : result;
}

}  // namespace vendor
}  // namespace l310
