#include "vendor_icm_page.h"

#include <initializer_list>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

struct Range {
  uintptr_t begin = 0;
  uintptr_t end = 0;
};
bool range(const void* pointer, size_t bytes, Range& output) {
  const auto begin = reinterpret_cast<uintptr_t>(pointer);
  if (bytes && (!pointer || bytes > std::numeric_limits<uintptr_t>::max() - begin))
    return false;
  output.begin = begin;
  output.end = begin + bytes;
  return true;
}
bool avoids(const void* destination, size_t bytes, const void* source, size_t sourceBytes) {
  Range first, second;
  return range(destination, bytes, first) && range(source, sourceBytes, second) &&
      (first.begin == first.end || second.begin == second.end ||
       first.begin >= second.end || second.begin >= first.end);
}
bool integer(int64_t value) {
  return value >= std::numeric_limits<int32_t>::min() &&
         value <= std::numeric_limits<int32_t>::max();
}
bool avoidsWords(const void* target, size_t bytes, const WeaveWords& source) {
  return source.count <= std::numeric_limits<size_t>::max() / 2 &&
      avoids(target, bytes, source.data, source.count * 2);
}
bool avoidsIcmResources(const PackedIcmModel& source, const void* target, size_t bytes) {
  if (source.unitCount > 16) return false;
  for (const auto& table : source.globalTables)
    if (!avoids(target, bytes, table.data, table.bytes)) return false;
  for (size_t index = 0; index < source.unitCount; ++index)
    if (!avoidsWords(target, bytes, source.units[index].positions) ||
        !avoids(target, bytes, source.units[index].pol.data, source.units[index].pol.bytes))
      return false;
  for (const auto& words : {source.expansionKeys, source.expansionData, source.alternate})
    if (!avoidsWords(target, bytes, words)) return false;
  for (const auto& data : {source.pol.first, source.pol.second, source.similarMasks,
      source.extra.values, source.mask.colors, source.mask.offsets,
      source.paletteSources, source.paletteDestinations})
    if (!avoids(target, bytes, data.data, data.bytes)) return false;
  return true;
}
int16_t negativeWord(const uint8_t* data) {
  const uint32_t value = uint32_t(data[0]) | (uint32_t(data[1]) << 8);
  const uint16_t negative = uint16_t(0u - value);
  return int16_t(negative < 32768 ? int32_t(negative) : int32_t(negative) - 65536);
}

}  // namespace

IcmStatus measureIcmPrintLayout(const PackedPrinterModel& model, uint32_t rowBytes,
                               IcmPrintLayout& output) {
  const auto& source = model.icm;
  if (!rowBytes || rowBytes > uint32_t(std::numeric_limits<int32_t>::max()) ||
      source.resolution[0] <= 0 || source.resolution[1] <= 0 ||
      (source.resolution[2] != 1 && source.resolution[2] != 2) ||
      source.expansionOffset <= 0 || source.expansionColumns <= 0 ||
      source.expansionColumns > 16 || source.unitCount > 16 ||
      model.weave.basePitch <= 0 ||
      !avoids(&output, sizeof(output), &model, sizeof(model)))
    return IcmStatus::InvalidData;
  IcmPrintLayout result;
  const int repeat = source.resolution[0] / source.expansionOffset;
  if (repeat != 1 && repeat != 2 && repeat != 4 && repeat != 8 && repeat != 16)
    return IcmStatus::Unsupported;
  result.jump.repeat = uint8_t(repeat);
  result.jump.depth = uint8_t(source.resolution[2]);
  result.jump.columns = uint8_t(source.expansionColumns);
  for (size_t index = 0; index < source.unitCount; ++index) {
    const auto& unit = source.units[index];
    if (!(unit.flags & 0x30u)) continue;
    if (unit.period <= 0 || unit.positions.count != size_t(unit.period) ||
        !avoids(&output, sizeof(output), unit.positions.data, unit.positions.count * 2))
      return IcmStatus::InvalidData;
    result.jump.polMasks = unit.positions;
    break;
  }
  const auto status = measureIcmJump(result.jump, result.jumpSizing);
  if (status != IcmStatus::Okay) return status;
  result.alignment = uint32_t(repeat * source.resolution[2] * source.resolution[2]);
  const uint64_t numerator = uint64_t(result.alignment) + uint32_t(repeat) + rowBytes - 1;
  const uint64_t pitch = uint32_t(repeat) * (numerator / uint32_t(repeat));
  const uint64_t raster = (pitch / uint32_t(repeat) + 2) & ~uint64_t(1);
  const uint64_t blank = raster * uint32_t(repeat);
  if (numerator > uint64_t(std::numeric_limits<int32_t>::max()) ||
      pitch > uint64_t(std::numeric_limits<int32_t>::max()) ||
      raster > uint64_t(std::numeric_limits<int32_t>::max()) ||
      blank > uint64_t(std::numeric_limits<int32_t>::max()))
    return IcmStatus::InvalidData;
  result.pitch = uint32_t(pitch);
  result.rasterBytes = uint32_t(raster);
  result.blankBytes = uint32_t(blank);
  const int32_t resolution = source.alternateEnabled ? source.alternateKind : source.resolution[1];
  if (resolution <= 0) return IcmStatus::InvalidData;
  for (size_t index = 0; index < 2; ++index) {
    const int64_t numeratorHead = int64_t(resolution) * model.weave.adjustmentParameters[index + 2] +
                                  model.weave.basePitch - 1;
    const int64_t rows = numeratorHead / model.weave.basePitch;
    if (!integer(numeratorHead) || numeratorHead < 0 ||
        rows > std::numeric_limits<int16_t>::max())
      return IcmStatus::InvalidData;
    result.headRows[index] = int16_t(rows);
  }
  output = result;
  return IcmStatus::Okay;
}

IcmStatus prepareIcmJobControls(const PackedWeaveModel& weave, const PackedIcmModel& source,
                                uint8_t kind, uint32_t flags, int16_t physicalAdjustment,
                                PackedIcmModel& output) {
  if (kind > 4 || physicalAdjustment < -128 || physicalAdjustment > 127 ||
      source.variantScratchBytes <= 0 || weave.ruleCount < 1 || weave.ruleCount > 4 ||
      !avoids(&output, sizeof(output), &source, sizeof(source)) ||
      !avoids(&output, sizeof(output), &weave, sizeof(weave)) ||
      !avoidsIcmResources(source, &output, sizeof(output)) ||
      !avoidsWords(&output, sizeof(output), weave.page.physicalOffsets) ||
      !avoidsWords(&output, sizeof(output), weave.physicalAdjustments))
    return IcmStatus::InvalidData;
  PackedIcmModel result = source;
  bool recalculate = false;
  if ((flags & 2u) && result.variantFlags[1]) {
    result.variantFlags[1] = 0;
    recalculate = true;
  }
  if (((flags & 4u) || kind == 2) && result.pol.enabled) {
    result.pol.enabled = 0;
    result.similarEnabled = 0;
    recalculate = true;
  }
  if (recalculate) {
    if (weave.page.physicalAdjustment && physicalAdjustment)
      return IcmStatus::Unsupported;
    const int16_t selected = weave.modes[0];
    if (selected < 0) return IcmStatus::Unsupported;
    const auto& offsets = weave.page.physicalOffsets;
    const int32_t multiple = result.similarEnabled ? result.similarPeriod : 1;
    if (selected >= weave.ruleCount || offsets.count < 1 || offsets.count > 16 ||
        offsets.count != weave.page.colorCount || !offsets.data || multiple <= 0 ||
        weave.adjustmentParameters[0] <= 0)
      return IcmStatus::InvalidData;
    const auto& rule = weave.rules[selected];
    if (rule.pitch <= 0 || !avoids(&output, sizeof(output), &rule, sizeof(rule)))
      return IcmStatus::InvalidData;
    int16_t first = 0, last = 0;
    for (size_t index = 0; index < offsets.count; ++index) {
      const int16_t offset = negativeWord(offsets.data + index * 2);
      if (first > offset) first = offset;
      if (last < offset) last = offset;
    }
    const int32_t span = int32_t(last) - first;
    const int64_t nozzles = int64_t(weave.adjustmentParameters[0]) * multiple;
    const int64_t feed = int64_t(rule.pitch) * (nozzles - 1);
    const int64_t top = last + feed;
    int64_t height = top + 1 - first;
    if (span > std::numeric_limits<int16_t>::max() || !integer(nozzles) ||
        !integer(feed) || !integer(top) || !integer(top + 1) || !integer(height))
      return IcmStatus::InvalidData;
    if (result.variantFlags[0]) {
      const int64_t blank = int64_t(result.transformParameters[1]) + span;
      if (!integer(blank)) return IcmStatus::InvalidData;
      if (height <= blank) height = blank + 1;
    }
    if (height <= 0 || !integer(height)) return IcmStatus::InvalidData;
    result.variantScratchBytes = int32_t(height);
  }
  output = result;
  return IcmStatus::Okay;
}

IcmStatus prepareIcmDisPol(const PackedIcmModel& model, int16_t nozzle,
                          int32_t firstPass, int32_t secondPass,
                          IcmDisPolState& output) {
  const auto& heads = model.globalTables[5];
  if (nozzle < 0 || heads.bytes > 32767 ||
      !avoids(&output, sizeof(output), &model, sizeof(model)) ||
      !avoids(&output, sizeof(output), heads.data, heads.bytes) ||
      !avoids(&output, sizeof(output), model.globalTables[6].data, model.globalTables[6].bytes) ||
      !avoids(&output, sizeof(output), model.globalTables[7].data, model.globalTables[7].bytes))
    return IcmStatus::InvalidData;
  IcmDisPolState result;
  result.head = heads.bytes <= 1 ? 0 :
      int16_t(size_t(nozzle) < heads.bytes ? size_t(nozzle) : heads.bytes - 1);
  auto status = getIcmDisPolPosition(model, nozzle, firstPass, result.firstPosition);
  if (status != IcmStatus::Okay) return status;
  status = getIcmDisPolPosition(model, nozzle, secondPass, result.secondPosition);
  if (status != IcmStatus::Okay) return status;
  output = result;
  return IcmStatus::Okay;
}

IcmStatus updateIcmBuffering(const PackedIcmModel& model, IcmBufferingState& state) {
  if (state.height < 0 || model.variantScratchBytes < 0 ||
      state.jobKind > 4 || state.pageState < 1 || state.pageState > 4 ||
      !avoids(&state, sizeof(state), &model, sizeof(model)) ||
      (model.pol.enabled && state.cycle <= 0))
    return IcmStatus::InvalidData;
  int64_t end = state.end;
  if (model.pol.enabled) {
    if (!(state.pass % state.cycle) && (state.monoMode == 1 || state.monoMode == 3)) {
      end = int64_t(state.position) + model.variantScratchBytes;
      if (!integer(end)) return IcmStatus::InvalidData;
      if (state.monoMode == 1) end -= model.pol.parameters[2];
    }
  } else {
    const int64_t position = int64_t(state.position) + model.variantScratchBytes;
    if (!integer(position) ||
        !integer(int64_t(model.variantScratchBytes) + state.maximumNozzle))
      return IcmStatus::InvalidData;
    end = position + state.maximumNozzle;
  }
  if (!integer(end)) return IcmStatus::InvalidData;
  if (end > state.height && (state.jobKind != 3 || state.pageState == 1))
    end = state.height;
  state.end = int32_t(end);
  return IcmStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
