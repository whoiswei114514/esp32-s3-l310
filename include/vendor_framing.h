#pragma once

#include "vendor_model.h"

namespace l310 {
namespace vendor {

enum class EscStatus : uint32_t {
  Okay = 0,
  InvalidHorizontalPosition = 317,
  InvalidRasterDimensions = 318,
  InitializeUnitsFailed = 331,
  InitializeRasterModeFailed = 332,
  InitializeExtraHeaderFailed = 333,
  InitializeExtraDataFailed = 334,
  VerticalPositionFailed = 335,
  HorizontalPositionFailed = 336,
  RasterHeaderFailed = 337,
  RasterDataFailed = 338,
  CarriageReturnFailed = 339,
  DirectionFailed = 340,
  InitializeCommandModeFailed = 341,
  TransferCompleteFailed = 342,
  ColorSelectionFailed = 343,
  VerticalZeroFailed = 344,
  InvalidData = 0x10000,
  OutputTooSmall = 0x10001,
};

using EscWrite = bool (*)(void* context, const uint8_t* bytes, size_t length, bool force);

struct EscRasterDescriptor {
  uint8_t color = 0;
  int32_t length = 0;
  int32_t rows = 0;
  uint8_t compression = 0;
};

struct EscFraming {
  const PackedEscModel* model = nullptr;
  uint8_t depth = 0;
  EscWrite write = nullptr;
  void* context = nullptr;
  uint8_t* scratch = nullptr;
  size_t scratchBytes = 0;
  uint8_t* cached = nullptr;
  size_t cachedBytes = 0;
  uint32_t maximumInputBytes = 0;
  int32_t currentVertical = 0;
  int32_t accumulatedVertical = 0;
  uint32_t inputBytes = 0;
  uint8_t compression = 0;
  uint32_t cachedOutputBytes = 0;
};

// Signed EPC compression parameters select the original plus/minus literal
// policy. Both functions are bounded; rejected inputs leave output unchanged.
EscStatus measureEscRle(const uint8_t* input, size_t inputBytes, int8_t parameter,
                        uint32_t& outputBytes);
EscStatus encodeEscRle(const uint8_t* input, size_t inputBytes, int8_t parameter,
                       uint8_t* output, size_t outputBytes, uint32_t& written);

// Caller owns the resource and two buffers, each at least twice the maximum
// input length. No dense tables, native functions or allocations are required.
EscStatus initializeEscFraming(const PackedEscModel& model, uint8_t depth,
                               uint32_t maximumInputBytes, EscWrite write, void* context,
                               uint8_t* scratch, size_t scratchBytes,
                               uint8_t* cached, size_t cachedBytes, EscFraming& output);
void startEscPage(EscFraming& state, int32_t vertical);
void accumulateEscVertical(EscFraming& state, int32_t movement);
void changeEscHeadPosition(EscFraming& state, int32_t movement);
EscStatus sendEscInitialize(EscFraming& state, int32_t vertical, bool transferComplete);
EscStatus sendEscVertical(EscFraming& state, int32_t vertical);
EscStatus sendEscVerticalZero(EscFraming& state);
EscStatus sendEscHorizontal(EscFraming& state, int32_t horizontal);
EscStatus sendEscTransferComplete(EscFraming& state, int32_t vertical);
EscStatus sendEscDirection(EscFraming& state, uint8_t direction);
EscStatus sendEscCarriageReturn(EscFraming& state);
EscStatus sendEscColorSelection(EscFraming& state, uint8_t mode);
EscStatus sendEscRasterHeader(EscFraming& state, const EscRasterDescriptor& descriptor,
                              const uint8_t* input, size_t inputBytes);
EscStatus sendEscRasterData(EscFraming& state, const uint8_t* input, size_t inputBytes,
                            bool reuseCached);

}  // namespace vendor
}  // namespace l310
