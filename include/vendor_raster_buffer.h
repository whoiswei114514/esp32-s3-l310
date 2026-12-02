#pragma once

#include <cstddef>
#include <cstdint>

namespace l310 {
namespace vendor {

enum class RasterBufferStatus : uint32_t {
  Okay = 0,
  InvalidData = 0x10000,
  StorageTooSmall = 0x10001,
};

struct RasterBufferSizing {
  uint32_t planeBytes = 0;
  uint32_t rasterBytes = 0;
  uint32_t boundCells = 0;
  uint32_t maskCells = 0;
  uint32_t storageBytes = 0;
};

struct RasterBufferPlane {
  uint8_t* raster = nullptr;
  size_t rasterBytes = 0;
  int32_t* leading = nullptr;
  int32_t* trailing = nullptr;
  size_t boundCells = 0;
};

struct RasterBuffer {
  RasterBufferPlane planes[16];
  uint16_t* masks = nullptr;
  size_t maskCells = 0;
  uint32_t slots = 0;
  uint32_t pitch = 0;
  uint32_t rowBytes = 0;
  uint8_t planeCount = 0;
  int32_t left = 0;
  int32_t right = 0;
  uint16_t colorMask = 0;
  uint8_t selectedOnly = 0;
  uint16_t selection = 0;
  int32_t monoRun = 0;
  bool pageStarted = false;
};

enum class RasterSearch : uint8_t {
  Any = 0,
  ColorVertical = 1,
  ColorHorizontal = 2,
  MonoVertical = 3,
  MonoHorizontal = 4,
};

struct RasterFrequencyScan {
  int32_t row = 0;
  int32_t column = 0;
  int32_t step = 1;
  int16_t minimum = 0;
  int16_t begin = 0;
  int16_t end = 0;
  uint8_t depth = 1;
  uint8_t plane = 0;
};

// Storage is caller-owned. Initialization and page start do not invent blank
// masks or bounds for rows that have not been supplied by the caller.
RasterBufferStatus measureRasterBuffer(uint32_t slots, uint32_t pitch, uint8_t planeCount,
                                      RasterBufferSizing& output);
RasterBufferStatus initializeRasterBuffer(uint32_t slots, uint32_t pitch, uint8_t planeCount,
                                         const RasterBufferPlane* planes, size_t planesCount,
                                         uint16_t* masks, size_t maskCells,
                                         RasterBuffer& output);
RasterBufferStatus startRasterBuffer(RasterBuffer& state, uint32_t rowBytes, int32_t left,
                                    uint8_t selectedOnly, uint16_t selection,
                                    uint16_t colorMask, int32_t monoRun);
RasterBufferStatus setRasterBufferRow(RasterBuffer& state, int32_t row, size_t inputStride,
                                     const uint8_t* input, size_t inputBytes,
                                     uint16_t& outputMask);
RasterBufferStatus setRasterBufferBlank(RasterBuffer& state, int32_t row);
RasterBufferStatus getRasterBufferRow(const RasterBuffer& state, int32_t row, uint8_t plane,
                                     const uint8_t*& output);
RasterBufferStatus getRasterBufferSpaces(const RasterBuffer& state, int32_t row,
                                        uint8_t plane, bool& present,
                                        int32_t& leading, int32_t& trailing);
RasterBufferStatus searchRasterBuffer(const RasterBuffer& state, RasterSearch kind,
                                     int32_t start, int32_t count, int32_t segment,
                                     int32_t pitch, int32_t& output);
RasterBufferStatus countRasterBufferBlank(const RasterBuffer& state, int32_t start,
                                         int32_t count, uint8_t plane, uint32_t& output);
RasterBufferStatus countRasterBufferDots(const RasterBuffer& state,
                                        const RasterFrequencyScan& scan,
                                        uint32_t* counts, size_t countCells,
                                        int16_t& output);

}  // namespace vendor
}  // namespace l310
