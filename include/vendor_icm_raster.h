#pragma once

#include "vendor_icm_output.h"

namespace l310 {
namespace vendor {

struct IcmChannelSchedule {
  WeaveSchedule schedule;
  int16_t nozzles = 0;
  int16_t pitch = 1;
  int16_t indexNozzle = 0;
  int32_t vertical = 0;
};

struct IcmWeaveRuntime {
  int16_t maximumNozzle = 0;
  int16_t currentIndex = 0;
  int16_t pitch = 1;
  int32_t vertical = 0;
  int16_t offsets[16] = {};
  int16_t indexNozzles[16] = {};
  bool blankLayer = false;
};

struct IcmNormalHooks {
  void* context = nullptr;
  uint32_t (*schedule)(void*, uint8_t, IcmChannelSchedule&) = nullptr;
  uint32_t (*next)(void*, int32_t&, bool&) = nullptr;
  void (*endPage)(void*) = nullptr;
  uint32_t (*runtime)(void*, IcmWeaveRuntime&) = nullptr;
  uint32_t (*change)(void*, uint32_t, int32_t, int32_t&) = nullptr;
  void (*clip)(void*, int32_t, int32_t) = nullptr;
  void (*option)(void*, uint16_t, bool) = nullptr;
  uint32_t (*autoBottomRange)(void*, int32_t&, int32_t&, int16_t) = nullptr;
};

struct IcmPolControl {
  int16_t channel = 0;
  int32_t monoRun = 0;
  int32_t lastPosition = 0;
  int32_t headMovement = 0;
  int16_t bandRows = 0;
  int16_t bandTail = 0;
  uint32_t changeKind = 0;
  int32_t changePosition = INT32_MAX;
  int32_t foundPosition = 0;
  int32_t nextSearch = 0;
  bool delayedColor = false;
  const uint8_t* colors = nullptr;
  size_t colorBytes = 0;
};

struct IcmBlankControl {
  bool limited = false;
  int32_t limit = 0;
  int32_t position = 0;
  int32_t end = 0;
  int32_t minimumPosition = 0;
  bool pending = false;
};

struct IcmNormalRaster {
  IcmRasterOutput output;
  RasterBuffer* inputBuffer = nullptr;
  IcmHorizontal horizontal;
  IcmBufferingState page;
  IcmPolControl pol;
  IcmBlankControl blank;
  const uint8_t* colors = nullptr;
  size_t colorBytes = 0;
  uint32_t colorStride = 1;
  uint8_t channels = 0;
  int16_t expansionRow = 0;
  int32_t expansionPass = 0;
  int32_t declaredHeight = 0;
  int32_t bufferedRows = 0;
  int32_t acceptedRows = 0;
  int32_t nextInputRow = 0;
  bool terminal = false;
  bool transferPending = false;
  bool blankSkipping = false;
  bool autoBottom = false;
  bool heightChanged = false;
  bool specialColors = false;
  int32_t alternatePass = 0;
  int32_t alternatePosition = 0;
};

struct IcmRasterInput {
  const uint8_t* const* rows = nullptr;
  size_t rowCount = 0;
  size_t stride = 0;
  size_t rowBytes = 0;
  int32_t position = 0;
};

// Restores the complete ordinary per-channel raster pass, including blank
// bounds, vertical/horizontal framing, padding, RLE and nozzle dispatch.
// Schedule storage is borrowed only until the next callback. Callback/write
// failures retain the original partial output and state, not a rollback.
uint32_t outputIcmNormalPass(IcmNormalRaster& state, const IcmNormalHooks& hooks);

// Restores the general pass, including POL mono bands and nozzle stepping.
// Special-color scheduling, dynamic frequency correction and merged-channel
// assembly are unsupported.
uint32_t outputIcmGeneralPass(IcmNormalRaster& state, const IcmNormalHooks& hooks);

// Restores pass iteration, color/mono switching, blank skipping, auto-bottom,
// height-change notifications and alternate vertical units. Scheduler
// construction and transitions are supplied by the caller through hooks.
uint32_t drawIcmNormalRaster(IcmNormalRaster& state, const IcmNormalHooks& hooks);

// Restores the supported IRAC_DrawData and IRAC_EndPage lifecycle. These APIs
// own no allocations, scheduler, StartJob/StartPage or outer job commands.
// Continuous-height input grows by the original declared-page increment.
// Merged-channel input remains unsupported.
uint32_t drawIcmNormalData(IcmNormalRaster& state, const IcmNormalHooks& hooks,
                         const IcmRasterInput* input);
uint32_t endIcmNormalPage(IcmNormalRaster& state, const IcmNormalHooks& hooks);

}  // namespace vendor
}  // namespace l310
