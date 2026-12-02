#pragma once

#include "vendor_model.h"

namespace l310 {
namespace vendor {

struct WeaveFooterCell {
  int16_t first = 0;
  int16_t last = 0;
  int8_t horizontal = 0;
  int8_t mask = 0;
};

struct WeaveLayerPlan {
  PackedWeaveLayer source;
  int32_t begin = 0;
  int32_t end = 0;
  int16_t cycle = 0;
  int16_t feedPhase = 0;
  int16_t horizontalPhase = 0;
  int16_t maskPhase = 0;
};

struct LayeredWeaveSizing {
  size_t footerCells = 0;
  size_t scratchCells = 0;
  int16_t nozzles = 0;
};

struct LayeredWeavePlan {
  PackedWeaveRule source;
  WeaveLayerPlan layers[16];
  int32_t height = 0;
  int32_t alignedBottom = 0;
  int16_t nozzles = 0;
  uint32_t headPasses = 0;
  uint32_t normalPasses = 0;
  uint32_t footerPasses = 0;
  uint32_t tailPasses = 0;
  const WeaveFooterCell* footer = nullptr;
  size_t footerCells = 0;
};

struct LayeredWeaveRuntime {
  WeavePage page;
  LayeredWeavePlan plan;
  WeaveCursor cursor;
  int32_t origin = 0;
  int32_t autoBottomHeight = 0;
  int32_t clipTop = 0;
  int32_t clipBottom = 0;
  uint16_t options = 0;
  uint8_t selection = 0;
  bool active = false;
};

enum class WeaveRangeStatus : uint8_t {
  Okay, InvalidData, MissingLayer, BeforeLayer, Exhausted
};

// Restores unadjusted type-0/1/2/3/4/5 CreateSchedule, including independently
// generated footer cells. Original packed resource words are borrowed; native
// generated tables are not inputs. Pages must be prepared through the supported
// non-special-color prepareWeavePage path; type-6/7/8 rules are rejected.
WeaveStatus measureLayeredWeave(const WeavePage& page, const PackedWeaveRule& rule,
                               LayeredWeaveSizing& output);
WeaveStatus buildLayeredWeave(const WeavePage& page, const PackedWeaveRule& rule,
                             WeaveFooterCell* footer, size_t footerCells,
                             WeaveFooterCell* scratch, size_t scratchCells,
                             LayeredWeavePlan& output);

// Restores supported GetSchedule and MLE clipping without native callbacks.
// Options bits 1 and 2 suppress the corresponding POL overlay. Inputs and
// schedule storage must not overlap; rejected calls leave output unchanged.
WeaveStatus layeredWeaveSchedule(const WeavePage& page, const LayeredWeavePlan& plan,
                                uint32_t index, size_t channel,
                                int32_t clipTop, int32_t clipBottom, uint16_t options,
                                WeaveSchedule& output);
WeaveStatus layeredWeaveNext(const WeavePage& page, const LayeredWeavePlan& plan,
                            int32_t clipTop, int32_t clipBottom, uint16_t options,
                            WeaveCursor& cursor, WeaveSchedule& output, bool& end);

// Restores ordinary table initialization after prepareWeavePage. The caller
// owns footer/scratch storage; no native allocation or scheduler is required.
WeaveStatus startLayeredWeave(const WeavePage& page, const PackedWeaveModel& model,
                             uint8_t selection, WeaveFooterCell* footer, size_t footerCells,
                             WeaveFooterCell* scratch, size_t scratchCells,
                             LayeredWeaveRuntime& output);

// Restores ordinary MLE_ChangeMicroWeaveLogic kinds -1/0/1/2/3. Kinds -1/3
// preserve the pass and origin; kinds 0/1/2 reset the pass. Construction resets
// clipBottom, preserving clipTop. A missing mode is Unsupported. Invalid input
// and insufficient storage are rejected before caller storage is written.
// If the preserved pass is beyond the newly trimmed footer, EndOfPage commits
// the new tables/runtime but leaves the returned schedule/position unchanged.
WeaveStatus measureLayeredWeaveChange(const PackedWeaveModel& model,
                                    const LayeredWeaveRuntime& runtime,
                                    int32_t kind, int32_t argument,
                                    LayeredWeaveSizing& output);
WeaveStatus changeLayeredWeave(const PackedWeaveModel& model, int32_t kind, int32_t argument,
                              WeaveFooterCell* footer, size_t footerCells,
                              WeaveFooterCell* scratch, size_t scratchCells,
                              LayeredWeaveRuntime& runtime, WeaveSchedule& output,
                              int32_t& position);

// Restores MLE_SetAutoBottomPageHeight from the original packed model and page
// height. A nonzero variant offset bypasses the bottom-rule scan. Otherwise
// type-2 source bounds supply the adjustment, including the native empty-scan
// sentinel. Generated/resolved scheduler tables are never inputs.
// Invalid data and overflowing native int32 intermediates preserve output.
WeaveStatus layeredWeaveAutoBottomHeight(const PackedWeaveModel& model,
                                        int32_t height, int32_t& output);

// Restores ordinary MLE_GetAutoBottomRange. MissingLayer/BeforeLayer/Exhausted
// correspond to native errors 241/245/240; failures leave both outputs unchanged.
// Initialize autoBottomHeight separately through layeredWeaveAutoBottomHeight.
WeaveRangeStatus layeredWeaveAutoBottomRange(const PackedWeaveModel& model,
                                            const LayeredWeaveRuntime& runtime,
                                            int16_t multiple, int32_t& first,
                                            int32_t& count);

}  // namespace vendor
}  // namespace l310
