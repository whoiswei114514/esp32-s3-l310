#include "vendor_icm_raster.h"

#include <initializer_list>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

bool integer(int64_t value) {
  return value >= std::numeric_limits<int32_t>::min() &&
         value <= std::numeric_limits<int32_t>::max();
}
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
int16_t word(const uint8_t* data) {
  const uint16_t value = uint16_t(uint16_t(data[0]) | uint16_t(uint16_t(data[1]) << 8));
  return int16_t(value < 32768 ? int(value) : int(value) - 65536);
}

bool avoidsSources(const IcmNormalRaster& state, const IcmNormalHooks& hooks,
                   const void* target, size_t bytes) {
  const auto& output = state.output;
  const auto& model = *output.model;
  const auto& buffer = *output.buffer;
  const auto& framing = *output.framing;
  if (!avoids(target, bytes, &hooks, sizeof(hooks)) ||
      !avoids(target, bytes, output.model, sizeof(model)) ||
      !avoids(target, bytes, output.buffer, sizeof(buffer)) ||
      !avoids(target, bytes, output.blank, output.blankBytes) ||
      !avoids(target, bytes, state.colors, state.colorBytes) ||
      !avoids(target, bytes, state.pol.colors, state.pol.colorBytes) ||
      !avoids(target, bytes, model.pol.first.data, model.pol.first.bytes) ||
      !avoids(target, bytes, model.pol.second.data, model.pol.second.bytes) ||
      !avoids(target, bytes, model.similarMasks.data, model.similarMasks.bytes) ||
      !avoids(target, bytes, model.alternate.data, model.alternate.count * 2) ||
      !avoids(target, bytes, output.jump.polMasks.data, output.jump.polMasks.count * 2) ||
      !avoids(target, bytes, output.remap.units.data, output.remap.units.count * 2) ||
      !avoids(target, bytes, buffer.masks, size_t(buffer.slots) * 2) ||
      !avoids(target, bytes, framing.model, sizeof(*framing.model)) ||
      !avoids(target, bytes, framing.model->commands.data, framing.model->commands.bytes) ||
      !avoids(target, bytes, framing.model->additionalSources.data,
              framing.model->additionalSources.bytes) ||
      !avoids(target, bytes, framing.model->additionalDestinations.data,
              framing.model->additionalDestinations.bytes))
    return false;
  for (const auto& table : model.globalTables)
    if (!avoids(target, bytes, table.data, table.bytes)) return false;
  for (size_t unit = 0; unit < model.unitCount; ++unit)
    if (!avoids(target, bytes, model.units[unit].positions.data,
                model.units[unit].positions.count * 2) ||
        !avoids(target, bytes, model.units[unit].pol.data, model.units[unit].pol.bytes))
      return false;
  for (const auto& source : {model.extra.values, model.paletteSources, model.paletteDestinations})
    if (!avoids(target, bytes, source.data, source.bytes)) return false;
  if (!avoids(target, bytes, model.expansionKeys.data, model.expansionKeys.count * 2) ||
      !avoids(target, bytes, model.expansionData.data, model.expansionData.count * 2))
    return false;
  for (size_t plane = 0; plane < buffer.planeCount; ++plane) {
    const auto& storage = buffer.planes[plane];
    if (!avoids(target, bytes, storage.raster, size_t(buffer.slots) * buffer.pitch) ||
        !avoids(target, bytes, storage.leading, size_t(buffer.slots) * 4) ||
        !avoids(target, bytes, storage.trailing, size_t(buffer.slots) * 4))
      return false;
  }
  return true;
}

uint32_t configuration(const IcmNormalRaster& state, const IcmNormalHooks& hooks,
                       bool iteration) {
  const auto& output = state.output;
  if (!output.model || !output.buffer || !output.framing || !output.framing->model ||
      !hooks.schedule ||
      state.channels < 1 || state.channels > 16 ||
      state.channels != output.buffer->planeCount ||
      state.horizontal.alignment <= 0 || state.horizontal.pitch <= 0 ||
      uint32_t(state.horizontal.pitch) != output.buffer->pitch ||
      state.horizontal.repeat != output.jump.repeat || output.nozzleStep <= 0 ||
      output.model->unitCount > 16 || output.model->planeCount > 16 ||
      output.remap.units.count > 32767 ||
      !span(state.colors, state.colorBytes))
    return uint32_t(IcmStatus::InvalidData);
  const auto& model = *output.model;
  if (state.specialColors || model.mask.enabled || model.pageFlags[1])
    return uint32_t(IcmStatus::Unsupported);
  if ((!model.pol.enabled && !model.similarEnabled && output.nozzleStep != 1) ||
      (model.similarEnabled && model.similarPeriod <= 0))
    return uint32_t(IcmStatus::InvalidData);
  const size_t repeated = model.similarEnabled && !model.pol.enabled ?
                          size_t(model.similarPeriod) : 1;
  const size_t stride = repeated * (model.extra.enabled ? model.extra.values.bytes : 1) +
      (!model.extra.enabled && model.correction.enabled ? 1 : 0);
  if (!stride || stride > 32767 || stride != state.colorStride ||
      uint64_t(state.channels) * stride > state.colorBytes)
    return uint32_t(IcmStatus::InvalidData);
  IcmJumpSizing jump;
  const auto measured = measureIcmJump(output.jump, jump);
  if (measured != IcmStatus::Okay) return uint32_t(measured);
  if (model.resolution[2] != output.jump.depth) return uint32_t(IcmStatus::InvalidData);
  const auto& buffer = *output.buffer;
  RasterBufferSizing sizing;
  if (measureRasterBuffer(buffer.slots, buffer.pitch, buffer.planeCount, sizing) !=
          RasterBufferStatus::Okay ||
      !buffer.pageStarted || buffer.rowBytes > buffer.pitch || buffer.left < 0 ||
      uint32_t(buffer.left) > buffer.pitch - buffer.rowBytes ||
      buffer.right != int32_t(buffer.pitch - buffer.rowBytes - uint32_t(buffer.left)) ||
      buffer.maskCells < buffer.slots || !span(buffer.masks, size_t(buffer.slots) * 2) ||
      reinterpret_cast<uintptr_t>(buffer.masks) % alignof(uint16_t))
    return uint32_t(IcmStatus::InvalidData);
  for (size_t plane = 0; plane < buffer.planeCount; ++plane) {
    const auto& storage = buffer.planes[plane];
    if (storage.rasterBytes < sizing.planeBytes || storage.boundCells < buffer.slots ||
        !span(storage.raster, sizing.planeBytes) ||
        !span(storage.leading, size_t(buffer.slots) * 4) ||
        !span(storage.trailing, size_t(buffer.slots) * 4) ||
        reinterpret_cast<uintptr_t>(storage.leading) % alignof(int32_t) ||
        reinterpret_cast<uintptr_t>(storage.trailing) % alignof(int32_t))
      return uint32_t(IcmStatus::InvalidData);
  }
  const uint64_t maximum = (uint64_t(buffer.pitch) / output.jump.repeat + 2) & ~uint64_t(1);
  if (output.rasterBytes < maximum || output.blankBytes < maximum * output.jump.repeat ||
      output.framing->maximumInputBytes < maximum || !span(output.raster, output.rasterBytes))
    return uint32_t(IcmStatus::OutputTooSmall);
  EscFraming validated;
  const auto framed = initializeEscFraming(*output.framing->model, output.framing->depth,
      output.framing->maximumInputBytes, output.framing->write, output.framing->context,
      output.framing->scratch, output.framing->scratchBytes,
      output.framing->cached, output.framing->cachedBytes, validated);
  if (framed != EscStatus::Okay) return uint32_t(framed);
  const void* targets[] = {&state, output.framing, output.raster,
                           output.framing->scratch, output.framing->cached};
  const size_t lengths[] = {sizeof(state), sizeof(*output.framing), output.rasterBytes,
                            output.framing->scratchBytes, output.framing->cachedBytes};
  for (size_t first = 0; first < 5; ++first) {
    if (!avoidsSources(state, hooks, targets[first], lengths[first]))
      return uint32_t(IcmStatus::InvalidData);
    for (size_t second = 0; second < first; ++second)
      if (!avoids(targets[first], lengths[first], targets[second], lengths[second]))
        return uint32_t(IcmStatus::InvalidData);
  }
  if (model.expansionEnabled) {
    if (state.expansionRow < 0 || state.expansionRow >= model.expansionRows ||
        state.expansionPass < 0 || model.expansionKeys.count != size_t(model.expansionRows) ||
        !span(model.expansionKeys.data, model.expansionKeys.count * 2))
      return uint32_t(IcmStatus::InvalidData);
    for (size_t index = 0; index < model.expansionKeys.count; ++index)
      if (word(model.expansionKeys.data + index * 2) <= 0)
        return uint32_t(IcmStatus::InvalidData);
  }
  if (model.pol.enabled) {
    const auto& pol = state.pol;
    if (!hooks.runtime || !hooks.change || !hooks.clip || !hooks.option ||
        state.page.cycle <= 0 || state.page.monoMode < 1 || state.page.monoMode > 4 ||
        model.pol.mode <= 0 || pol.channel < 0 || pol.channel >= state.channels ||
        pol.monoRun <= 0 || pol.changeKind > 2 || pol.nextSearch < 0 ||
        pol.headMovement == INT32_MIN ||
        !span(pol.colors, pol.colorBytes) ||
        pol.colorBytes < size_t(model.similarEnabled ? model.similarPeriod :
            model.pol.kind & 4 ? model.pol.second.bytes : 1) ||
        ((model.pol.kind & 4) && (!model.pol.second.bytes ||
            model.pol.second.bytes > 32767 || pol.bandRows <= 0)) ||
        !integer(int64_t(model.transformParameters[1]) - model.transformParameters[0] + 1) ||
        model.transformParameters[1] < model.transformParameters[0])
      return uint32_t(IcmStatus::InvalidData);
  }
  if (!iteration) return 0;
  if (!hooks.next || state.page.height < 0 || state.declaredHeight <= 0 ||
      state.bufferedRows < 0 || state.acceptedRows < 0 || state.nextInputRow < 0 ||
      state.page.pass < 0 || state.page.pageState < 1 || state.page.pageState > 4 ||
      state.page.jobKind > 4 || !integer(int64_t(state.page.height) + model.variantValues[0]))
    return uint32_t(IcmStatus::InvalidData);
  if (state.page.jobKind == 3 &&
      (!hooks.change || !hooks.runtime ||
       int64_t(state.declaredHeight) - model.variantValues[0] - model.variantValues[1] <= 0 ||
       !integer(int64_t(state.declaredHeight) - model.variantValues[0] - model.variantValues[1]) ||
       model.variantValues[0] < 0 || model.variantValues[1] < 0))
    return uint32_t(IcmStatus::InvalidData);
  if (model.pol.enabled && state.blankSkipping && state.page.monoMode == 3 &&
      !state.blank.position && int64_t(state.page.position) + model.pol.parameters[0] < 0)
    return uint32_t(IcmStatus::Unsupported);
  if ((state.blankSkipping && (!hooks.runtime || !hooks.change || !hooks.option ||
          !hooks.clip || model.resolution[3] <= 0)) ||
      (state.autoBottom && (!hooks.autoBottomRange || !hooks.change || !hooks.runtime)) ||
      (state.heightChanged && (!hooks.change || !hooks.runtime)) || state.alternatePass < 0)
    return uint32_t(IcmStatus::InvalidData);
  if (model.alternateEnabled &&
      (!hooks.runtime || model.alternateKind <= 0 || model.resolution[1] <= 0 ||
          !model.alternate.count || model.alternate.count > 32767 ||
          !span(model.alternate.data, model.alternate.count * 2)))
    return uint32_t(IcmStatus::InvalidData);
  return 0;
}

uint32_t bounds(const RasterBuffer& buffer, const IcmChannelSchedule& channel,
                uint8_t plane, bool& present, int32_t& leading, int32_t& trailing) {
  const auto& schedule = channel.schedule;
  if (channel.nozzles < 0 || channel.pitch <= 0 ||
      size_t(channel.nozzles) > schedule.capacity || schedule.capacity > 32767 ||
      !span(schedule.flags, schedule.capacity))
    return uint32_t(IcmStatus::InvalidData);
  bool found = false;
  int32_t first = int32_t(buffer.pitch), last = first;
  for (int32_t nozzle = 0; nozzle < channel.nozzles; ++nozzle) {
    if (!schedule.flags[nozzle]) continue;
    const int64_t row = int64_t(schedule.position) + int64_t(nozzle) * channel.pitch;
    if (!integer(row) || row < 0) return uint32_t(IcmStatus::InvalidData);
    bool defined = false;
    int32_t left = 0, right = 0;
    if (getRasterBufferSpaces(buffer, int32_t(row), plane, defined, left, right) !=
        RasterBufferStatus::Okay)
      return uint32_t(IcmStatus::InvalidData);
    if (!defined) continue;
    found = true;
    if (left < first) first = left;
    if (right < last) last = right;
  }
  present = found;
  leading = first;
  trailing = last;
  return 0;
}

uint32_t rejectInput(IcmNormalRaster& state, uint32_t status) {
  state.page.pageState = 3;
  return status;
}

uint32_t runtime(const IcmNormalRaster& state, const IcmNormalHooks& hooks,
                 IcmWeaveRuntime& output) {
  if (!hooks.runtime) {
    output.maximumNozzle = state.page.maximumNozzle;
    return 0;
  }
  const uint32_t status = hooks.runtime(hooks.context, output);
  if (status) return status;
  if (output.currentIndex < 0 || output.currentIndex >= state.channels || output.pitch <= 0)
    return uint32_t(IcmStatus::InvalidData);
  return 0;
}

uint32_t updateBuffering(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  IcmWeaveRuntime current;
  const uint32_t status = runtime(state, hooks, current);
  if (status) return status;
  state.page.maximumNozzle = current.maximumNozzle;
  return uint32_t(updateIcmBuffering(*state.output.model, state.page));
}

uint32_t advance(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  if (state.page.pass == INT32_MAX) return uint32_t(IcmStatus::InvalidData);
  const uint32_t status = hooks.next(hooks.context, state.page.position, state.terminal);
  if (!status) ++state.page.pass;
  return status;
}

uint32_t change(IcmNormalRaster& state, const IcmNormalHooks& hooks,
                uint32_t kind, int32_t position) {
  const uint32_t status = hooks.change(hooks.context, kind, position, state.page.position);
  if (status) return status;
  state.page.pass = 0;
  return updateBuffering(state, hooks);
}

uint32_t search(const IcmNormalRaster& state, RasterSearch kind, int32_t start,
                int32_t count, int32_t segment, int32_t pitch, int32_t& output) {
  return uint32_t(searchRasterBuffer(*state.output.buffer, kind, start, count,
                                    segment, pitch, output));
}

uint32_t preparePass(IcmNormalRaster& state, const IcmChannelSchedule& channel,
                     uint8_t plane, int16_t indexNozzle, int32_t leading, int32_t trailing,
                     EscRasterDescriptor& descriptor, int32_t& horizontal) {
  auto& output = state.output;
  const auto positioned = calculateIcmHorizontal(*output.model, state.expansionRow,
      int32_t(channel.schedule.horizontal) - 1, leading, trailing,
      state.horizontal, horizontal);
  if (positioned != IcmStatus::Okay) return uint32_t(positioned);
  output.sourceOffset = state.horizontal.sourceOffset;
  output.sourceBytes = uint32_t(state.horizontal.sourceBytes);
  const int64_t length = int64_t(output.sourceBytes / output.jump.repeat) +
                         (output.jump.fraction != 0);
  if (length < 0 || length > 32767 || size_t(length) > output.rasterBytes ||
      ((length & 1) && size_t(length) == output.rasterBytes))
    return uint32_t(IcmStatus::OutputTooSmall);
  descriptor.length = int32_t(length);
  descriptor.compression = 1;
  if (descriptor.length & 1) output.raster[descriptor.length++] = 0;
  if (output.model->expansionColumns < 2) {
    bool uncompressed = false;
    const auto chosen = chooseIcmRasterCompression(output, channel.schedule,
        channel.nozzles, channel.pitch, plane, uncompressed);
    if (chosen != IcmStatus::Okay) return uint32_t(chosen);
    descriptor.compression = uint8_t(!uncompressed);
  }
  return uint32_t(prepareIcmDisPol(*output.model, indexNozzle,
      channel.schedule.index, channel.schedule.secondaryIndex, output.dis));
}

uint32_t changeColorMono(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  const auto& model = *state.output.model;
  auto& pol = state.pol;
  uint32_t kind = pol.changeKind;
  int16_t cycle = state.page.cycle;
  uint32_t mode = state.page.monoMode;
  int64_t position = pol.foundPosition;
  if (!kind || kind == 2) {
    int64_t top = 0;
    if (model.pol.kind & 1) {
      if (pol.delayedColor ||
          int64_t(pol.foundPosition) <= int64_t(model.pol.parameters[0]) + state.page.position) {
        pol.delayedColor = false;
        const int64_t bottom = int64_t(model.transformParameters[0]) + state.page.height -
            model.transformParameters[1] + pol.headMovement - 1;
        if (position > bottom) position = bottom;
      } else {
        kind = 1;
        pol.delayedColor = true;
        position = int64_t(pol.foundPosition) - model.pol.parameters[1] +
                   model.pol.parameters[0];
      }
      top = int64_t(pol.lastPosition) + model.pol.parameters[1];
    } else {
      const int32_t segment = model.transformParameters[1] - model.transformParameters[0] + 1;
      const int64_t delta = int64_t(pol.foundPosition) - state.page.position -
                            model.pol.parameters[0];
      if (!integer(delta)) return uint32_t(IcmStatus::InvalidData);
      const int64_t next = int64_t(model.transformParameters[0]) + pol.lastPosition +
                           pol.headMovement + pol.bandTail;
      if (int32_t(delta) / segment <= 0) {
        position = next;
      } else {
        kind = 1;
        position = int64_t(pol.foundPosition) - model.pol.parameters[1] +
                   model.pol.parameters[0] - 1;
        if (!integer(next)) return uint32_t(IcmStatus::InvalidData);
        pol.foundPosition = int32_t(next);
      }
      top = int64_t(state.page.position) + model.pol.parameters[0];
    }
    if (!integer(top) || !integer(position)) return uint32_t(IcmStatus::InvalidData);
    if (kind != 1) {
      mode = 1;
      cycle = model.resolution[3];
      if (model.pol.kind & 2) {
        const auto sent = sendEscColorSelection(*state.output.framing, 2);
        if (sent != EscStatus::Okay) return uint32_t(sent);
      }
      const int64_t vertical = int64_t(state.output.framing->currentVertical) + pol.headMovement;
      if (!integer(vertical)) return uint32_t(IcmStatus::InvalidData);
      changeEscHeadPosition(*state.output.framing, pol.headMovement);
      pol.changePosition = INT32_MAX;
      state.output.nozzleStep = 1;
    }
    hooks.clip(hooks.context, int32_t(top), state.page.height);
  } else {
    cycle = model.pol.mode;
    mode = 3;
    if (model.pol.kind & 2) {
      const auto sent = sendEscColorSelection(*state.output.framing, 1);
      if (sent != EscStatus::Okay) return uint32_t(sent);
    }
    const int64_t vertical = int64_t(state.output.framing->currentVertical) - pol.headMovement;
    if (!integer(vertical)) return uint32_t(IcmStatus::InvalidData);
    changeEscHeadPosition(*state.output.framing, -pol.headMovement);
    pol.changePosition = INT32_MAX;
    if (model.similarEnabled) state.output.nozzleStep = model.similarPeriod;
  }
  if (!integer(position)) return uint32_t(IcmStatus::InvalidData);
  const uint32_t status = change(state, hooks, kind, int32_t(position));
  if (status) return status;
  state.page.monoMode = mode;
  state.page.cycle = cycle;
  return 0;
}

uint32_t findMono(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  const auto& model = *state.output.model;
  IcmWeaveRuntime current;
  uint32_t status = runtime(state, hooks, current);
  if (status) return status;
  int32_t first = state.page.position > 0 ? state.page.position : 0;
  if (first < state.pol.nextSearch) first = state.pol.nextSearch;
  const int32_t count = state.acceptedRows - first;
  const int32_t segment = model.transformParameters[1] - model.transformParameters[0] + 1;
  int32_t found = -1;
  status = search(state, model.pol.kind & 1 ? RasterSearch::MonoHorizontal :
                  RasterSearch::MonoVertical, first, count, segment, current.pitch, found);
  if (status || found < 0) return status;
  const int64_t at = int64_t(found) + model.pol.parameters[2] + model.transformParameters[0];
  const int64_t next = int64_t(found) + state.pol.monoRun;
  if (!integer(at) || !integer(next)) return uint32_t(IcmStatus::InvalidData);
  state.pol.changeKind = 1;
  state.pol.foundPosition = found;
  state.pol.changePosition = int32_t(at);
  state.pol.nextSearch = int32_t(next);
  state.page.monoMode = 2;
  hooks.clip(hooks.context, -1, found);
  if (!found && (model.pol.kind & 5) == 4) hooks.option(hooks.context, 4, true);
  return 0;
}

uint32_t findColor(IcmNormalRaster& state, const IcmNormalHooks& hooks, bool& changed) {
  const auto& model = *state.output.model;
  const int64_t begin = int64_t(state.page.position) + model.pol.parameters[0];
  if (!integer(begin)) return uint32_t(IcmStatus::InvalidData);
  const int32_t first = int32_t(begin) < state.pol.nextSearch ?
                        state.pol.nextSearch : int32_t(begin);
  const int64_t count = int64_t(state.acceptedRows) - first;
  if (!integer(count)) return uint32_t(IcmStatus::InvalidData);
  int32_t found = -1;
  const uint32_t status = search(state, model.pol.kind & 1 ? RasterSearch::ColorHorizontal :
      RasterSearch::ColorVertical, first, int32_t(count), 1, 1, found);
  if (status || found < 0) return status;
  const int64_t at = int64_t(found) - model.pol.parameters[1];
  if (!integer(at)) return uint32_t(IcmStatus::InvalidData);
  state.pol.foundPosition = found;
  state.pol.nextSearch = found;
  state.pol.changePosition = int32_t(at);
  state.pol.changeKind = model.variantFlags[0] ? 2 : 0;
  state.page.monoMode = 4;
  if (state.pol.changePosition < state.page.position) {
    const uint32_t switched = changeColorMono(state, hooks);
    if (switched) return switched;
    changed = true;
  }
  return 0;
}

uint32_t rowsPresent(const IcmNormalRaster& state, int64_t row, uint8_t plane, bool& present) {
  if (!integer(row) || row < 0) return uint32_t(IcmStatus::InvalidData);
  const uint8_t* input = nullptr;
  const auto status = getRasterBufferRow(*state.output.buffer, int32_t(row), plane, input);
  present = input != nullptr;
  return uint32_t(status);
}

uint32_t blankTail(IcmNormalRaster& state, const IcmNormalHooks& hooks,
                   const IcmWeaveRuntime& current, int32_t end) {
  for (uint8_t plane = 0; plane < state.channels; ++plane) {
    bool first = false, second = false;
    const int64_t row = int64_t(end) + current.offsets[plane];
    uint32_t status = rowsPresent(state, row, plane, first);
    if (status) return status;
    if (first) {
      status = rowsPresent(state, row + 1, plane, second);
      if (status || second) return status;
    }
  }
  state.blank.pending = true;
  hooks.option(hooks.context, 1, true);
  return 0;
}

uint32_t skipBlank(IcmNormalRaster& state, const IcmNormalHooks& hooks, bool& changed) {
  auto& blank = state.blank;
  const auto& model = *state.output.model;
  if (blank.position < 0) {
    blank.position = 0;
    return 0;
  }
  if (blank.minimumPosition > state.page.position) return 0;
  IcmWeaveRuntime current;
  uint32_t status = runtime(state, hooks, current);
  if (status) return status;
  int64_t first = blank.position;
  if (!first) {
    if (current.blankLayer && blank.pending) {
      first = int64_t(blank.end) + 1;
      hooks.option(hooks.context, 2, true);
    } else {
      first = int64_t(state.page.position) + model.transformParameters[0];
    }
    const int64_t last = int64_t(state.page.position) + model.transformParameters[1];
    if (!integer(last)) return uint32_t(IcmStatus::InvalidData);
    blank.end = int32_t(last);
  }
  if ((blank.limited && blank.end >= blank.limit) || blank.end >= state.page.height - 1) {
    state.blankSkipping = false;
    return 0;
  }
  int64_t last = blank.end;
  if (last > state.bufferedRows - 1)
    last = int64_t(state.bufferedRows) + current.maximumNozzle - 1;
  if (!integer(first) || !integer(last)) return uint32_t(IcmStatus::InvalidData);
  if (current.blankLayer && first && !blank.pending)
    return blankTail(state, hooks, current, int32_t(last));
  bool prefixPresent = false;
  if (current.maximumNozzle < 0 && !blank.position) {
    for (uint8_t plane = 0; plane < state.channels; ++plane) {
      const int64_t begin = first + current.offsets[plane];
      const int64_t clipped = begin > 0 ? begin : 0;
      if (!integer(clipped) || !integer(first - clipped))
        return uint32_t(IcmStatus::InvalidData);
      if (clipped == first) continue;
      uint32_t count = 0;
      status = uint32_t(countRasterBufferBlank(*state.output.buffer, int32_t(clipped),
                                               int32_t(first - clipped), plane, count));
      if (status) return status;
      if (count != uint32_t(first - clipped)) {
        prefixPresent = true;
        break;
      }
    }
    if (prefixPresent && !current.blankLayer) return 0;
  }
  int32_t found = int32_t(first);
  if (!prefixPresent || !first) {
    if (!integer(last - first + 1)) return uint32_t(IcmStatus::InvalidData);
    status = search(state, RasterSearch::Any, int32_t(first),
                    int32_t(last - first + 1), 1, 1, found);
    if (status) return status;
  }
  if (found == first && !blank.position && !blank.pending) {
    if (!current.blankLayer || first) return 0;
    return blankTail(state, hooks, current, int32_t(last));
  }
  if (found >= 0) {
    if (found != first && current.maximumNozzle < 0 && found < blank.end) {
      int32_t length = -int32_t(current.maximumNozzle);
      if (length > blank.end - found) length = blank.end - found;
      int32_t correction = length;
      for (uint8_t plane = 0; plane < state.channels; ++plane) {
        int32_t count = int32_t(current.offsets[plane]) - current.maximumNozzle;
        if (!count) continue;
        if (count > length) count = length;
        uint32_t blanks = 0;
        status = uint32_t(countRasterBufferBlank(*state.output.buffer, found, count, plane, blanks));
        if (status) return status;
        const int64_t shifted = int64_t(blanks) - current.offsets[plane];
        if (!integer(shifted)) return uint32_t(IcmStatus::InvalidData);
        if (shifted < correction) correction = int32_t(shifted);
      }
      const int64_t adjusted = int64_t(found) + correction;
      if (!integer(adjusted)) return uint32_t(IcmStatus::InvalidData);
      found = int32_t(adjusted);
    }
    status = change(state, hooks, 2, found);
    if (status) return status;
    blank.pending = false;
    blank.position = current.blankLayer ? 0 : -1;
    hooks.option(hooks.context, 2, false);
    hooks.option(hooks.context, 1, false);
  } else {
    do {
      status = advance(state, hooks);
      if (status) return status;
    } while (last >= blank.end && state.page.pass % model.resolution[3]);
    status = updateBuffering(state, hooks);
    if (status) return status;
    if (state.page.pass % model.resolution[3] && last == INT32_MAX)
      return uint32_t(IcmStatus::InvalidData);
    blank.position = state.page.pass % model.resolution[3] ? int32_t(last) + 1 : 0;
    if (current.blankLayer) blank.pending = true;
  }
  changed = true;
  return 0;
}

uint32_t skipMonoBlank(IcmNormalRaster& state, const IcmNormalHooks& hooks, bool& changed) {
  auto& blank = state.blank;
  const auto& model = *state.output.model;
  if (blank.position < 0) {
    blank.position = 0;
    return 0;
  }
  const int64_t first = blank.position ? blank.position :
                       int64_t(state.page.position) + model.pol.parameters[0];
  // The native any-raster search indexes before its allocation for this
  // negative mono window. It is not a defined, reproducible driver path.
  if (first < 0) return uint32_t(IcmStatus::Unsupported);
  if (!blank.position) {
    const int64_t end = int64_t(state.page.position) + model.pol.parameters[1] - 1;
    if (!integer(end)) return uint32_t(IcmStatus::InvalidData);
    blank.end = int32_t(end);
  }
  if ((blank.limited && blank.end >= blank.limit) || blank.end >= state.page.height - 1) {
    state.blankSkipping = false;
    return 0;
  }
  const int32_t last = blank.end < state.bufferedRows - 1 ? blank.end : state.bufferedRows - 1;
  if (!integer(first) || !integer(int64_t(last) - first + 1))
    return uint32_t(IcmStatus::InvalidData);
  int32_t found = -1;
  uint32_t status = search(state, RasterSearch::Any, int32_t(first),
                          int32_t(int64_t(last) - first + 1), 1, 1, found);
  if (status) return status;
  if (found == first && !blank.position && !blank.pending) return 0;
  if (found >= 0) {
    const int64_t at = int64_t(found) - model.pol.parameters[0];
    if (state.page.monoMode == 4 && at > state.pol.changePosition) {
      hooks.clip(hooks.context, found, -1);
      const int64_t clipped = int64_t(state.pol.changePosition) + model.pol.parameters[0];
      if (!integer(clipped)) return uint32_t(IcmStatus::InvalidData);
      found = int32_t(clipped);
    }
    status = change(state, hooks, 1, found);
    if (status) return status;
    blank.position = -1;
    blank.pending = false;
  } else {
    if (state.page.monoMode == 4) return 0;
    do {
      status = advance(state, hooks);
      if (status) return status;
    } while (last >= blank.end && state.page.pass % state.page.cycle);
    status = updateBuffering(state, hooks);
    if (status) return status;
    blank.position = state.page.pass % state.page.cycle ? last + 1 : 0;
  }
  changed = true;
  return 0;
}

uint32_t alternateVertical(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  const auto& model = *state.output.model;
  IcmWeaveRuntime current;
  const uint32_t status = runtime(state, hooks, current);
  if (status) return status;
  const int64_t difference = int64_t(current.vertical) - state.alternatePosition;
  int64_t numerator = difference * model.alternateKind;
  if (state.alternatePass <= 0) numerator += model.resolution[1] - 1;
  if (!integer(difference) || !integer(numerator) || state.alternatePass == INT32_MAX)
    return uint32_t(IcmStatus::InvalidData);
  const int64_t movement = numerator / model.resolution[1] +
      word(model.alternate.data + size_t(state.alternatePass % int32_t(model.alternate.count)) * 2);
  if (!integer(movement) ||
      !integer(int64_t(state.output.framing->accumulatedVertical) + movement))
    return uint32_t(IcmStatus::InvalidData);
  state.alternatePosition = current.vertical;
  ++state.alternatePass;
  accumulateEscVertical(*state.output.framing, int32_t(movement));
  return 0;
}

}  // namespace

uint32_t outputIcmNormalPass(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  const uint32_t checked = configuration(state, hooks, false);
  if (checked) return checked;
  if (state.output.model->pol.enabled || state.output.model->similarEnabled)
    return uint32_t(IcmStatus::Unsupported);
  auto& output = state.output;
  bool verticalSent = false;
  for (uint8_t plane = 0; plane < state.channels; ++plane) {
    IcmChannelSchedule channel;
    uint32_t status = hooks.schedule(hooks.context, plane, channel);
    if (status) return status;
    bool present = false;
    int32_t leading = 0, trailing = 0;
    status = bounds(*output.buffer, channel, plane, present, leading, trailing);
    if (status) return status;
    if (!present) continue;
    if (!verticalSent) {
      status = uint32_t(sendEscVertical(*output.framing, channel.vertical));
      if (status) return status;
      verticalSent = true;
    }
    int32_t horizontal = 0;
    EscRasterDescriptor descriptor;
    descriptor.rows = channel.nozzles;
    status = preparePass(state, channel, plane, channel.indexNozzle,
                         leading, trailing, descriptor, horizontal);
    if (status) return status;
    IcmRasterCommand command;
    command.clipEnd = channel.nozzles;
    command.end = channel.nozzles;
    command.horizontal = horizontal;
    command.nozzlePitch = channel.pitch;
    command.plane = plane;
    IcmColorCursor colors;
    colors.colors = state.colors + size_t(plane) * state.colorStride;
    colors.count = state.colorStride;
    status = outputIcmRasterCommand(output, channel.schedule, command, descriptor, colors);
    if (status) return status;
  }
  return 0;
}

uint32_t outputIcmGeneralPass(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  const uint32_t checked = configuration(state, hooks, false);
  if (checked) return checked;
  auto& output = state.output;
  const auto& model = *output.model;
  const bool mono = model.pol.enabled && (state.page.monoMode == 3 || state.page.monoMode == 4);
  const int16_t bands = mono && (model.pol.kind & 4) ? int16_t(model.pol.second.bytes) : 1;
  bool verticalSent = false;
  for (uint8_t plane = 0; plane < state.channels; ++plane) {
    if (mono && plane != state.pol.channel) continue;
    IcmWeaveRuntime current;
    uint32_t status = runtime(state, hooks, current);
    if (status) return status;
    IcmChannelSchedule channel;
    status = hooks.schedule(hooks.context, mono ? uint8_t(current.currentIndex) : plane, channel);
    if (status) return status;
    bool present = false;
    int32_t leading = 0, trailing = 0;
    status = bounds(*output.buffer, channel, plane, present, leading, trailing);
    if (status) return status;
    if (!present) continue;
    if (!verticalSent) {
      status = uint32_t(sendEscVertical(*output.framing, channel.vertical));
      if (status) return status;
      verticalSent = true;
    }
    EscRasterDescriptor descriptor;
    int32_t horizontal = 0;
    status = preparePass(state, channel, plane,
        hooks.runtime ? current.indexNozzles[plane] : channel.indexNozzle,
        leading, trailing, descriptor, horizontal);
    if (status) return status;
    IcmColorCursor colors;
    colors.colors = mono ? state.pol.colors : state.colors + size_t(plane) * state.colorStride;
    colors.count = mono ? state.pol.colorBytes : state.colorStride;
    for (int16_t lane = 0; lane < output.nozzleStep; ++lane) {
      for (int16_t band = 0; band < bands; ++band) {
        IcmRasterCommand command;
        command.clipEnd = channel.nozzles;
        command.horizontal = horizontal;
        command.nozzlePitch = channel.pitch;
        command.plane = plane;
        if (bands == 1) {
          command.begin = lane;
          command.end = channel.nozzles;
          descriptor.rows = (int32_t(output.nozzleStep) - lane + channel.nozzles - 1) /
                            output.nozzleStep;
        } else {
          command.begin = int32_t(state.pol.bandRows) * band;
          command.end = command.begin + state.pol.bandRows;
          if (command.end > channel.nozzles) command.end = channel.nozzles;
          descriptor.rows = command.end - command.begin;
        }
        status = outputIcmRasterCommand(output, channel.schedule, command, descriptor, colors);
        if (status) return status;
      }
    }
  }
  return 0;
}

uint32_t drawIcmNormalRaster(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  const uint32_t checked = configuration(state, hooks, true);
  if (checked) return checked;
  // A corrupt scheduler must not keep an embedded print task in an endless loop.
  uint32_t steps = 0;
  while (state.bufferedRows >= state.page.end && !state.terminal) {
    if (state.page.pass == std::numeric_limits<int32_t>::max() || ++steps > 1000000)
      return uint32_t(IcmStatus::InvalidData);
    const auto& model = *state.output.model;
    bool changed = false;
    uint32_t status = 0;
    if (model.pol.enabled) {
      if (!(state.page.pass % state.page.cycle)) {
        if (state.page.monoMode == 1) {
          if (state.blankSkipping) status = skipBlank(state, hooks, changed);
          if (!status && !changed) status = findMono(state, hooks);
        } else if (state.page.monoMode == 3) {
          status = findColor(state, hooks, changed);
          if (!status && !changed && state.blankSkipping)
            status = skipMonoBlank(state, hooks, changed);
        }
      }
    } else {
      if (state.autoBottom && state.bufferedRows >= state.page.height) {
        state.autoBottom = false;
        int32_t begin = 0, count = 0;
        status = hooks.autoBottomRange(hooks.context, begin, count,
                                       model.similarEnabled ? model.similarPeriod : 1);
        const int64_t end = int64_t(begin) + count;
        if (!status && (!integer(end) || !integer(int64_t(state.bufferedRows) - end)))
          status = uint32_t(IcmStatus::InvalidData);
        int32_t tail = -1, head = -1;
        if (!status)
          status = search(state, RasterSearch::Any, int32_t(end),
                          int32_t(int64_t(state.bufferedRows) - end), 1, 1, tail);
        if (!status && tail < 0) status = search(state, RasterSearch::Any, begin, count, 1, 1, head);
        if (!status && tail < 0 && head >= 0) {
          state.blankSkipping = false;
          int32_t position = 0;
          status = hooks.change(hooks.context, 3, 0, position);
        }
      }
      if (!status && state.blankSkipping &&
          (state.blank.position > 0 || !(state.page.pass % model.resolution[3])))
        status = skipBlank(state, hooks, changed);
      if (!status && state.heightChanged) {
        state.heightChanged = false;
        int32_t position = 0;
        status = hooks.change(hooks.context, UINT32_MAX, state.page.height, position);
        if (!status) {
          if (state.page.position < position) {
            state.page.position = position;
            status = updateBuffering(state, hooks);
            changed = true;
          } else if (state.page.position > position) {
            status = 80;
          }
        }
      }
    }
    if (status) return status;
    if (changed) continue;
    if (model.pol.enabled || model.similarEnabled) {
      status = outputIcmGeneralPass(state, hooks);
      state.pol.lastPosition = state.page.position;
    } else {
      status = outputIcmNormalPass(state, hooks);
    }
    if (status) return status;
    status = advance(state, hooks);
    if (status) return status;
    if (model.pol.enabled && state.pol.changePosition <= state.page.position &&
        !(state.page.pass % model.pol.mode)) {
      status = changeColorMono(state, hooks);
      if (status) return status;
    }
    status = updateBuffering(state, hooks);
    if (status) return status;
    if (model.alternateEnabled) {
      status = alternateVertical(state, hooks);
      if (status) return status;
    }
    if (model.expansionEnabled) {
      if (state.expansionPass == INT32_MAX) return uint32_t(IcmStatus::InvalidData);
      if (++state.expansionPass >=
          word(model.expansionKeys.data + size_t(state.expansionRow) * 2)) {
        state.expansionPass = 0;
        state.expansionRow = int16_t((state.expansionRow + 1) % model.expansionRows);
      }
    }
  }
  return 0;
}

uint32_t drawIcmNormalData(IcmNormalRaster& state, const IcmNormalHooks& hooks,
                         const IcmRasterInput* input) {
  if (state.page.pageState != 2) return 53;
  const uint32_t checked = configuration(state, hooks, true);
  if (checked) return checked;
  if (!state.inputBuffer || state.inputBuffer != state.output.buffer)
    return uint32_t(IcmStatus::InvalidData);
  if (!input) return rejectInput(state, 13);
  if (!input->rows || input->rowCount < 1 || input->rowCount > 2 ||
      input->position < state.nextInputRow ||
      (state.page.jobKind != 3 && state.nextInputRow >= state.declaredHeight) ||
      input->stride < state.output.buffer->rowBytes ||
      input->stride > std::numeric_limits<uint32_t>::max() ||
      uint64_t(input->stride) * (state.channels - 1) + state.inputBuffer->rowBytes >
          input->rowBytes ||
      !span(input->rows, input->rowCount * sizeof(*input->rows)) ||
      !integer(int64_t(input->position) + int64_t(input->rowCount)))
    return rejectInput(state, 14);
  for (size_t index = 0; index < input->rowCount; ++index)
    if (!input->rows[index] || !span(input->rows[index], input->rowBytes))
      return rejectInput(state, 14);
  const int32_t top = state.output.model->variantValues[0];
  if (state.page.jobKind == 3 && int64_t(state.page.height) <
      int64_t(input->position) + int64_t(input->rowCount)) {
    const int64_t increment = int64_t(state.declaredHeight) - top -
                              state.output.model->variantValues[1];
    const int64_t remaining = int64_t(INT32_MAX) - top - int64_t(input->rowCount) -
                              input->position;
    int64_t height = int64_t(INT32_MAX) - top;
    if (increment < remaining)
      height = ((int64_t(input->position) + int64_t(input->rowCount) + increment - 1) /
                increment) * increment;
    if (height < int64_t(input->position) + int64_t(input->rowCount) || !integer(height))
      return rejectInput(state, 14);
    state.page.height = int32_t(height);
    state.heightChanged = true;
  }
  const int32_t bottom = top + state.page.height;
  int32_t first = state.nextInputRow > top ? state.nextInputRow : top;
  int32_t end = input->position < bottom ? input->position : bottom;
  while (first < end) {
    if (state.bufferedRows == std::numeric_limits<int32_t>::max() ||
        state.acceptedRows == std::numeric_limits<int32_t>::max())
      return rejectInput(state, uint32_t(IcmStatus::InvalidData));
    const auto blank = setRasterBufferBlank(*state.inputBuffer, state.bufferedRows);
    if (blank != RasterBufferStatus::Okay) return rejectInput(state, uint32_t(blank));
    ++state.bufferedRows;
    ++state.acceptedRows;
    const uint32_t status = drawIcmNormalRaster(state, hooks);
    if (status) return rejectInput(state, status);
    ++first;
  }
  first = input->position > top ? input->position : top;
  const int32_t inputEnd = input->position + int32_t(input->rowCount);
  end = inputEnd < bottom ? inputEnd : bottom;
  while (first < end) {
    uint16_t mask = 0;
    if (state.bufferedRows == std::numeric_limits<int32_t>::max() ||
        state.acceptedRows == std::numeric_limits<int32_t>::max())
      return rejectInput(state, uint32_t(IcmStatus::InvalidData));
    const auto copied = setRasterBufferRow(*state.inputBuffer, state.bufferedRows,
        input->stride, input->rows[size_t(first - input->position)], input->rowBytes, mask);
    if (copied != RasterBufferStatus::Okay) return rejectInput(state, uint32_t(copied));
    ++state.bufferedRows;
    ++state.acceptedRows;
    if (state.transferPending && mask) {
      const uint32_t status = uint32_t(sendEscTransferComplete(*state.output.framing,
                                                             state.page.position));
      if (status) return rejectInput(state, status);
      state.transferPending = false;
    }
    const uint32_t status = drawIcmNormalRaster(state, hooks);
    if (status) return rejectInput(state, status);
    ++first;
  }
  state.nextInputRow = inputEnd;
  return 0;
}

uint32_t endIcmNormalPage(IcmNormalRaster& state, const IcmNormalHooks& hooks) {
  if (!hooks.endPage) return uint32_t(IcmStatus::InvalidData);
  if (state.page.pageState == 3) {
    hooks.endPage(hooks.context);
    state.page.pageState = 4;
    return 0;
  }
  if (state.page.pageState != 2) return 52;
  const uint32_t checked = configuration(state, hooks, true);
  if (checked) return checked;
  if (!state.inputBuffer || state.inputBuffer != state.output.buffer)
    return uint32_t(IcmStatus::InvalidData);
  state.page.pageState = 1;
  uint32_t status = 0;
  while (state.bufferedRows < state.page.height) {
    const auto blank = setRasterBufferBlank(*state.inputBuffer, state.bufferedRows);
    if (blank != RasterBufferStatus::Okay) {
      status = uint32_t(blank);
      break;
    }
    ++state.bufferedRows;
    status = drawIcmNormalRaster(state, hooks);
    if (status) break;
  }
  if (!status && state.page.jobKind == 3) status = updateBuffering(state, hooks);
  if (!status) status = drawIcmNormalRaster(state, hooks);
  if (status) state.page.pageState = 4;
  hooks.endPage(hooks.context);
  return status;
}

}  // namespace vendor
}  // namespace l310
