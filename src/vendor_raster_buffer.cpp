#include "vendor_raster_buffer.h"

#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

constexpr uint32_t maximumSigned = uint32_t(std::numeric_limits<int32_t>::max());

struct Range {
  uintptr_t begin = 0;
  uintptr_t end = 0;
};

bool range(const void* pointer, size_t bytes, Range& output) {
  const uintptr_t begin = reinterpret_cast<uintptr_t>(pointer);
  if (bytes && (!pointer || bytes > std::numeric_limits<uintptr_t>::max() - begin))
    return false;
  output.begin = begin;
  output.end = begin + bytes;
  return true;
}

bool overlaps(const Range& first, const Range& second) {
  return first.begin < second.end && second.begin < first.end;
}

bool validStorage(const RasterBuffer& state) {
  RasterBufferSizing sizing;
  if (measureRasterBuffer(state.slots, state.pitch, state.planeCount, sizing) !=
      RasterBufferStatus::Okay || !state.masks || state.maskCells < state.slots ||
      reinterpret_cast<uintptr_t>(state.masks) % alignof(uint16_t))
    return false;
  for (uint8_t plane = 0; plane < state.planeCount; ++plane) {
    const auto& storage = state.planes[plane];
    if (!storage.raster || storage.rasterBytes < sizing.planeBytes ||
        !storage.leading || !storage.trailing || storage.boundCells < state.slots ||
        reinterpret_cast<uintptr_t>(storage.leading) % alignof(int32_t) ||
        reinterpret_cast<uintptr_t>(storage.trailing) % alignof(int32_t))
      return false;
  }
  return true;
}

bool validPage(const RasterBuffer& state) {
  return validStorage(state) && state.pageStarted && state.rowBytes <= state.pitch &&
         state.left >= 0 && uint32_t(state.left) <= state.pitch - state.rowBytes &&
         state.right == int32_t(state.pitch - state.rowBytes - uint32_t(state.left));
}

uint16_t maskAt(const RasterBuffer& state, int32_t row) {
  return state.masks[uint32_t(row) % state.slots];
}

bool selected(const RasterBuffer& state, uint8_t plane) {
  return !state.selectedOnly || (state.selection & (uint16_t(1) << plane));
}

bool avoidsStorage(const RasterBuffer& state, const Range& input) {
  Range object;
  if (!range(&state, sizeof(state), object) || overlaps(input, object)) return false;
  Range masks;
  if (!range(state.masks, size_t(state.slots) * sizeof(uint16_t), masks) ||
      overlaps(input, masks))
    return false;
  for (uint8_t plane = 0; plane < state.planeCount; ++plane) {
    const auto& storage = state.planes[plane];
    Range raster, leading, trailing;
    if (!range(storage.raster, size_t(state.pitch) * state.slots, raster) ||
        !range(storage.leading, size_t(state.slots) * sizeof(int32_t), leading) ||
        !range(storage.trailing, size_t(state.slots) * sizeof(int32_t), trailing) ||
        overlaps(input, raster) || overlaps(input, leading) || overlaps(input, trailing))
      return false;
  }
  return true;
}

bool rowSpan(int32_t start, int32_t count, int32_t& end) {
  const int64_t terminal = int64_t(start) + count;
  if (terminal < std::numeric_limits<int32_t>::min() ||
      terminal > std::numeric_limits<int32_t>::max())
    return false;
  end = int32_t(terminal);
  return true;
}

int32_t monoHorizontal(const RasterBuffer& state, int32_t start, int32_t end,
                       int32_t segment, int32_t pitch) {
  int32_t row = start < 0 ? 0 : start;
  int32_t leading = 0, content = 0, trailing = 0;
  const int32_t threshold = state.monoRun + 2;
  while (row < end) {
    const uint16_t mask = maskAt(state, row);
    if (state.colorMask & mask) {
      leading = content = trailing = 0;
    } else if (mask) {
      content += trailing + 1;
      trailing = 0;
    } else if (content) {
      ++trailing;
    } else {
      ++leading;
    }
    if (int64_t(leading) + content + trailing == threshold) break;
    ++row;
  }
  if (row >= end) return -1;
  int32_t cursor = row + 1;
  int32_t first = cursor - trailing - content;
  while (cursor < end) {
    const uint16_t mask = maskAt(state, cursor);
    if (state.colorMask & mask) break;
    if (mask) {
      content += trailing + 1;
      trailing = 0;
    } else {
      ++trailing;
    }
    ++cursor;
  }
  const int64_t length = int64_t(cursor) - first;
  const int64_t monoPasses = (int64_t(content) + state.monoRun - 1) / state.monoRun;
  const int64_t colorPasses = int64_t(pitch) * ((int64_t(content) + segment - 1) / segment);
  if (length <= state.monoRun || monoPasses >= colorPasses) return -1;
  if (first && !leading) ++first;
  return first;
}

}  // namespace

RasterBufferStatus measureRasterBuffer(uint32_t slots, uint32_t pitch, uint8_t planeCount,
                                      RasterBufferSizing& output) {
  if (!slots || slots > maximumSigned || !pitch || pitch > maximumSigned || planeCount > 16)
    return RasterBufferStatus::InvalidData;
  const uint64_t planeBytes = uint64_t(slots) * pitch;
  const uint64_t rasterBytes = planeBytes * planeCount;
  const uint64_t boundCells = uint64_t(slots) * 2 * planeCount;
  const uint64_t storageBytes = rasterBytes + boundCells * sizeof(int32_t) +
                               uint64_t(slots) * sizeof(uint16_t);
  if (planeBytes > maximumSigned ||
      storageBytes > std::numeric_limits<uint32_t>::max() - 440u)
    return RasterBufferStatus::InvalidData;
  RasterBufferSizing result;
  result.planeBytes = uint32_t(planeBytes);
  result.rasterBytes = uint32_t(rasterBytes);
  result.boundCells = uint32_t(boundCells);
  result.maskCells = slots;
  result.storageBytes = uint32_t(storageBytes);
  output = result;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus initializeRasterBuffer(uint32_t slots, uint32_t pitch, uint8_t planeCount,
                                         const RasterBufferPlane* planes, size_t planesCount,
                                         uint16_t* masks, size_t maskCells,
                                         RasterBuffer& output) {
  RasterBufferSizing sizing;
  if (measureRasterBuffer(slots, pitch, planeCount, sizing) != RasterBufferStatus::Okay ||
      (planeCount && !planes) || !masks ||
      reinterpret_cast<uintptr_t>(masks) % alignof(uint16_t))
    return RasterBufferStatus::InvalidData;
  if (planesCount < planeCount || maskCells < slots)
    return RasterBufferStatus::StorageTooSmall;
  Range ranges[50];
  size_t rangeCount = 0;
  if (!range(&output, sizeof(output), ranges[rangeCount++]) ||
      !range(masks, size_t(slots) * sizeof(uint16_t), ranges[rangeCount++]))
    return RasterBufferStatus::InvalidData;
  RasterBuffer result;
  result.slots = slots;
  result.pitch = pitch;
  result.planeCount = planeCount;
  result.masks = masks;
  result.maskCells = maskCells;
  for (uint8_t plane = 0; plane < planeCount; ++plane) {
    const auto& storage = planes[plane];
    if (!storage.raster || !storage.leading || !storage.trailing ||
        reinterpret_cast<uintptr_t>(storage.leading) % alignof(int32_t) ||
        reinterpret_cast<uintptr_t>(storage.trailing) % alignof(int32_t))
      return RasterBufferStatus::InvalidData;
    if (storage.rasterBytes < sizing.planeBytes || storage.boundCells < slots)
      return RasterBufferStatus::StorageTooSmall;
    if (!range(storage.raster, sizing.planeBytes, ranges[rangeCount++]) ||
        !range(storage.leading, size_t(slots) * sizeof(int32_t), ranges[rangeCount++]) ||
        !range(storage.trailing, size_t(slots) * sizeof(int32_t), ranges[rangeCount++]))
      return RasterBufferStatus::InvalidData;
    result.planes[plane] = storage;
  }
  for (size_t index = 0; index < rangeCount; ++index)
    for (size_t other = 0; other < index; ++other)
      if (overlaps(ranges[index], ranges[other])) return RasterBufferStatus::InvalidData;
  output = result;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus startRasterBuffer(RasterBuffer& state, uint32_t rowBytes, int32_t left,
                                    uint8_t selectedOnly, uint16_t selection,
                                    uint16_t colorMask, int32_t monoRun) {
  if (!validStorage(state) || rowBytes > state.pitch || left < 0 ||
      uint32_t(left) > state.pitch - rowBytes)
    return RasterBufferStatus::InvalidData;
  uint8_t destination = 0;
  for (uint8_t plane = 0; plane < state.planeCount; ++plane)
    if (!selectedOnly || (selection & (uint16_t(1) << plane))) {
      std::memset(state.planes[destination++].raster, 0, size_t(state.slots) * state.pitch);
    }
  state.rowBytes = rowBytes;
  state.left = left;
  state.right = int32_t(state.pitch - rowBytes - uint32_t(left));
  state.selectedOnly = selectedOnly;
  state.selection = selection;
  state.colorMask = colorMask;
  state.monoRun = monoRun;
  state.pageStarted = true;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus setRasterBufferRow(RasterBuffer& state, int32_t row, size_t inputStride,
                                     const uint8_t* input, size_t inputBytes,
                                     uint16_t& outputMask) {
  if (!validPage(state) || row < 0) return RasterBufferStatus::InvalidData;
  size_t required = 0;
  for (uint8_t plane = 0; plane < state.planeCount; ++plane) {
    if (!selected(state, plane) || !state.rowBytes) continue;
    if (plane && inputStride > (std::numeric_limits<size_t>::max() - state.rowBytes) / plane)
      return RasterBufferStatus::InvalidData;
    const size_t end = size_t(plane) * inputStride + state.rowBytes;
    if (end > required) required = end;
  }
  if (required && (!input || inputStride < state.rowBytes))
    return RasterBufferStatus::InvalidData;
  if (inputBytes < required) return RasterBufferStatus::StorageTooSmall;
  Range source, result;
  if (!range(input, required, source) || !avoidsStorage(state, source) ||
      !range(&outputMask, sizeof(outputMask), result) || !avoidsStorage(state, result) ||
      overlaps(source, result))
    return RasterBufferStatus::InvalidData;
  const size_t slot = uint32_t(row) % state.slots;
  uint16_t mask = 0;
  uint8_t destination = 0;
  for (uint8_t plane = 0; plane < state.planeCount; ++plane) {
    if (!selected(state, plane)) continue;
    auto& storage = state.planes[destination];
    const uint8_t* bytes = state.rowBytes ? input + size_t(plane) * inputStride : nullptr;
    uint32_t leading = 0;
    while (leading < state.rowBytes && !bytes[leading]) ++leading;
    if (leading < state.rowBytes) {
      uint32_t trailing = 0;
      while (trailing < state.rowBytes && !bytes[state.rowBytes - trailing - 1]) ++trailing;
      std::memcpy(storage.raster + slot * state.pitch + uint32_t(state.left),
                  bytes, state.rowBytes);
      storage.leading[slot] = state.left + int32_t(leading);
      storage.trailing[slot] = state.right + int32_t(trailing);
      mask |= uint16_t(uint16_t(1) << destination);
    }
    ++destination;
  }
  state.masks[slot] = mask;
  outputMask = mask;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus setRasterBufferBlank(RasterBuffer& state, int32_t row) {
  if (!validPage(state) || row < 0) return RasterBufferStatus::InvalidData;
  state.masks[uint32_t(row) % state.slots] = 0;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus getRasterBufferRow(const RasterBuffer& state, int32_t row, uint8_t plane,
                                     const uint8_t*& output) {
  if (!validPage(state) || row < 0 || plane >= state.planeCount)
    return RasterBufferStatus::InvalidData;
  const size_t slot = uint32_t(row) % state.slots;
  output = (state.masks[slot] & (uint16_t(1) << plane)) ?
           state.planes[plane].raster + slot * state.pitch : nullptr;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus getRasterBufferSpaces(const RasterBuffer& state, int32_t row,
                                        uint8_t plane, bool& present,
                                        int32_t& leading, int32_t& trailing) {
  if (!validPage(state) || row < 0 || plane >= state.planeCount)
    return RasterBufferStatus::InvalidData;
  const size_t slot = uint32_t(row) % state.slots;
  present = (state.masks[slot] & (uint16_t(1) << plane)) != 0;
  if (present) {
    leading = state.planes[plane].leading[slot];
    trailing = state.planes[plane].trailing[slot];
  }
  return RasterBufferStatus::Okay;
}

RasterBufferStatus searchRasterBuffer(const RasterBuffer& state, RasterSearch kind,
                                     int32_t start, int32_t count, int32_t segment,
                                     int32_t pitch, int32_t& output) {
  int32_t end = 0;
  if (!validPage(state) || uint8_t(kind) > uint8_t(RasterSearch::MonoHorizontal) ||
      (kind == RasterSearch::Any && start < 0) || !rowSpan(start, count, end))
    return RasterBufferStatus::InvalidData;
  int32_t row = start < 0 ? 0 : start;
  int32_t result = -1;
  if (kind == RasterSearch::MonoHorizontal) {
    if (state.monoRun <= 0 || state.monoRun > int32_t(maximumSigned - 2u) ||
        segment <= 0 || pitch <= 0)
      return RasterBufferStatus::InvalidData;
    result = monoHorizontal(state, start, end, segment, pitch);
  } else if (kind == RasterSearch::MonoVertical) {
    int32_t blanks = 0;
    while (row < end) {
      if (state.colorMask & maskAt(state, row)) {
        blanks = 0;
      } else if (state.monoRun == ++blanks) {
        result = row + 1 - blanks;
        break;
      }
      ++row;
    }
  } else {
    const int64_t available = int64_t(end) - row;
    const int64_t attempts = available < state.slots ? available : state.slots;
    for (int64_t offset = 0; offset < attempts; ++offset, ++row) {
      const uint16_t mask = maskAt(state, row);
      if (kind == RasterSearch::Any ? mask != 0 : (state.colorMask & mask) != 0) {
        result = row;
        if (kind == RasterSearch::ColorHorizontal && row > start && row &&
            maskAt(state, row - 1))
          --result;
        break;
      }
    }
  }
  output = result;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus countRasterBufferBlank(const RasterBuffer& state, int32_t start,
                                         int32_t count, uint8_t plane, uint32_t& output) {
  int32_t end = 0;
  if (!validPage(state) || start < 0 || plane >= state.planeCount ||
      !rowSpan(start, count, end))
    return RasterBufferStatus::InvalidData;
  uint32_t blanks = 0;
  if (count > 0) {
    const uint32_t attempts = uint32_t(count) < state.slots ? uint32_t(count) : state.slots;
    while (blanks < attempts &&
           !(maskAt(state, start + int32_t(blanks)) & (uint16_t(1) << plane)))
      ++blanks;
    if (blanks == attempts) blanks = uint32_t(count);
  }
  output = blanks;
  return RasterBufferStatus::Okay;
}

RasterBufferStatus countRasterBufferDots(const RasterBuffer& state,
                                        const RasterFrequencyScan& scan,
                                        uint32_t* counts, size_t countCells,
                                        int16_t& output) {
  if (!validPage(state) || !counts || countCells < 4 ||
      reinterpret_cast<uintptr_t>(counts) % alignof(uint32_t) ||
      scan.plane >= state.planeCount || (scan.depth != 1 && scan.depth != 2) ||
      scan.column < 0 || scan.step <= 0 || scan.step > 32767)
    return RasterBufferStatus::InvalidData;
  const uint32_t group = 8u / scan.depth;
  const uint32_t column = uint32_t(scan.column) / group;
  if (column >= state.pitch) return RasterBufferStatus::InvalidData;
  const int64_t iterations = scan.begin < scan.end ?
      (int64_t(scan.end) - scan.begin + scan.step - 1) / scan.step : 0;
  const int64_t terminal = int64_t(scan.begin) + iterations * scan.step;
  const int64_t terminalRow = int64_t(scan.row) + iterations * scan.step;
  if (terminal > 32767 || terminalRow > std::numeric_limits<int32_t>::max())
    return RasterBufferStatus::InvalidData;
  Range result, returned;
  if (!range(counts, 4 * sizeof(uint32_t), result) || !avoidsStorage(state, result) ||
      !range(&output, sizeof(output), returned) || !avoidsStorage(state, returned) ||
      overlaps(result, returned))
    return RasterBufferStatus::InvalidData;
  const uint32_t shift = scan.depth * (group - 1 - uint32_t(scan.column) % group);
  const uint8_t mask = uint8_t((uint32_t(1) << scan.depth) - 1);
  int32_t row = scan.row;
  int32_t nozzle = scan.begin;
  int16_t resultValue = int16_t(mask);
  while (nozzle < scan.end) {
    if (row >= 0 && nozzle >= scan.minimum) {
      const size_t slot = uint32_t(row) % state.slots;
      if (state.masks[slot] & (uint16_t(1) << scan.plane)) {
        const uint8_t dots = state.planes[scan.plane].raster[slot * state.pitch + column];
        ++counts[(dots >> shift) & mask];
      }
    }
    nozzle += scan.step;
    row += scan.step;
    resultValue = int16_t(nozzle);
  }
  output = resultValue;
  return RasterBufferStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
