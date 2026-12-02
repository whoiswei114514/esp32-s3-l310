#pragma once

#include "vendor_model.h"

namespace l310 {
namespace vendor {

enum class IcmStatus : uint32_t {
  Okay = 0,
  InvalidData = 0x10000,
  OutputTooSmall = 0x10001,
  Unsupported = 0x10002,
};

struct IcmHorizontal {
  int32_t origin = 0;
  int32_t alignment = 0;
  int32_t pitch = 0;
  uint8_t repeat = 1;
  int32_t sourceOffset = 0;
  int32_t sourceBytes = 0;
};

struct IcmJump {
  uint8_t repeat = 1;
  uint8_t depth = 1;
  uint8_t columns = 1;
  uint8_t fraction = 0;
  WeaveWords polMasks;
};

enum class IcmJumpFamily : uint8_t { Normal = 0, FirstPol = 1, SecondPol = 2 };

struct IcmJumpSizing {
  uint32_t familyCells = 0;
  uint32_t totalCells = 0;
  uint32_t totalBytes = 0;
};

// Each source bit has one derived output word. Rendering needs at most this
// 256-byte coefficient block, rather than a captured/native dense jump table.
struct IcmJumpColumn {
  uint16_t words[16][8] = {};
  uint8_t repeat = 1;
};

enum class IcmRasterMask : uint8_t {
  Normal = 0,
  DisPol = 1,
  ConstantPolPol = 2,
  DoubleDisPol = 3,
};

struct IcmRasterProgram {
  IcmJump jump;
  uint8_t column = 0;
  IcmJumpFamily family = IcmJumpFamily::Normal;
  size_t polIndex = 0;
  IcmRasterMask mask = IcmRasterMask::Normal;
  ModelResourceBytes first;
  ModelResourceBytes second;
  uint8_t firstPhase = 0;
  uint8_t secondPhase = 0;
  uint8_t constantMask = 255;
};

IcmStatus calculateIcmHorizontal(const PackedIcmModel& model, int16_t expansionRow,
                                 int32_t horizontal, int32_t leading, int32_t trailing,
                                 IcmHorizontal& state, int32_t& output);
IcmStatus getIcmDisPolPosition(const PackedIcmModel& model, int16_t nozzle,
                             int32_t pass, int16_t& output);
IcmStatus measureIcmJump(const IcmJump& jump, IcmJumpSizing& output);
IcmStatus icmJumpCell(const IcmJump& jump, uint8_t column, uint8_t lane, uint8_t byte,
                      IcmJumpFamily family, size_t polIndex, uint16_t& output);
IcmStatus prepareIcmJumpColumn(const IcmJump& jump, uint8_t column,
                              IcmJumpFamily family, size_t polIndex,
                              IcmJumpColumn& output);
// Diagnostic dense export only; embedded rendering uses prepareIcmJumpColumn.
IcmStatus exportIcmJump(const IcmJump& jump, uint16_t* output, size_t outputCells);
IcmStatus renderIcmRaster(const IcmRasterProgram& program, const uint8_t* input,
                         size_t inputBytes, uint32_t inputLength, uint8_t* output,
                         size_t outputBytes, uint32_t& written);
// Restores the original two-word/64-byte pattern generation for flags 1/2.
// Other pattern families are explicitly unsupported.
IcmStatus generateIcmPolPattern(const PackedIcmModel& model, uint8_t unitIndex,
                               uint32_t phase, uint32_t head, bool complement,
                               uint8_t* output, size_t outputBytes);

}  // namespace vendor
}  // namespace l310
