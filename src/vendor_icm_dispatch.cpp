#include "vendor_icm_dispatch.h"

#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

bool span(const void* pointer, size_t bytes) {
  return (!bytes || pointer) &&
      bytes <= std::numeric_limits<uintptr_t>::max() - reinterpret_cast<uintptr_t>(pointer);
}
bool avoids(const void* first, size_t firstBytes, const void* second, size_t secondBytes) {
  if (!span(first, firstBytes) || !span(second, secondBytes)) return false;
  if (!firstBytes || !secondBytes) return true;
  const auto a = reinterpret_cast<uintptr_t>(first), b = reinterpret_cast<uintptr_t>(second);
  return a >= b + secondBytes || b >= a + firstBytes;
}
int16_t word(const WeaveWords& source, size_t index) {
  const uint16_t value = uint16_t(source.data[index * 2]) |
      uint16_t(uint16_t(source.data[index * 2 + 1]) << 8);
  return value < 0x8000 ? int16_t(value) : int16_t(int32_t(value) - 65536);
}

}  // namespace

IcmStatus selectIcmRasterDispatch(const PackedIcmModel& model, const IcmJump& jump,
                                  const IcmDisPolState& dis, const IcmUnitRemap& remap,
                                  const WeaveSchedule& schedule, size_t nozzle,
                                  uint8_t plane, int32_t sourceOffset,
                                  IcmRasterDispatch& state) {
  IcmJumpSizing sizing;
  if (measureIcmJump(jump, sizing) != IcmStatus::Okay || model.unitCount > 16 ||
      model.planeCount > 16 ||
      schedule.capacity > 32767 || nozzle >= schedule.capacity ||
      !span(schedule.flags, schedule.capacity) ||
      !span(schedule.polIndices, schedule.capacity * 2) ||
      !span(schedule.rasterIndices, schedule.capacity * 4) ||
      reinterpret_cast<uintptr_t>(schedule.polIndices) % alignof(int16_t) ||
      reinterpret_cast<uintptr_t>(schedule.rasterIndices) % alignof(int32_t) ||
      schedule.horizontal < 1 || schedule.horizontal > jump.columns || sourceOffset < 0 ||
      !avoids(&state, sizeof(state), &model, sizeof(model)) ||
      !avoids(&state, sizeof(state), &jump, sizeof(jump)) ||
      !avoids(&state, sizeof(state), &dis, sizeof(dis)) ||
      !avoids(&state, sizeof(state), &remap, sizeof(remap)) ||
      !avoids(&state, sizeof(state), &schedule, sizeof(schedule)) ||
      !avoids(&state, sizeof(state), schedule.flags, schedule.capacity) ||
      !avoids(&state, sizeof(state), schedule.polIndices, schedule.capacity * 2) ||
      !avoids(&state, sizeof(state), schedule.rasterIndices, schedule.capacity * 4) ||
      !avoids(&state, sizeof(state), jump.polMasks.data, jump.polMasks.count * 2))
    return IcmStatus::InvalidData;
  int16_t unitIndex = schedule.polIndices[nozzle];
  if (model.planeCount > 0 && unitIndex >= 0) {
    if (!remap.planes || remap.planes > 32767 || remap.units.count > 32767 ||
        !span(remap.units.data, remap.units.count * 2) ||
        !avoids(&state, sizeof(state), remap.units.data, remap.units.count * 2))
      return IcmStatus::InvalidData;
    const size_t cell = size_t(unitIndex) * remap.planes + plane % remap.planes;
    if (cell >= remap.units.count) return IcmStatus::InvalidData;
    unitIndex = word(remap.units, cell);
  }
  const uint8_t flag = schedule.flags[nozzle] & 0x7fu;
  uint16_t flags = 0;
  if (flag != 1 && unitIndex >= 0) {
    if (unitIndex >= model.unitCount) return IcmStatus::InvalidData;
    flags = model.units[unitIndex].flags;
  }
  const uint16_t patternFlags = flags & 0x18fu;
  uint8_t slot = 0, family = 0;
  switch (flag) {
    case 2:
      if (patternFlags) { slot = 2; family = 1; }
      else if (flags & 0x10u) { slot = 1; family = schedule.direction ? 2 : 1; }
      else if (flags & 0x20u) { slot = 1; family = 1; }
      break;
    case 3:
      if (patternFlags) { slot = 2; family = 2; }
      else if (flags & 0x10u) { slot = 1; family = schedule.direction ? 2 : 1; }
      else if (flags & 0x20u) { slot = 1; family = 2; }
      break;
    case 5: slot = 1; family = schedule.horizontal == schedule.mask ? 1 : 2; break;
    case 6: slot = flags & 0x0fu ? 2 : 1; family = 1; break;
    case 7: slot = flags & 0x0fu ? 2 : 1; family = 2; break;
    default: break;
  }
  IcmRasterDispatch result = state;
  result.functionSlot = slot;
  result.family = slot == 1 ? IcmJumpFamily(family) : IcmJumpFamily::Normal;
  result.column = uint8_t(schedule.horizontal - 1);
  result.patternUpdated = patternFlags != 0;
  if (patternFlags) {
    const auto& unit = model.units[unitIndex];
    const int32_t phase = schedule.rasterIndices[nozzle];
    if (unit.period <= 0 || phase < 0 || dis.head < 0)
      return IcmStatus::InvalidData;
    const bool complement = family != 1;
    const int32_t rotation = flags & 0x8000u ?
        (complement ? dis.secondPosition : dis.firstPosition) : 0;
    result.patternUnit = unitIndex;
    result.patternPhase = uint32_t(phase % unit.period);
    result.patternHead = flags & 3u ? uint16_t(dis.head) : 0;
    result.complement = complement;
    const int64_t position = int64_t(rotation) + sourceOffset / jump.repeat;
    if (position < std::numeric_limits<int32_t>::min() ||
        position > std::numeric_limits<int32_t>::max())
      return IcmStatus::InvalidData;
    result.patternPosition = int16_t(position % 64);
  }
  state = result;
  return IcmStatus::Okay;
}

IcmStatus prepareIcmRasterProgram(const PackedIcmModel& model, const IcmJump& jump,
                                  const IcmRasterDispatch& selection,
                                  uint8_t* pattern, size_t patternBytes,
                                  IcmRasterProgram& output) {
  if (selection.functionSlot > 2 ||
      (selection.functionSlot != 1 && selection.family != IcmJumpFamily::Normal) ||
      (selection.functionSlot == 1 && selection.family == IcmJumpFamily::Normal) ||
      (selection.functionSlot == 2 &&
      (selection.patternUnit < 0 || selection.patternUnit >= model.unitCount ||
       selection.patternPosition < 0 || selection.patternPosition > 63)) ||
      !avoids(&output, sizeof(output), &model, sizeof(model)) ||
      !avoids(&output, sizeof(output), &jump, sizeof(jump)) ||
      !avoids(&output, sizeof(output), &selection, sizeof(selection)) ||
      !avoids(&output, sizeof(output), jump.polMasks.data, jump.polMasks.count * 2))
    return IcmStatus::InvalidData;
  IcmJumpColumn column;
  const auto status = prepareIcmJumpColumn(jump, selection.column, selection.family, 0, column);
  if (status != IcmStatus::Okay) return status;
  IcmRasterProgram result;
  result.jump = jump;
  result.column = selection.column;
  result.family = selection.family;
  uint8_t generated[64];
  if (selection.functionSlot == 2) {
    if (!pattern) return IcmStatus::InvalidData;
    if (patternBytes < sizeof(generated)) return IcmStatus::OutputTooSmall;
    if (!avoids(pattern, sizeof(generated), &output, sizeof(output)) ||
        !avoids(pattern, sizeof(generated), &model, sizeof(model)) ||
        !avoids(pattern, sizeof(generated), &jump, sizeof(jump)) ||
        !avoids(pattern, sizeof(generated), &selection, sizeof(selection)) ||
        !avoids(pattern, sizeof(generated), jump.polMasks.data, jump.polMasks.count * 2))
      return IcmStatus::InvalidData;
    // Generate into temporary storage so invalid later inputs cannot mutate output.
    const auto patternStatus = generateIcmPolPattern(model, uint8_t(selection.patternUnit),
        selection.patternPhase, selection.patternHead, selection.complement,
        generated, sizeof(generated));
    if (patternStatus != IcmStatus::Okay) return patternStatus;
    const auto& unit = model.units[selection.patternUnit];
    const ModelResourceBytes tables[] = {model.globalTables[0], model.globalTables[3],
                                        model.globalTables[4], model.globalTables[5]};
    if (!avoids(pattern, sizeof(generated), unit.positions.data, unit.positions.count * 2) ||
        !avoids(&output, sizeof(output), unit.positions.data, unit.positions.count * 2))
      return IcmStatus::InvalidData;
    for (const auto& table : tables)
      if (!avoids(pattern, sizeof(generated), table.data, table.bytes) ||
          !avoids(&output, sizeof(output), table.data, table.bytes))
        return IcmStatus::InvalidData;
    result.mask = IcmRasterMask::DisPol;
    result.first.data = pattern;
    result.first.bytes = sizeof(generated);
    result.firstPhase = uint8_t(selection.patternPosition);
    std::memcpy(pattern, generated, sizeof(generated));
  }
  output = result;
  return IcmStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
