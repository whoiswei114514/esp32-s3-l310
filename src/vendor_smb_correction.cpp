#include "vendor_smb_correction.h"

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

bool aligned(const void* pointer) {
  return reinterpret_cast<uintptr_t>(pointer) % alignof(uint32_t) == 0;
}

uint32_t read16(const uint8_t* source) {
  return uint32_t(source[0]) | uint32_t(source[1]) << 8;
}

int32_t signedBits(uint32_t value) {
  return value <= uint32_t(std::numeric_limits<int32_t>::max()) ? int32_t(value) :
      int32_t(int64_t(value) - 0x100000000ll);
}

HalftoneStatus validateTable(const SmbWeightTableView& table,
                            const SmbIdFactors& factors) {
  if (!table.densityCount || table.densityCount > 65536 ||
      table.drops > 6 || factors.count < table.drops || factors.count > 6) {
    return HalftoneStatus::Unsupported;
  }
  if (table.drops) {
    const size_t required = size_t(table.densityCount) * 6;
    if (!table.rates || table.rateWords < required) return HalftoneStatus::TruncatedInput;
    if (!aligned(table.rates) ||
        !valid({table.rates, required * sizeof(uint32_t)})) return HalftoneStatus::Unsupported;
  }
  return HalftoneStatus::Okay;
}

uint32_t weight(const SmbWeightTableView& table, const SmbIdFactors& factors,
                uint32_t density) {
  unsigned bits = 0;
  for (uint32_t remaining = table.densityCount - 1; remaining; remaining >>= 1) ++bits;
  const unsigned shift = 16 - bits;
  uint32_t fraction = density & ((uint32_t(1) << shift) - 1);
  uint32_t lower = density >> shift;
  if (lower >= table.densityCount) {
    lower = table.densityCount - 1;
    fraction = 0;
  }
  uint32_t result = 0;
  for (unsigned drop = 0; drop < table.drops; ++drop) {
    uint32_t rate = table.rates[size_t(lower) * 6 + drop];
    if (fraction && lower < table.densityCount - 1) {
      const uint32_t next = table.rates[size_t(lower + 1) * 6 + drop];
      rate += (next - rate) * fraction >> shift;
    }
    result += ((rate * factors.values[drop]) >> 8) * table.dropSizes[drop];
  }
  return result;
}

}  // namespace

HalftoneStatus calculateSmbWeight(const SmbWeightTableView& table,
                                 const SmbIdFactors& factors, uint32_t density,
                                 uint32_t& output) {
  const auto status = validateTable(table, factors);
  if (status != HalftoneStatus::Okay) return status;
  const Region target = {&output, sizeof(output)};
  const Region inputs[] = {{&table, sizeof(table)}, {&factors, sizeof(factors)}};
  for (const auto& input : inputs) {
    if (!separate(target, input)) return HalftoneStatus::Unsupported;
  }
  if (table.drops &&
      !separate(target, {table.rates, size_t(table.densityCount) * 6 * sizeof(uint32_t)})) {
    return HalftoneStatus::Unsupported;
  }
  output = weight(table, factors, density);
  return HalftoneStatus::Okay;
}

HalftoneStatus calculateSmbIdFactors(const uint8_t* ids, size_t idBytes,
                                    const SmbIdGroupView* groups, size_t groupCount,
                                    SmbIdFactors& output) {
  if (groupCount > 6) return HalftoneStatus::Unsupported;
  if ((!ids && idBytes) || (!groups && groupCount)) return HalftoneStatus::TruncatedInput;
  const Region target = {&output, sizeof(output)};
  if (idBytes && !separate(target, {ids, idBytes})) return HalftoneStatus::Unsupported;
  if (groupCount &&
      !separate(target, {groups, groupCount * sizeof(*groups)})) return HalftoneStatus::Unsupported;
  SmbIdFactors value;
  value.count = uint8_t(groupCount);
  for (unsigned index = 0; index < groupCount; ++index) {
    const auto& group = groups[index];
    if (group.indexCount > 2) return HalftoneStatus::Unsupported;
    unsigned sum = 0, count = 0;
    for (unsigned item = 0; item < group.indexCount; ++item) {
      if (group.indices[item] == 255) continue;
      if (group.indices[item] >= idBytes) return HalftoneStatus::TruncatedInput;
      sum += ids[group.indices[item]];
      ++count;
    }
    const uint32_t position = count ? (sum + count / 2) / count : 0;
    if (!group.curve) {
      if (group.curveBytes) return HalftoneStatus::TruncatedInput;
      continue;
    }
    const size_t required = group.linear ? 8 : 512;
    if (group.curveBytes < required) return HalftoneStatus::TruncatedInput;
    if (!separate(target, {group.curve, required})) return HalftoneStatus::Unsupported;
    if (!group.linear) {
      value.values[index] = (read16(group.curve + position * 2) + 128) << 8;
      continue;
    }
    const uint32_t firstX = read16(group.curve);
    const uint32_t firstY = (read16(group.curve + 2) + 128) << 8;
    const uint32_t secondX = read16(group.curve + 4);
    const uint32_t secondY = (read16(group.curve + 6) + 128) << 8;
    const int32_t divisor = signedBits(secondX - firstX);
    const int32_t numerator = signedBits((position - firstX) * (secondY - firstY));
    if (!divisor || (numerator == std::numeric_limits<int32_t>::min() && divisor == -1)) {
      return HalftoneStatus::InvalidData;
    }
    const uint32_t quotient = uint32_t(int64_t(numerator) / divisor);
    const int32_t interpolated = signedBits(firstY + quotient);
    value.values[index] = interpolated < 32768 ? 32768u :
        interpolated > 98048 ? 98048u : uint32_t(interpolated);
  }
  output = value;
  return HalftoneStatus::Okay;
}

HalftoneStatus buildSmbWeightIndices(const SmbWeightTableView& table,
                                    const uint32_t* positions, size_t positionWords,
                                    const SmbIdFactors& factors,
                                    uint32_t* output, size_t outputWords,
                                    SmbWeightWorkspace& workspace) {
  const auto status = validateTable(table, factors);
  if (status != HalftoneStatus::Okay) return status;
  if (!positions || positionWords < 256 || !output || outputWords < 256) {
    return HalftoneStatus::TruncatedInput;
  }
  if (!aligned(positions) || !aligned(output)) return HalftoneStatus::Unsupported;
  const Region targets[] = {{output, 1024}, {&workspace, sizeof(workspace)}};
  if (!separate(targets[0], targets[1])) return HalftoneStatus::Unsupported;
  const Region inputs[] = {
      {&table, sizeof(table)}, {&factors, sizeof(factors)}, {positions, 1024}};
  for (const auto& target : targets) {
    for (const auto& input : inputs) {
      if (!separate(target, input)) return HalftoneStatus::Unsupported;
    }
    if (table.drops &&
        !separate(target, {table.rates, size_t(table.densityCount) * 6 * sizeof(uint32_t)})) {
      return HalftoneStatus::Unsupported;
    }
  }
  SmbIdFactors identity;
  identity.count = table.drops;
  for (unsigned index = 0; index < 256; ++index) {
    workspace.reference[index] = weight(table, identity, positions[index]);
  }
  unsigned lower = 0;
  uint32_t first = workspace.reference[0], second = workspace.reference[1];
  for (unsigned index = 0; index < 256; ++index) {
    const uint32_t adjusted = weight(table, factors, positions[index]);
    while (adjusted < first && lower) {
      second = first;
      first = workspace.reference[--lower];
    }
    while (adjusted > second && lower < 255) {
      first = second;
      ++lower;
      if (lower < 255) second = workspace.reference[lower + 1];
    }
    uint32_t mapped = uint32_t(lower) << 8;
    if (adjusted != first && lower != 255) {
      uint32_t denominator = second - first;
      uint32_t numerator = adjusted - first;
      if (denominator > 0xff8000) denominator >>= 8;
      else numerator <<= 8;
      if (!denominator) return HalftoneStatus::InvalidData;
      mapped += (numerator + denominator / 2) / denominator;
    }
    workspace.mapped[index] = mapped;
  }
  std::memcpy(output, workspace.mapped, 1024);
  return HalftoneStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
