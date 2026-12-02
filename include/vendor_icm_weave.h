#pragma once

#include "vendor_icm_raster.h"
#include "vendor_weave.h"

namespace l310 {
namespace vendor {

struct IcmLayeredWeave {
  const PackedWeaveModel* model = nullptr;
  LayeredWeaveRuntime runtime;
  WeaveFooterCell* footer = nullptr;
  size_t footerCells = 0;
  WeaveFooterCell* scratch = nullptr;
  size_t scratchCells = 0;
  WeaveSchedule schedule;

  IcmLayeredWeave() {
    schedule.direction = 0;
    schedule.index = 0;
    schedule.secondaryIndex = 0;
  }
};

// Binds the independently constructed runtime to the ICM raster lifecycle.
// All storage is caller-owned. Reserve enough footer/scratch/nozzle space for
// every requested transition. Callback failures retain any earlier emitted passes.
// A missing mode invalidates the binding, matching native free-before-select.
// EndPage invalidates the binding without freeing or clearing caller storage.
IcmNormalHooks layeredIcmWeaveHooks(IcmLayeredWeave& context);

}  // namespace vendor
}  // namespace l310
