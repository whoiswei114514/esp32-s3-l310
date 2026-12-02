#include "vendor_framing.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {
bool overlap(const void* first, size_t firstBytes, const void* second, size_t secondBytes) {
  if (!firstBytes || !secondBytes) return false;
  const auto a = reinterpret_cast<uintptr_t>(first);
  const auto b = reinterpret_cast<uintptr_t>(second);
  return a <= b ? b - a < firstBytes : a - b < secondBytes;
}

int32_t fromBits(uint32_t value) {
  int32_t result;
  std::memcpy(&result, &value, sizeof(result));
  return result;
}
void put16(uint8_t* bytes, uint32_t value) {
  bytes[0] = uint8_t(value);
  bytes[1] = uint8_t(value >> 8);
}
void put32(uint8_t* bytes, uint32_t value) {
  put16(bytes, value);
  put16(bytes + 2, value >> 16);
}

size_t run(const uint8_t* input, size_t offset, size_t remaining) {
  const size_t limit = std::min<size_t>(remaining, 128);
  size_t length = 1;
  while (length < limit && input[offset + length] == input[offset]) ++length;
  return length;
}

uint32_t rle(const uint8_t* input, size_t bytes, int parameter, uint8_t* output) {
  const size_t threshold = size_t(parameter < 0 ? -parameter : parameter);
  size_t offset = 0, length = 0, carriedRun = 0;
  while (bytes - offset >= threshold) {
    if (!carriedRun) carriedRun = run(input, offset, bytes - offset);
    if (carriedRun >= threshold) {
      if (output) {
        output[length] = uint8_t(1u - unsigned(carriedRun));
        output[length + 1] = input[offset];
      }
      length += 2;
      offset += carriedRun;
      carriedRun = 0;
    } else {
      size_t literal = parameter > 0 ? threshold : carriedRun;
      while (bytes - offset != literal) {
        carriedRun = run(input, offset + literal, bytes - offset - literal);
        if (carriedRun >= threshold) break;
        literal += carriedRun;
        if (literal >= 128) {
          carriedRun = literal - 127;
          literal = 127;
          break;
        }
      }
      if (output) {
        output[length] = uint8_t(literal - 1);
        std::memcpy(output + length + 1, input + offset, literal);
      }
      length += literal + 1;
      offset += literal;
    }
  }
  if (bytes != offset) {
    if (output) {
      output[length] = uint8_t(bytes - offset - 1);
      std::memcpy(output + length + 1, input + offset, bytes - offset);
    }
    length += bytes - offset + 1;
  }
  return uint32_t(length);
}

bool validRle(const uint8_t* input, size_t bytes) {
  return (!bytes || input) && bytes <= size_t(std::numeric_limits<int32_t>::max()) / 2;
}
bool validModel(const PackedEscModel& model) {
  return model.commands.data && model.commands.bytes == 255 && model.commandMode <= 255 &&
      model.parameters[1] && model.parameters[2] &&
      model.additionalSources.bytes <= 32767 &&
      model.additionalSources.bytes == model.additionalDestinations.bytes &&
      (!model.additionalSources.bytes ||
       (model.additionalSources.data && model.additionalDestinations.data));
}
int8_t compressionParameter(const EscFraming& state) {
  return int8_t(state.model->extraKind < 128 ? int(state.model->extraKind)
                                           : int(state.model->extraKind) - 256);
}
EscStatus send(EscFraming& state, const uint8_t* bytes, size_t length, bool force,
               EscStatus failed) {
  if (!state.model || !state.write) return EscStatus::InvalidData;
  return state.write(state.context, bytes, length, force) ? EscStatus::Okay : failed;
}
}  // namespace

EscStatus measureEscRle(const uint8_t* input, size_t inputBytes, int8_t parameter,
                        uint32_t& outputBytes) {
  if (!validRle(input, inputBytes)) return EscStatus::InvalidData;
  outputBytes = parameter ? rle(input, inputBytes, parameter, nullptr) : uint32_t(INT32_MAX);
  return EscStatus::Okay;
}

EscStatus encodeEscRle(const uint8_t* input, size_t inputBytes, int8_t parameter,
                       uint8_t* output, size_t outputBytes, uint32_t& written) {
  if (!parameter || !validRle(input, inputBytes) ||
      overlap(input, inputBytes, output, outputBytes)) return EscStatus::InvalidData;
  const uint32_t needed = rle(input, inputBytes, parameter, nullptr);
  if (needed > outputBytes || (needed && !output)) return EscStatus::OutputTooSmall;
  written = rle(input, inputBytes, parameter, output);
  return EscStatus::Okay;
}

EscStatus initializeEscFraming(const PackedEscModel& model, uint8_t depth,
                               uint32_t maximumInputBytes, EscWrite write, void* context,
                               uint8_t* scratch, size_t scratchBytes,
                               uint8_t* cached, size_t cachedBytes, EscFraming& output) {
  if (!validModel(model) || !write || maximumInputBytes > 32767 ||
      overlap(scratch, scratchBytes, cached, cachedBytes)) return EscStatus::InvalidData;
  const size_t required = size_t(maximumInputBytes) * 2;
  if (scratchBytes < required || cachedBytes < required ||
      (required && (!scratch || !cached))) return EscStatus::OutputTooSmall;
  EscFraming state;
  state.model = &model;
  state.depth = depth;
  state.write = write;
  state.context = context;
  state.scratch = scratch;
  state.scratchBytes = scratchBytes;
  state.cached = cached;
  state.cachedBytes = cachedBytes;
  state.maximumInputBytes = maximumInputBytes;
  state.inputBytes = maximumInputBytes;
  output = state;
  return EscStatus::Okay;
}

void startEscPage(EscFraming& state, int32_t vertical) {
  state.currentVertical = vertical;
  state.accumulatedVertical = 0;
}
void accumulateEscVertical(EscFraming& state, int32_t movement) {
  state.accumulatedVertical = fromBits(uint32_t(state.accumulatedVertical) + uint32_t(movement));
}
void changeEscHeadPosition(EscFraming& state, int32_t movement) {
  state.currentVertical = fromBits(uint32_t(state.currentVertical) + uint32_t(movement));
}

EscStatus sendEscVertical(EscFraming& state, int32_t vertical) {
  uint32_t movement = uint32_t(state.accumulatedVertical);
  if (movement) {
    // EPC consumes accumulated movement even when the output callback fails.
    state.accumulatedVertical = 0;
  } else {
    movement = uint32_t(vertical) - uint32_t(state.currentVertical);
    if (!movement) return EscStatus::Okay;
  }
  uint8_t command[] = {0x1b, '(', 'v', 4, 0, 0, 0, 0, 0};
  put32(command + 5, movement);
  const auto status = send(state, command, sizeof(command), false, EscStatus::VerticalPositionFailed);
  if (status == EscStatus::Okay) state.currentVertical = vertical;
  return status;
}
EscStatus sendEscVerticalZero(EscFraming& state) {
  const uint8_t command[] = {0x1b, '(', 'v', 4, 0, 0, 0, 0, 0};
  return send(state, command, sizeof(command), false, EscStatus::VerticalZeroFailed);
}
EscStatus sendEscHorizontal(EscFraming& state, int32_t horizontal) {
  if (horizontal < 0) return EscStatus::InvalidHorizontalPosition;
  if (!horizontal) return EscStatus::Okay;
  uint8_t command[] = {0x1b, '(', '$', 4, 0, 0, 0, 0, 0};
  put32(command + 5, uint32_t(horizontal));
  return send(state, command, sizeof(command), false, EscStatus::HorizontalPositionFailed);
}
EscStatus sendEscTransferComplete(EscFraming& state, int32_t vertical) {
  const auto status = sendEscVertical(state, vertical);
  if (status != EscStatus::Okay) return status;
  const uint8_t command[] = {0x1b, '(', 'd', 1, 0, 0};
  return send(state, command, sizeof(command), true, EscStatus::TransferCompleteFailed);
}
EscStatus sendEscDirection(EscFraming& state, uint8_t direction) {
  const uint8_t command[] = {0x1b, 'U', direction};
  return send(state, command, sizeof(command), false, EscStatus::DirectionFailed);
}
EscStatus sendEscCarriageReturn(EscFraming& state) {
  const uint8_t command[] = {0x0d};
  return send(state, command, sizeof(command), true, EscStatus::CarriageReturnFailed);
}
EscStatus sendEscColorSelection(EscFraming& state, uint8_t mode) {
  const uint8_t command[] = {0x1b, '(', 'K', 2, 0, 0, mode};
  return send(state, command, sizeof(command), false, EscStatus::ColorSelectionFailed);
}

EscStatus sendEscInitialize(EscFraming& state, int32_t vertical, bool transferComplete) {
  if (!state.model || !validModel(*state.model)) return EscStatus::InvalidData;
  const auto& model = *state.model;
  uint8_t units[] = {0x1b, '(', 'D', 4, 0, 0, 0, 0, 0};
  put16(units + 5, uint32_t(model.parameters[0]));
  units[7] = uint8_t(int32_t(model.parameters[0]) / model.parameters[2]);
  units[8] = uint8_t(int32_t(model.parameters[0]) / model.parameters[1]);
  auto status = send(state, units, sizeof(units), false, EscStatus::InitializeUnitsFailed);
  if (status != EscStatus::Okay) return status;
  const uint8_t raster[] = {0x1b, '(', 'm', 1, 0, model.rasterKind};
  status = send(state, raster, sizeof(raster), false, EscStatus::InitializeRasterModeFailed);
  if (status != EscStatus::Okay) return status;
  if (model.commandMode > 0) {
    uint8_t extra[] = {0x1b, '(', 'f', 0, 0, 1};
    put16(extra + 3, uint32_t(model.commandMode) + 1);
    status = send(state, extra, sizeof(extra), false, EscStatus::InitializeExtraHeaderFailed);
    if (status != EscStatus::Okay) return status;
    status = send(state, model.commands.data, size_t(model.commandMode), false,
                  EscStatus::InitializeExtraDataFailed);
    if (status != EscStatus::Okay) return status;
  }
  const uint8_t mode[] = {0x1b, '(', 'e', 2, 0, 0, model.commandKind};
  status = send(state, mode, sizeof(mode), false, EscStatus::InitializeCommandModeFailed);
  if (status != EscStatus::Okay || !transferComplete) return status;
  return sendEscTransferComplete(state, vertical);
}

EscStatus sendEscRasterHeader(EscFraming& state, const EscRasterDescriptor& descriptor,
                              const uint8_t* input, size_t inputBytes) {
  if (!state.model || !validModel(*state.model)) return EscStatus::InvalidData;
  if (descriptor.length < 0 || descriptor.length > 32767 ||
      descriptor.rows < 0 || descriptor.rows > 32767) return EscStatus::InvalidRasterDimensions;
  const auto length = uint32_t(descriptor.length);
  if (length > state.maximumInputBytes) return EscStatus::OutputTooSmall;
  uint8_t color = descriptor.color, depth = state.depth;
  const auto& model = *state.model;
  for (size_t index = 0; index < model.additionalSources.bytes; ++index) {
    if (model.additionalSources.data[index] == color) {
      color = model.additionalDestinations.data[index];
      depth = 3;
      break;
    }
  }
  const uint8_t compression = model.extraKind ? descriptor.compression : uint8_t(0);
  uint32_t encoded = 0;
  if (compression) {
    if (inputBytes < length) return EscStatus::InvalidData;
    const auto status = encodeEscRle(input, length, compressionParameter(state),
                                    state.cached, state.cachedBytes, encoded);
    if (status != EscStatus::Okay) return status;
  }
  uint8_t command[] = {0x1b, 'i', color, uint8_t(compression ? 1 : 0), depth, 0, 0, 0, 0};
  put16(command + 5, length);
  put16(command + 7, uint32_t(descriptor.rows));
  state.compression = compression;
  state.inputBytes = length;
  if (compression) state.cachedOutputBytes = encoded;
  return send(state, command, sizeof(command), false, EscStatus::RasterHeaderFailed);
}

EscStatus sendEscRasterData(EscFraming& state, const uint8_t* input, size_t inputBytes,
                            bool reuseCached) {
  if (!state.model) return EscStatus::InvalidData;
  if (state.compression && reuseCached) {
    if (state.cachedOutputBytes > state.cachedBytes ||
        (state.cachedOutputBytes && !state.cached)) return EscStatus::InvalidData;
    return send(state, state.cached, state.cachedOutputBytes, false, EscStatus::RasterDataFailed);
  }
  if (inputBytes < state.inputBytes || (state.inputBytes && !input)) return EscStatus::InvalidData;
  if (!state.compression)
    return send(state, input, state.inputBytes, false, EscStatus::RasterDataFailed);
  uint32_t encoded = 0;
  const auto status = encodeEscRle(input, state.inputBytes, compressionParameter(state),
                                  state.scratch, state.scratchBytes, encoded);
  if (status != EscStatus::Okay) return status;
  return send(state, state.scratch, encoded, false, EscStatus::RasterDataFailed);
}

}  // namespace vendor
}  // namespace l310
