#pragma once

#include <stddef.h>
#include <stdint.h>

namespace l310 {
namespace vendor {

enum class WeaveStatus : uint8_t {
  Okay, InvalidData, Unsupported, OutputTooSmall, EndOfPage
};

// Little-endian words borrowed from original resource data, not generated tables.
struct WeaveWords {
  const uint8_t* data = nullptr;
  size_t count = 0;
};

struct WeaveModelView {
  const uint8_t* colors = nullptr;
  size_t colorCount = 0;
  WeaveWords physicalOffsets;
  int32_t initialPosition = 0;
  int16_t passes = 0;
  bool physicalAdjustment = false;
  bool selectedChannelsOnly = false;
  bool specialColors = false;
};

struct WeavePage {
  int32_t height = 0;
  int32_t initialPosition = 0;
  int16_t offsets[16] = {};
  int16_t ranks[16] = {};
  int16_t minimumOffset = 0;
  uint8_t referenceChannel = 0;
  uint8_t colorCount = 0;
  int16_t passes = 0;
};

struct NormalWeaveRuleView {
  int16_t layerType = 1;
  int16_t pitch = 0;
  int16_t pageOffset = 0;
  int16_t maskPhase = 0;
  int32_t begin = 0;
  int32_t end = 0;
  WeaveWords feeds;
  WeaveWords ranges;  // Two words per feed: first nozzle, exclusive last nozzle.
  WeaveWords horizontal;
  WeaveWords masks;
  WeaveWords pol;     // Empty when the original layer has no POL index table.
  WeaveWords bottomFeeds;
};

struct NormalWeavePlan {
  NormalWeaveRuleView rule;
  int32_t begin = 0;
  int32_t end = 0;
  int32_t alignedBottom = 0;
  uint32_t passCount = 0;
  int16_t cycle = 0;
  int16_t nozzleCount = 0;
};

struct WeaveSchedule {
  int32_t position = 0;
  int16_t horizontal = 0;
  int16_t mask = 0;
  int16_t direction = -1;
  int32_t index = -1;
  int32_t secondaryIndex = -1;
  int32_t* rasterIndices = nullptr;
  int16_t* polIndices = nullptr;
  uint8_t* flags = nullptr;
  size_t capacity = 0;
};

struct WeaveCursor {
  uint32_t index = 0;
  int32_t position = 0;
};

// Restores the unadjusted, non-special-color MLE_StartPage path.
// Rejected inputs leave output unchanged. Colors must be nonempty.
WeaveStatus prepareWeavePage(const WeaveModelView& model, int32_t height,
                            const uint8_t* colors, size_t count, WeavePage& output);

// Restores CreateSchedule for a single normal layer (type 1), including
// cyclic feed/range rules, bottom alignment and minimum-channel-offset trimming.
// Other layer layouts are explicitly unsupported.
WeaveStatus buildNormalWeave(const WeavePage& page, const NormalWeaveRuleView& rule,
                            NormalWeavePlan& output);

// Restores normal GetSchedule/MLE page clipping. Clipping changes flags only;
// masked nozzles retain their calculated raster/POL indices as in the driver.
// Storage must not overlap any input or another output buffer.
WeaveStatus normalWeaveSchedule(const WeavePage& page, const NormalWeavePlan& plan,
                               uint32_t index, size_t channel,
                               int32_t clipTop, int32_t clipBottom, WeaveSchedule& output);

// Terminal calls leave cursor, position and schedule unchanged, setting end.
// Failed calls leave all outputs, including end, unchanged.
WeaveStatus normalWeaveNext(const WeavePage& page, const NormalWeavePlan& plan,
                           int32_t clipTop, int32_t clipBottom, WeaveCursor& cursor,
                           WeaveSchedule& output, bool& end);

}  // namespace vendor
}  // namespace l310
