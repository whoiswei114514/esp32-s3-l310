#pragma once

#include "vendor_schedule.h"

namespace l310 {
namespace vendor {

struct ModelResourceBytes {
  const uint8_t* data = nullptr;
  size_t bytes = 0;
};

struct ModelResourceLink {
  uint32_t modeResource = 0;
  uint32_t paletteResource = 0;
};

struct PackedWeaveLayer {
  int16_t type = 0;
  int32_t begin = 0;
  int32_t end = 0;
  WeaveWords feeds;
  WeaveWords ranges;
  WeaveWords horizontal;
  WeaveWords masks;
  WeaveWords pol;
  int16_t polKind = 0;
  int16_t initialIndex = 0;
  int16_t initialPolIndex = 0;
  int16_t maskPhase = 0;
  int16_t cycle = 0;
};

struct PackedWeaveRule {
  int16_t pitch = 0;
  int16_t pageOffset = 0;
  PackedWeaveLayer layers[16];
  uint8_t layerCount = 0;
  WeaveWords headOffsets;
  uint8_t headFlag = 0;
  uint8_t footerFlag = 0;
  int16_t headStep = 0;
  WeaveWords headFeeds;
  WeaveWords headFlags;
  WeaveWords headAdjustments;
  WeaveWords headIndices;
  WeaveWords footerFeeds;
  WeaveWords footerAdjustments;
  WeaveWords footerIndices;
};

struct PackedWeaveModel {
  WeaveModelView page;
  WeaveWords physicalAdjustments;
  const uint8_t* specialColors = nullptr;
  size_t specialColorCount = 0;
  int16_t basePitch = 0;
  int16_t targetPitch = 0;
  // Base-resource words copied to native MLE offsets 42, 44, 56 and 58.
  int16_t adjustmentParameters[4] = {};
  int32_t headHeight = 0;
  int32_t autoBottomOffset = 0;
  int32_t autoBottomHeight = 0;
  int16_t modes[4] = {-1, -1, -1, -1};
  int16_t sourceRules[4] = {-1, -1, -1, -1};
  PackedWeaveRule rules[4];
  uint8_t ruleCount = 0;
};

struct PackedIcmUnit {
  uint16_t flags = 0;
  int16_t period = 0;
  WeaveWords positions;
  int16_t polKind = 0;
  int16_t polWidth = 0;
  int16_t polOffset = 0;
  ModelResourceBytes pol;
};

struct PackedIcmPol {
  uint8_t enabled = 0;
  uint8_t kind = 0;
  int32_t parameters[3] = {};
  int16_t mode = 0;
  ModelResourceBytes first;
  ModelResourceBytes second;
};

struct PackedIcmExtra {
  uint8_t enabled = 0;
  uint8_t kind = 0;
  ModelResourceBytes values;
};

struct PackedIcmCorrection {
  uint8_t enabled = 0;
  uint8_t channels[2] = {};
  int16_t kind = 0;
};

struct PackedIcmMask {
  uint8_t enabled = 0;
  uint8_t kinds[3] = {};
  int32_t origins[2] = {};
  int16_t parameters[3] = {};
  int16_t height = 0;
  ModelResourceBytes colors;
  ModelResourceBytes offsets;  // Packed little-endian int32 cells.
};

struct PackedIcmModel {
  int16_t resolution[4] = {};
  int32_t variantValues[2] = {};
  uint8_t variantFlags[4] = {};
  int32_t variantScratchBytes = 0;
  int32_t transformParameters[3] = {};
  uint8_t pageFlags[2] = {};
  uint8_t transformMasks[8] = {};
  // Native global tables use int32 cells for the first three, bytes for five.
  ModelResourceBytes globalTables[8];
  PackedIcmUnit units[16];
  uint8_t unitCount = 0;
  int16_t expansionColumns = 0;
  int16_t expansionOffset = 0;
  uint8_t expansionEnabled = 0;
  int16_t expansionKind = 0;
  int16_t expansionRows = 0;
  WeaveWords expansionKeys;
  WeaveWords expansionData;
  PackedIcmPol pol;
  uint8_t similarEnabled = 0;
  int16_t similarPeriod = 0;
  ModelResourceBytes similarMasks;
  uint8_t alternateEnabled = 0;
  int16_t alternateKind = 0;
  WeaveWords alternate;
  PackedIcmExtra extra;
  PackedIcmCorrection correction;
  // In v1, RSC generates this plane map as the identity sequence 0..count-1.
  uint8_t planeCount = 0;
  PackedIcmMask mask;
  ModelResourceBytes paletteSources;
  ModelResourceBytes paletteDestinations;
};

struct PackedEscModel {
  uint8_t commandKind = 0;
  uint8_t rasterKind = 0;
  uint8_t extraKind = 0;
  int16_t commandMode = 0;
  ModelResourceBytes commands;  // The original fixed 255-byte command table.
  int16_t parameters[3] = {};
  uint8_t additionalEnabled = 0;
  ModelResourceBytes additionalSources;
  ModelResourceBytes additionalDestinations;
};

struct PackedPrinterModel {
  PackedWeaveModel weave;
  PackedIcmModel icm;
  PackedEscModel esc;
};

// Type-4000 resource 256 selects the mode/palette resources by identifier.
// These APIs borrow original bytes and never use captured generated tables.
// Rejected inputs leave output unchanged.
WeaveStatus selectModelResource(const ModelResourceBytes& base, uint8_t identifier,
                               ModelResourceLink& output);

// Restores the MLE portion of RSC_Constructor for the pinned L310 v1 resources,
// including sorted/deduplicated rule selection and all packed layer arrays.
// This wrapper omits ICM/EPC output; parsePrinterModel restores those fields.
WeaveStatus parseWeaveModel(const ModelResourceBytes& base, const ModelResourceBytes& mode,
                           uint8_t variant, PackedWeaveModel& output);

// Restores all defined ICM/MLE/EPC constructor data from the pinned v1 model
// resources. It does not execute those stages or use captured generated data.
WeaveStatus parsePrinterModel(const ModelResourceBytes& base, const ModelResourceBytes& mode,
                             const ModelResourceBytes& palette, uint8_t variant,
                             PackedPrinterModel& output);

WeaveStatus selectNormalWeaveRule(const PackedWeaveModel& model, uint8_t mode,
                                NormalWeaveRuleView& output);

}  // namespace vendor
}  // namespace l310
