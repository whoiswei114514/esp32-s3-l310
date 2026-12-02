#include "vendor_icm_output.h"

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
bool integer(int64_t value) {
  return value >= std::numeric_limits<int32_t>::min() &&
         value <= std::numeric_limits<int32_t>::max();
}
bool validSource(const IcmRasterOutput& state, uint8_t plane) {
  if (!state.model || !state.buffer || !state.framing || !state.framing->model ||
      state.model->unitCount > 16 || state.model->planeCount > 16 ||
      state.jump.polMasks.count > 32767 || state.remap.units.count > 32767 ||
      state.sourceOffset < 0 || state.sourceBytes > uint32_t(INT32_MAX) ||
      !span(state.blank, state.blankBytes))
    return false;
  const auto& buffer = *state.buffer;
  RasterBufferSizing sizing;
  if (measureRasterBuffer(buffer.slots, buffer.pitch, buffer.planeCount, sizing) !=
          RasterBufferStatus::Okay ||
      !buffer.pageStarted || plane >= buffer.planeCount ||
      buffer.rowBytes > buffer.pitch || buffer.left < 0 ||
      uint32_t(buffer.left) > buffer.pitch - buffer.rowBytes ||
      buffer.right != int32_t(buffer.pitch - buffer.rowBytes - uint32_t(buffer.left)) ||
      buffer.maskCells < buffer.slots ||
      !span(buffer.masks, size_t(buffer.slots) * sizeof(uint16_t)) ||
      reinterpret_cast<uintptr_t>(buffer.masks) % alignof(uint16_t) ||
      uint32_t(state.sourceOffset) > buffer.pitch ||
      state.sourceBytes > buffer.pitch - uint32_t(state.sourceOffset))
    return false;
  const auto& storage = buffer.planes[plane];
  return storage.rasterBytes >= sizing.planeBytes &&
         span(storage.raster, sizing.planeBytes);
}
bool validSchedule(const WeaveSchedule& schedule, size_t nozzles, bool selection) {
  return nozzles <= schedule.capacity && schedule.capacity <= 32767 &&
      span(schedule.flags, schedule.capacity) &&
      (!selection || (span(schedule.polIndices, schedule.capacity * sizeof(int16_t)) &&
          span(schedule.rasterIndices, schedule.capacity * sizeof(int32_t)) &&
          !(reinterpret_cast<uintptr_t>(schedule.polIndices) % alignof(int16_t)) &&
          !(reinterpret_cast<uintptr_t>(schedule.rasterIndices) % alignof(int32_t))));
}
IcmStatus sourceRow(const IcmRasterOutput& state, const WeaveSchedule& schedule,
                    size_t nozzle, int16_t pitch, uint8_t plane, const uint8_t*& output) {
  const int64_t row = int64_t(schedule.position) + int64_t(nozzle) * pitch;
  if (!integer(row) || row < 0) return IcmStatus::InvalidData;
  return getRasterBufferRow(*state.buffer, int32_t(row), plane, output) ==
          RasterBufferStatus::Okay ? IcmStatus::Okay : IcmStatus::InvalidData;
}
bool avoidsSources(const IcmRasterOutput& state, const WeaveSchedule& schedule,
                    const void* target, size_t bytes) {
  if (!avoids(target, bytes, state.model, sizeof(*state.model)) ||
      !avoids(target, bytes, state.buffer, sizeof(*state.buffer)) ||
      !avoids(target, bytes, &schedule, sizeof(schedule)) ||
      !avoids(target, bytes, state.blank, state.blankBytes) ||
      !avoids(target, bytes, state.jump.polMasks.data, state.jump.polMasks.count * 2) ||
      !avoids(target, bytes, state.remap.units.data, state.remap.units.count * 2) ||
      !avoids(target, bytes, schedule.flags, schedule.capacity) ||
      !avoids(target, bytes, schedule.polIndices, schedule.capacity * 2) ||
      !avoids(target, bytes, schedule.rasterIndices, schedule.capacity * 4))
    return false;
  const auto& buffer = *state.buffer;
  if (!avoids(target, bytes, buffer.masks, size_t(buffer.slots) * 2)) return false;
  for (size_t plane = 0; plane < buffer.planeCount; ++plane) {
    const auto& storage = buffer.planes[plane];
    if (!avoids(target, bytes, storage.raster, size_t(buffer.slots) * buffer.pitch) ||
        !avoids(target, bytes, storage.leading, size_t(buffer.slots) * 4) ||
        !avoids(target, bytes, storage.trailing, size_t(buffer.slots) * 4))
      return false;
  }
  for (const auto& table : state.model->globalTables)
    if (!avoids(target, bytes, table.data, table.bytes)) return false;
  for (size_t unit = 0; unit < state.model->unitCount; ++unit) {
    const auto& source = state.model->units[unit];
    if (!avoids(target, bytes, source.positions.data, source.positions.count * 2) ||
        !avoids(target, bytes, source.pol.data, source.pol.bytes))
      return false;
  }
  const auto& esc = *state.framing;
  return avoids(target, bytes, esc.model, sizeof(*esc.model)) &&
      avoids(target, bytes, esc.model->commands.data, esc.model->commands.bytes) &&
      avoids(target, bytes, esc.model->additionalSources.data, esc.model->additionalSources.bytes) &&
      avoids(target, bytes, esc.model->additionalDestinations.data,
             esc.model->additionalDestinations.bytes);
}
IcmStatus prepare(const IcmRasterOutput& state, const WeaveSchedule& schedule,
                   size_t nozzle, uint8_t plane, IcmRasterDispatch& dispatch,
                   uint8_t* pattern, IcmRasterProgram& program) {
  auto status = selectIcmRasterDispatch(*state.model, state.jump, state.dis, state.remap,
                                       schedule, nozzle, plane, state.sourceOffset, dispatch);
  if (status != IcmStatus::Okay) return status;
  return prepareIcmRasterProgram(*state.model, state.jump, dispatch, pattern, 64, program);
}

}  // namespace

IcmStatus chooseIcmRasterCompression(const IcmRasterOutput& state,
                                    const WeaveSchedule& schedule,
                                    int16_t nozzles, int16_t nozzlePitch,
                                    uint8_t plane, bool& uncompressed) {
  if (nozzles < 0 || nozzlePitch <= 0 || !validSource(state, plane) ||
      !validSchedule(schedule, size_t(nozzles), false) ||
      uint64_t(uint16_t(nozzles)) * state.sourceBytes > uint32_t(INT32_MAX) ||
      uint32_t(state.sourceOffset) > state.blankBytes ||
      state.sourceBytes > state.blankBytes - uint32_t(state.sourceOffset) ||
      !avoidsSources(state, schedule, &uncompressed, sizeof(uncompressed)) ||
      !avoids(&uncompressed, sizeof(uncompressed), &state, sizeof(state)))
    return IcmStatus::InvalidData;
  const uint64_t raw = uint64_t(uint16_t(nozzles)) * state.sourceBytes;
  uint64_t total = 0;
  uint32_t blankSize = 0;
  const auto kind = state.framing->model->extraKind;
  const auto parameter = int8_t(kind < 128 ? int(kind) : int(kind) - 256);
  bool result = false;
  for (int32_t nozzle = 0; nozzle < nozzles; ++nozzle) {
    const uint8_t* row = nullptr;
    if (schedule.flags[nozzle]) {
      const auto status = sourceRow(state, schedule, size_t(nozzle), nozzlePitch, plane, row);
      if (status != IcmStatus::Okay) return status;
    }
    uint32_t encoded = blankSize;
    if (row || !blankSize) {
      const auto* input = row ? row + state.sourceOffset : state.blank + state.sourceOffset;
      if (measureEscRle(input, state.sourceBytes, parameter, encoded) != EscStatus::Okay)
        return IcmStatus::InvalidData;
      if (!row) blankSize = encoded;
    }
    total += encoded;
    if (total > raw) {
      result = true;
      break;
    }
  }
  uncompressed = result;
  return IcmStatus::Okay;
}

uint32_t outputIcmRasterCommand(IcmRasterOutput& state, const WeaveSchedule& schedule,
                                const IcmRasterCommand& command,
                                EscRasterDescriptor& descriptor, IcmColorCursor& colors) {
  if (!validSource(state, command.plane) || !state.raster ||
      !span(state.raster, state.rasterBytes) || state.model->unitCount > 16 ||
      state.nozzleStep <= 0 || command.nozzlePitch <= 0 ||
      command.begin < 0 || command.end < command.begin ||
      !validSchedule(schedule, size_t(command.end), true) ||
      colors.index > colors.count || !span(colors.colors, colors.count) ||
      descriptor.length < 0 || descriptor.rows < 0 ||
      descriptor.length > 32767 || descriptor.rows > 32767)
    return uint32_t(IcmStatus::InvalidData);
  IcmJumpSizing sizing;
  const auto jumpStatus = measureIcmJump(state.jump, sizing);
  if (jumpStatus != IcmStatus::Okay) return uint32_t(jumpStatus);
  EscFraming validated;
  const auto framingStatus = initializeEscFraming(*state.framing->model, state.framing->depth,
      state.framing->maximumInputBytes, state.framing->write, state.framing->context,
      state.framing->scratch, state.framing->scratchBytes,
      state.framing->cached, state.framing->cachedBytes, validated);
  if (framingStatus != EscStatus::Okay) return uint32_t(framingStatus);
  const size_t consumed = state.model->extra.enabled ? state.model->extra.values.bytes : 1;
  if (consumed > 32767 || consumed > colors.count - colors.index)
    return uint32_t(IcmStatus::InvalidData);
  if (consumed && state.model->correction.enabled &&
      colors.colors[colors.index] == state.model->correction.channels[0])
    return uint32_t(IcmStatus::Unsupported);
  const uint64_t groups = (uint64_t(state.sourceBytes) + state.jump.repeat - 1) /
                         state.jump.repeat;
  if (groups * state.jump.repeat >
          state.buffer->pitch - uint32_t(state.sourceOffset) ||
      groups + 1 > state.rasterBytes ||
      uint32_t(descriptor.length) > state.rasterBytes ||
      uint32_t(descriptor.length) > state.blankBytes ||
      uint32_t(descriptor.length) > state.framing->maximumInputBytes)
    return uint32_t(IcmStatus::OutputTooSmall);
  const void* mutableObjects[] = {&state, state.framing, &descriptor, &colors,
                                  state.raster, state.framing->scratch, state.framing->cached};
  const size_t mutableBytes[] = {sizeof(state), sizeof(*state.framing), sizeof(descriptor),
                                 sizeof(colors), state.rasterBytes,
                                 state.framing->scratchBytes, state.framing->cachedBytes};
  for (size_t first = 0; first < 7; ++first) {
    if (!avoidsSources(state, schedule, mutableObjects[first], mutableBytes[first]) ||
        !avoids(mutableObjects[first], mutableBytes[first], &command, sizeof(command)) ||
        !avoids(mutableObjects[first], mutableBytes[first], colors.colors, colors.count))
      return uint32_t(IcmStatus::InvalidData);
    for (size_t second = 0; second < first; ++second)
      if (!avoids(mutableObjects[first], mutableBytes[first],
                  mutableObjects[second], mutableBytes[second]))
        return uint32_t(IcmStatus::InvalidData);
  }
  // Preflight every active nozzle before emitting a possibly irreversible header.
  IcmRasterDispatch selection = state.dispatch;
  for (int32_t nozzle = command.begin; nozzle < command.end; nozzle += state.nozzleStep) {
    if (!schedule.flags[nozzle] || nozzle < command.clipBegin || nozzle >= command.clipEnd)
      continue;
    const uint8_t* row = nullptr;
    auto status = sourceRow(state, schedule, size_t(nozzle), command.nozzlePitch, command.plane, row);
    if (status != IcmStatus::Okay) return uint32_t(status);
    if (!row) continue;
    uint8_t pattern[64];
    IcmRasterProgram program;
    status = prepare(state, schedule, size_t(nozzle), command.plane, selection, pattern, program);
    if (status != IcmStatus::Okay) return uint32_t(status);
  }
  for (size_t color = 0; color < consumed; ++color) {
    const uint8_t current = colors.colors[colors.index + color];
    if (current == 255) continue;
    auto status = sendEscHorizontal(*state.framing, command.horizontal);
    if (status != EscStatus::Okay) return uint32_t(status);
    descriptor.color = current;
    status = sendEscRasterHeader(*state.framing, descriptor, state.blank, state.blankBytes);
    if (status != EscStatus::Okay) return uint32_t(status);
    for (int32_t nozzle = command.begin; nozzle < command.end; nozzle += state.nozzleStep) {
      const uint8_t* row = nullptr;
      if (schedule.flags[nozzle] && nozzle >= command.clipBegin && nozzle < command.clipEnd) {
        const auto query = sourceRow(state, schedule, size_t(nozzle),
                                     command.nozzlePitch, command.plane, row);
        if (query != IcmStatus::Okay) return uint32_t(query);
      }
      if (row) {
        IcmRasterProgram program;
        const auto prepared = prepare(state, schedule, size_t(nozzle), command.plane,
                                      state.dispatch, state.pattern, program);
        if (prepared != IcmStatus::Okay) return uint32_t(prepared);
        uint32_t written = 0;
        const auto rendered = renderIcmRaster(program, row + state.sourceOffset,
            state.buffer->pitch - uint32_t(state.sourceOffset), state.sourceBytes,
            state.raster, state.rasterBytes, written);
        if (rendered != IcmStatus::Okay) return uint32_t(rendered);
        status = sendEscRasterData(*state.framing, state.raster, state.rasterBytes, false);
      } else {
        status = sendEscRasterData(*state.framing, state.blank, state.blankBytes, true);
      }
      if (status != EscStatus::Okay) return uint32_t(status);
    }
    status = sendEscCarriageReturn(*state.framing);
    if (status != EscStatus::Okay) return uint32_t(status);
  }
  colors.index += consumed;
  return 0;
}

}  // namespace vendor
}  // namespace l310
