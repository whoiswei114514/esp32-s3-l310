#pragma once

#include "vendor_framing.h"
#include "vendor_icm_dispatch.h"
#include "vendor_raster_buffer.h"

namespace l310 {
namespace vendor {

struct IcmColorCursor {
  const uint8_t* colors = nullptr;
  size_t count = 0;
  size_t index = 0;
};

struct IcmRasterCommand {
  int16_t clipBegin = 0;
  int16_t clipEnd = 0;
  int32_t horizontal = 0;
  int32_t begin = 0;
  int32_t end = 0;
  int16_t nozzlePitch = 1;
  uint8_t plane = 0;
};

struct IcmRasterOutput {
  const PackedIcmModel* model = nullptr;
  IcmJump jump;
  IcmDisPolState dis;
  IcmUnitRemap remap;
  const RasterBuffer* buffer = nullptr;
  EscFraming* framing = nullptr;
  uint8_t* raster = nullptr;
  size_t rasterBytes = 0;
  const uint8_t* blank = nullptr;
  size_t blankBytes = 0;
  int32_t sourceOffset = 0;
  uint32_t sourceBytes = 0;
  int16_t nozzleStep = 1;
  IcmRasterDispatch dispatch;
  uint8_t pattern[64] = {};
};

// Restores the original raw-row RLE decision, including blank-row reuse.
// No rendering or printer writes occur; rejected calls leave output unchanged.
IcmStatus chooseIcmRasterCompression(const IcmRasterOutput& state,
                                    const WeaveSchedule& schedule,
                                    int16_t nozzles, int16_t nozzlePitch,
                                    uint8_t plane, bool& uncompressed);

// Restores the raster command loop: horizontal/header, selected or blank rows,
// and carriage return. Returns original EPC errors unchanged, or IcmStatus
// validation errors. Extra-color lists are supported; dynamic correction of
// the selected correction channel remains explicitly unsupported.
// Invalid inputs are rejected before any write. A write failure preserves
// native partial state and leaves the color cursor at its original position.
uint32_t outputIcmRasterCommand(IcmRasterOutput& state, const WeaveSchedule& schedule,
                                const IcmRasterCommand& command,
                                EscRasterDescriptor& descriptor, IcmColorCursor& colors);

}  // namespace vendor
}  // namespace l310
