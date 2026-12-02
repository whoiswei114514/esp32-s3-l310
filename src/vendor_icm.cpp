#include "vendor_icm.h"

#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

struct Range {
  uintptr_t first = 0;
  uintptr_t last = 0;
};
bool range(const void* pointer, size_t bytes, Range& output) {
  const uintptr_t first = reinterpret_cast<uintptr_t>(pointer);
  if (bytes && (!pointer || bytes > std::numeric_limits<uintptr_t>::max() - first)) return false;
  output.first = first;
  output.last = first + bytes;
  return true;
}
bool overlap(const Range& first, const Range& second) {
  return first.first != first.last && second.first != second.last &&
         first.first < second.last && second.first < first.last;
}
bool integer(int64_t value) {
  return value >= std::numeric_limits<int32_t>::min() &&
         value <= std::numeric_limits<int32_t>::max();
}
int16_t word(const uint8_t* bytes) {
  const uint16_t value = uint16_t(bytes[0]) | uint16_t(uint16_t(bytes[1]) << 8);
  return value < 0x8000u ? int16_t(value) : int16_t(int32_t(value) - 0x10000);
}
uint32_t dword(const uint8_t* bytes) {
  return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) |
         (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
}
int32_t signedByte(uint8_t byte) {
  return byte < 128 ? int32_t(byte) : int32_t(byte) - 256;
}
bool validJump(const IcmJump& jump) {
  Range masks;
  return (jump.repeat == 1 || jump.repeat == 2 || jump.repeat == 4 ||
          jump.repeat == 8 || jump.repeat == 16) && (jump.depth == 1 || jump.depth == 2) &&
         jump.columns && jump.columns <= 16 && jump.fraction < 8u / jump.depth &&
         jump.polMasks.count <= 32767 &&
         range(jump.polMasks.data, jump.polMasks.count * 2, masks);
}

uint16_t normalCell(const IcmJump& jump, uint8_t column, uint8_t lane, uint8_t byte) {
  const uint32_t fraction = jump.fraction;
  if (jump.columns == 1) {
    const uint32_t shift = jump.depth * (fraction / jump.repeat);
    return uint16_t(uint32_t(byte) << (8u - shift));
  }
  const uint32_t sourceColumn = fraction ?
      (jump.columns - fraction % jump.columns + column) % jump.columns : column;
  const uint32_t fractionShift = fraction ? jump.depth *
      (fraction / jump.repeat + uint32_t(fraction % jump.repeat > column)) : 0;
  const uint32_t stride = uint32_t(jump.columns) * jump.depth;
  const uint32_t advance = stride / jump.repeat;
  const uint32_t mask = (jump.depth == 2 ? 0xc0u : 0x80u) >>
                        (jump.depth * sourceColumn % 8);
  uint32_t position = jump.depth * sourceColumn;
  uint32_t destination = 0;
  for (uint32_t current = 0; current <= lane; ++current) {
    if (position < current * 8 || position > current * 8 + 7) continue;
    uint32_t source = position % 8;
    uint32_t target = destination;
    uint32_t sourceMask = mask;
    uint32_t value = 0;
    uint32_t sourceAdvance = 0, targetAdvance = 0;
    while (source <= 7) {
      if (current == lane) {
        const uint32_t selected = byte & sourceMask;
        value |= source >= target ? selected << ((source - target) & 31u) :
                 selected >> ((target - source) & 31u);
      }
      sourceAdvance += stride;
      targetAdvance += advance;
      source += stride;
      if (source > 7) break;
      target += advance;
      sourceMask >>= stride;
    }
    if (current == lane) return uint16_t((value & 0xffu) << (8u - fractionShift));
    position += sourceAdvance;
    destination += targetAdvance;
  }
  return 0;
}

uint16_t cell(const IcmJump& jump, uint8_t column, uint8_t lane, uint8_t byte,
              IcmJumpFamily family, size_t polIndex) {
  const uint16_t normal = normalCell(jump, column, lane, byte);
  if (family == IcmJumpFamily::Normal) return normal;
  const uint32_t shift = jump.columns == 1 ? jump.depth * (jump.fraction / jump.repeat) :
      jump.depth * (jump.fraction / jump.repeat + uint32_t(jump.fraction % jump.repeat > column));
  const uint32_t source = uint32_t(jump.polMasks.data[polIndex * 2]) << 8;
  const uint32_t mask = family == IcmJumpFamily::FirstPol ?
      source >> shift : ((~source & 0xff00u) >> shift);
  return uint16_t(normal & mask);
}

bool validFamily(const IcmJump& jump, uint8_t column, uint8_t lane,
                 IcmJumpFamily family, size_t polIndex) {
  return validJump(jump) && column < jump.columns && lane < jump.repeat &&
         uint8_t(family) <= uint8_t(IcmJumpFamily::SecondPol) &&
         (family == IcmJumpFamily::Normal || polIndex < jump.polMasks.count);
}
bool outputAvoids(const void* output, size_t bytes, const void* input, size_t inputBytes) {
  Range destination, source;
  return range(output, bytes, destination) && range(input, inputBytes, source) &&
         !overlap(destination, source);
}
uint16_t coefficientWord(const IcmJumpColumn& column, uint8_t lane, uint8_t byte) {
  uint16_t result = 0;
  for (unsigned bit = 0; bit < 8; ++bit)
    if (byte & (0x80u >> bit)) result |= column.words[lane][bit];
  return result;
}

}  // namespace

IcmStatus calculateIcmHorizontal(const PackedIcmModel& model, int16_t expansionRow,
                                 int32_t horizontal, int32_t leading, int32_t trailing,
                                 IcmHorizontal& state, int32_t& output) {
  if (state.alignment <= 0 || state.pitch < 0 || !state.repeat ||
      leading < 0 || trailing < 0 || int64_t(leading) + trailing > state.pitch ||
      model.resolution[2] <= 0 ||
      !outputAvoids(&state, sizeof(state), &model, sizeof(model)) ||
      !outputAvoids(&output, sizeof(output), &model, sizeof(model)) ||
      !outputAvoids(&output, sizeof(output), &state, sizeof(state)))
    return IcmStatus::InvalidData;
  const int32_t offset = state.alignment * (leading / state.alignment);
  const int64_t length = state.repeat *
      ((int64_t(state.repeat) + state.pitch - 1 - trailing - offset) / state.repeat);
  const int64_t moved = int64_t(offset) * 8;
  if (!integer(length) || !integer(moved)) return IcmStatus::InvalidData;
  const int64_t origin = int64_t(state.origin) +
                         (offset > 0 ? moved / model.resolution[2] : 0);
  if (!integer(origin)) return IcmStatus::InvalidData;
  int64_t position = origin + horizontal;
  if (model.expansionEnabled) {
    if (model.expansionColumns <= 0 || model.expansionRows <= 0 || expansionRow < 0 ||
        expansionRow >= model.expansionRows || horizontal < 0 ||
        horizontal >= model.expansionColumns || !model.expansionData.data ||
        model.expansionData.count != size_t(model.expansionRows) * size_t(model.expansionColumns) ||
        model.resolution[0] <= 0 ||
        !outputAvoids(&state, sizeof(state), model.expansionData.data, model.expansionData.count * 2) ||
        !outputAvoids(&output, sizeof(output), model.expansionData.data, model.expansionData.count * 2))
      return IcmStatus::InvalidData;
    const int64_t scaled = origin * model.expansionKind;
    if (!integer(scaled)) return IcmStatus::InvalidData;
    const size_t index = size_t(expansionRow) * size_t(model.expansionColumns) + size_t(horizontal);
    position = scaled / model.resolution[0] + word(model.expansionData.data + index * 2);
  }
  if (!integer(position)) return IcmStatus::InvalidData;
  state.sourceOffset = offset;
  state.sourceBytes = int32_t(length);
  output = int32_t(position);
  return IcmStatus::Okay;
}

IcmStatus getIcmDisPolPosition(const PackedIcmModel& model, int16_t nozzle,
                             int32_t pass, int16_t& output) {
  const auto& rotations = model.globalTables[6];
  const auto& heads = model.globalTables[7];
  if (!outputAvoids(&output, sizeof(output), &model, sizeof(model)) ||
      !outputAvoids(&output, sizeof(output), rotations.data, rotations.bytes) ||
      !outputAvoids(&output, sizeof(output), heads.data, heads.bytes))
    return IcmStatus::InvalidData;
  if (!rotations.bytes || !heads.bytes || pass < 0) {
    output = 0;
    return IcmStatus::Okay;
  }
  if (!rotations.data || !heads.data || rotations.bytes > 32767 || heads.bytes > 32767 ||
      nozzle < 0)
    return IcmStatus::InvalidData;
  const size_t index = size_t(nozzle) < heads.bytes ? size_t(nozzle) : heads.bytes - 1;
  const int64_t position = int64_t(pass) + signedByte(heads.data[index]);
  if (position < 0 || !integer(position)) return IcmStatus::InvalidData;
  const int32_t result = 4 * (signedByte(rotations.data[size_t(position) % rotations.bytes]) % 16);
  output = int16_t(result);
  return IcmStatus::Okay;
}

IcmStatus measureIcmJump(const IcmJump& jump, IcmJumpSizing& output) {
  if (!validJump(jump) ||
      !outputAvoids(&output, sizeof(output), &jump, sizeof(jump)) ||
      !outputAvoids(&output, sizeof(output), jump.polMasks.data, jump.polMasks.count * 2))
    return IcmStatus::InvalidData;
  const uint64_t family = uint64_t(jump.repeat) * jump.columns * 256;
  const uint64_t total = family * (jump.polMasks.count * 2 + 1);
  if (total > std::numeric_limits<uint32_t>::max() / 2)
    return IcmStatus::InvalidData;
  IcmJumpSizing result;
  result.familyCells = uint32_t(family);
  result.totalCells = uint32_t(total);
  result.totalBytes = uint32_t(total * 2);
  output = result;
  return IcmStatus::Okay;
}

IcmStatus icmJumpCell(const IcmJump& jump, uint8_t column, uint8_t lane, uint8_t byte,
                      IcmJumpFamily family, size_t polIndex, uint16_t& output) {
  if (!validFamily(jump, column, lane, family, polIndex) ||
      !outputAvoids(&output, sizeof(output), &jump, sizeof(jump)) ||
      !outputAvoids(&output, sizeof(output), jump.polMasks.data, jump.polMasks.count * 2))
    return IcmStatus::InvalidData;
  output = cell(jump, column, lane, byte, family, polIndex);
  return IcmStatus::Okay;
}

IcmStatus prepareIcmJumpColumn(const IcmJump& jump, uint8_t column,
                              IcmJumpFamily family, size_t polIndex,
                              IcmJumpColumn& output) {
  if (!validFamily(jump, column, 0, family, polIndex) ||
      !outputAvoids(&output, sizeof(output), &jump, sizeof(jump)) ||
      !outputAvoids(&output, sizeof(output), jump.polMasks.data, jump.polMasks.count * 2))
    return IcmStatus::InvalidData;
  IcmJumpColumn result;
  result.repeat = jump.repeat;
  for (uint8_t lane = 0; lane < jump.repeat; ++lane)
    for (unsigned bit = 0; bit < 8; ++bit)
      result.words[lane][bit] = cell(jump, column, lane, uint8_t(0x80u >> bit), family, polIndex);
  output = result;
  return IcmStatus::Okay;
}

IcmStatus exportIcmJump(const IcmJump& jump, uint16_t* output, size_t outputCells) {
  IcmJumpSizing sizing;
  if (measureIcmJump(jump, sizing) != IcmStatus::Okay || !output ||
      reinterpret_cast<uintptr_t>(output) % alignof(uint16_t))
    return IcmStatus::InvalidData;
  if (outputCells < sizing.totalCells) return IcmStatus::OutputTooSmall;
  if (!outputAvoids(output, sizing.totalBytes, &jump, sizeof(jump)) ||
      !outputAvoids(output, sizing.totalBytes, jump.polMasks.data, jump.polMasks.count * 2))
    return IcmStatus::InvalidData;
  for (size_t family = 0; family < jump.polMasks.count * 2 + 1; ++family) {
    const IcmJumpFamily kind = family == 0 ? IcmJumpFamily::Normal :
        (family <= jump.polMasks.count ? IcmJumpFamily::FirstPol : IcmJumpFamily::SecondPol);
    const size_t index = family == 0 ? 0 :
        (family - 1) % jump.polMasks.count;
    for (uint8_t column = 0; column < jump.columns; ++column)
      for (uint8_t lane = 0; lane < jump.repeat; ++lane)
        for (unsigned byte = 0; byte < 256; ++byte)
          *output++ = cell(jump, column, lane, uint8_t(byte), kind, index);
  }
  return IcmStatus::Okay;
}

IcmStatus renderIcmRaster(const IcmRasterProgram& program, const uint8_t* input,
                         size_t inputBytes, uint32_t inputLength, uint8_t* output,
                         size_t outputBytes, uint32_t& written) {
  if (!validFamily(program.jump, program.column, 0, program.family, program.polIndex) ||
      uint8_t(program.mask) > uint8_t(IcmRasterMask::DoubleDisPol) ||
      inputLength > uint32_t(std::numeric_limits<int32_t>::max()))
    return IcmStatus::InvalidData;
  const uint64_t groups = (uint64_t(inputLength) + program.jump.repeat - 1) / program.jump.repeat;
  const uint64_t required = groups * program.jump.repeat;
  if (required > std::numeric_limits<size_t>::max() || (required && !input) || !output)
    return IcmStatus::InvalidData;
  if (inputBytes < required || outputBytes < groups + 1) return IcmStatus::OutputTooSmall;
  const bool first = program.mask == IcmRasterMask::DisPol ||
                     program.mask == IcmRasterMask::DoubleDisPol;
  const bool second = program.mask == IcmRasterMask::DoubleDisPol;
  if ((first && (!program.first.data || program.first.bytes < 64 || program.firstPhase > 63)) ||
      (second && (!program.second.data || program.second.bytes < 64 || program.secondPhase > 63)))
    return IcmStatus::InvalidData;
  const size_t produced = size_t(groups) + 1;
  if (!outputAvoids(output, produced, input, size_t(required)) ||
      !outputAvoids(output, produced, &program, sizeof(program)) ||
      !outputAvoids(output, produced, program.jump.polMasks.data, program.jump.polMasks.count * 2) ||
      !outputAvoids(output, produced, program.first.data, first ? 64 : 0) ||
      !outputAvoids(output, produced, program.second.data, second ? 64 : 0) ||
      !outputAvoids(&written, sizeof(written), output, produced) ||
      !outputAvoids(&written, sizeof(written), input, size_t(required)) ||
      !outputAvoids(&written, sizeof(written), &program, sizeof(program)) ||
      !outputAvoids(&written, sizeof(written), program.jump.polMasks.data, program.jump.polMasks.count * 2) ||
      !outputAvoids(&written, sizeof(written), program.first.data, first ? 64 : 0) ||
      !outputAvoids(&written, sizeof(written), program.second.data, second ? 64 : 0))
    return IcmStatus::InvalidData;
  IcmJumpColumn column;
  const auto status = prepareIcmJumpColumn(program.jump, program.column, program.family,
                                          program.polIndex, column);
  if (status != IcmStatus::Okay) return status;
  uint8_t carry = 0;
  output[0] = 0;
  for (size_t group = 0; group < size_t(groups); ++group) {
    uint16_t value = 0;
    for (uint8_t lane = 0; lane < program.jump.repeat; ++lane)
      value |= coefficientWord(column, lane, input[group * program.jump.repeat + lane]);
    uint8_t high = uint8_t(value >> 8), low = uint8_t(value);
    if (first) {
      high &= program.first.data[(size_t(program.firstPhase) + group) % 64];
      low &= program.first.data[(size_t(program.firstPhase) + group + 1) % 64];
    }
    if (second) {
      high &= program.second.data[(size_t(program.secondPhase) + group) % 64];
      low &= program.second.data[(size_t(program.secondPhase) + group + 1) % 64];
    }
    if (program.mask == IcmRasterMask::ConstantPolPol) {
      high &= program.constantMask;
      low &= program.constantMask;
    }
    output[group] = high | carry;
    carry = low;
    output[group + 1] = carry;
  }
  written = uint32_t(produced);
  return IcmStatus::Okay;
}

IcmStatus generateIcmPolPattern(const PackedIcmModel& model, uint8_t unitIndex,
                               uint32_t phase, uint32_t head, bool complement,
                               uint8_t* output, size_t outputBytes) {
  if (unitIndex >= model.unitCount || model.unitCount > 16 || !output)
    return IcmStatus::InvalidData;
  const auto& unit = model.units[unitIndex];
  if (!(unit.flags & 3)) return IcmStatus::Unsupported;
  const auto& kernels = model.globalTables[0];
  const auto& rotations = model.globalTables[unit.flags & 1 ? 3 : 4];
  const auto& heads = model.globalTables[5];
  if (unit.period <= 0 || phase >= uint32_t(unit.period) ||
      !unit.positions.data || unit.positions.count < uint32_t(unit.period) ||
      unit.positions.count > 32767 || !kernels.data || !kernels.bytes ||
      kernels.bytes % 8 || kernels.bytes > 32767u * 4u ||
      !rotations.data || !rotations.bytes || rotations.bytes > 32767 ||
      !heads.data || !heads.bytes || heads.bytes > 32767 || head >= heads.bytes)
    return IcmStatus::InvalidData;
  if (outputBytes < 64) return IcmStatus::OutputTooSmall;
  if (!outputAvoids(output, 64, &model, sizeof(model)) ||
      !outputAvoids(output, 64, kernels.data, kernels.bytes) ||
      !outputAvoids(output, 64, rotations.data, rotations.bytes) ||
      !outputAvoids(output, 64, heads.data, heads.bytes) ||
      !outputAvoids(output, 64, unit.positions.data, unit.positions.count * 2))
    return IcmStatus::InvalidData;
  const int16_t kernel = word(unit.positions.data + size_t(phase) * 2);
  if (kernel < 0 || size_t(kernel) >= kernels.bytes / 8)
    return IcmStatus::InvalidData;
  uint32_t first = dword(kernels.data + size_t(kernel) * 8);
  uint32_t second = dword(kernels.data + size_t(kernel) * 8 + 4);
  const int32_t scale = 2 - int32_t(unit.flags & 1);
  uint8_t result[64];
  for (size_t packet = 0; packet < 8; ++packet) {
    // Native generation advances once more between consecutive kernel phases.
    const size_t rotationIndex = (size_t(phase) * 9 + packet) % rotations.bytes;
    int32_t rotation = scale * (signedByte(heads.data[head]) +
        signedByte(rotations.data[rotationIndex])) % 64;
    if (rotation > 31) {
      rotation -= 32;
    } else {
      const uint32_t temporary = first;
      first = second;
      second = temporary;
    }
    if (rotation) {
      const uint32_t left = uint32_t(32 - rotation) & 31u;
      const uint32_t right = uint32_t(rotation) & 31u;
      const uint32_t temporary = first << left;
      first = (second << left) | (first >> right);
      second = temporary | (second >> right);
    }
    for (unsigned byte = 0; byte < 4; ++byte) {
      const unsigned shift = (3 - byte) * 8;
      result[packet * 8 + byte] = uint8_t(second >> shift) ^ (complement ? 255u : 0u);
      result[packet * 8 + 4 + byte] = uint8_t(first >> shift) ^ (complement ? 255u : 0u);
    }
    const uint32_t temporary = first;
    first = second;
    second = temporary;
  }
  std::memcpy(output, result, sizeof(result));
  return IcmStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
