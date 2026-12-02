#include "vendor_model.h"

#include <limits.h>

namespace l310 {
namespace vendor {
namespace {
struct Reader {
  ModelResourceBytes source;
  size_t cursor = 0;
  bool okay = true;

  explicit Reader(const ModelResourceBytes& input) : source(input) {}
  Reader(const uint8_t* data, size_t bytes, size_t offset = 0) : cursor(offset) {
    source.data = data;
    source.bytes = bytes;
  }

  const uint8_t* take(size_t count, size_t width = 1) {
    if (!okay || !width || cursor > source.bytes || count > (source.bytes - cursor) / width) {
      okay = false;
      return nullptr;
    }
    const uint8_t* result = source.data + cursor;
    cursor += count * width;
    return result;
  }
  uint8_t byte() {
    const uint8_t* data = take(1);
    return data ? data[0] : 0;
  }
  int16_t word() {
    const uint8_t* data = take(2);
    if (!data) return 0;
    const uint16_t value = uint16_t(data[0]) | uint16_t(uint16_t(data[1]) << 8);
    return value < 0x8000 ? int16_t(value) : int16_t(int32_t(value) - 65536);
  }
  int32_t integer() {
    const uint8_t* data = take(4);
    if (!data) return 0;
    const uint32_t value = uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
        (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
    return value <= INT32_MAX ? int32_t(value) : int32_t(int64_t(value) - 0x100000000LL);
  }
  size_t count() {
    const int16_t value = word();
    if (value < 0) okay = false;
    return value < 0 ? 0 : size_t(value);
  }
  WeaveWords words(size_t count) {
    WeaveWords result;
    result.data = take(count, 2);
    result.count = count;
    return result;
  }
  ModelResourceBytes bytes(size_t count, size_t width = 1) {
    ModelResourceBytes result;
    result.data = take(count, width);
    if (result.data) result.bytes = count * width;
    return result;
  }
};

bool validBytes(const ModelResourceBytes& source) {
  return source.data && source.bytes >= 16 &&
      reinterpret_cast<uintptr_t>(source.data) <= UINTPTR_MAX - source.bytes;
}

bool header(Reader& reader, uint16_t& version) {
  if (!validBytes(reader.source)) return false;
  const int16_t kind = reader.word();
  const int16_t value = reader.word();
  reader.take(12);
  if (kind != 4 || value < 0 || value > 2 || !reader.okay) return false;
  version = uint16_t(value);
  return true;
}

struct BaseView {
  int16_t pitch = 0;
  int32_t headHeight = 0;
  int16_t adjustmentParameters[4] = {};
  WeaveWords adjustments;
  ModelResourceBytes globalTables[8];
  const uint8_t* links = nullptr;
  size_t linkCount = 0;
  uint32_t palette = 0;
};

bool parseBase(const ModelResourceBytes& source, BaseView& output) {
  Reader reader{source};
  uint16_t version = 0;
  if (!header(reader, version)) return false;
  output.pitch = reader.word();
  output.headHeight = reader.integer();
  const size_t adjustments = reader.count();
  for (int16_t& parameter : output.adjustmentParameters) parameter = reader.word();
  reader.byte();
  size_t counts[8] = {};
  for (size_t& count : counts) count = reader.count();
  output.linkCount = reader.count();
  output.palette = uint32_t(reader.integer());
  output.adjustments = reader.words(adjustments);
  for (size_t index = 0; index < 8; ++index)
    output.globalTables[index] = reader.bytes(counts[index], index < 3 ? 4 : 1);
  output.links = reader.take(output.linkCount, 5);
  if (!reader.okay || !output.linkCount || !output.palette) return false;
  return true;
}

int16_t wordAt(const uint8_t* data, size_t offset) {
  Reader reader(data, offset + 2, offset);
  return reader.word();
}

int32_t integerAt(const uint8_t* data, size_t offset) {
  Reader reader(data, offset + 4, offset);
  return reader.integer();
}

void icmUnits(Reader& reader, size_t count, PackedIcmModel* output) {
  for (size_t index = 0; index < count && reader.okay; ++index) {
    PackedIcmUnit unit;
    const uint16_t flags = uint16_t(reader.word());
    const size_t period = reader.count();
    unit.flags = flags;
    unit.period = int16_t(period);
    if (flags & 0x33) unit.positions = reader.words(period);
    if (flags & 0x180) {
      unit.polKind = reader.word();
      const size_t length = reader.count();
      unit.polWidth = int16_t(length);
      unit.polOffset = reader.word();
      if (period && length > size_t(INT16_MAX) / period) {
        reader.okay = false;
        return;
      }
      unit.pol = reader.bytes(period * length);
    }
    if (output) output->units[index] = unit;
  }
}

bool parseRule(Reader& reader, PackedWeaveRule& rule) {
  rule.pitch = reader.word();
  rule.pageOffset = reader.word();
  const int32_t layers = reader.integer();
  const size_t headOffsets = reader.count();
  rule.headFlag = reader.byte();
  rule.footerFlag = reader.byte();
  rule.headStep = reader.word();
  const size_t headFeeds = reader.count();
  const size_t footerFeeds = reader.count();
  if (!reader.okay || layers < 0 || layers > 16) return false;
  rule.layerCount = uint8_t(layers);
  for (int32_t index = 0; index < layers; ++index) {
    auto& layer = rule.layers[index];
    layer.type = reader.word();
    layer.begin = reader.integer();
    layer.end = reader.integer();
    const size_t feeds = reader.count();
    const size_t horizontal = reader.count();
    const size_t masks = reader.count();
    layer.polKind = reader.word();
    layer.initialIndex = reader.word();
    layer.initialPolIndex = reader.word();
    layer.maskPhase = reader.word();
    layer.cycle = reader.word();
    layer.feeds = reader.words(feeds);
    layer.ranges = reader.words(feeds * 2);
    layer.horizontal = reader.words(horizontal);
    layer.masks = reader.words(masks);
    if (layer.polKind) layer.pol = reader.words(feeds);
    if (!reader.okay) return false;
  }
  rule.headOffsets = reader.words(headOffsets);
  rule.headFeeds = reader.words(headFeeds);
  rule.headFlags = reader.words(headFeeds);
  rule.headAdjustments = reader.words(headFeeds);
  rule.headIndices = reader.words(headFeeds);
  rule.footerFeeds = reader.words(footerFeeds);
  rule.footerAdjustments = reader.words(footerFeeds);
  rule.footerIndices = reader.words(footerFeeds);
  return reader.okay;
}

WeaveStatus parseModel(const ModelResourceBytes& base, const ModelResourceBytes& mode,
                       uint8_t variant, PackedWeaveModel& output,
                       PackedIcmModel* icm, PackedEscModel* esc) {
  if (variant > 4) return WeaveStatus::InvalidData;
  BaseView common;
  if (!parseBase(base, common)) return WeaveStatus::InvalidData;
  Reader reader{mode};
  uint16_t version = 0;
  if (!header(reader, version)) return WeaveStatus::InvalidData;
  if (version != 1) return WeaveStatus::Unsupported;
  PackedWeaveModel result;
  result.basePitch = common.pitch;
  result.headHeight = common.headHeight;
  result.physicalAdjustments = common.adjustments;
  if (icm)
    for (size_t index = 0; index < 8; ++index) icm->globalTables[index] = common.globalTables[index];
  for (size_t index = 0; index < 4; ++index)
    result.adjustmentParameters[index] = common.adjustmentParameters[index];
  int16_t resolution[4] = {};
  for (int16_t& value : resolution) value = reader.word();
  result.targetPitch = resolution[1];
  result.page.passes = resolution[3];
  const auto* variantValues = reader.take(10, 4);
  const auto* variants = reader.take(5, 12);
  if (!reader.okay) return WeaveStatus::InvalidData;
  result.autoBottomOffset = integerAt(variants, size_t(variant) * 12 + 8);
  const int32_t scratchBytes = integerAt(variants, size_t(variant) * 12 + 4);
  if (icm) {
    const size_t flagOrder[] = {0, 2, 1, 3};
    for (size_t index = 0; index < 4; ++index) {
      icm->resolution[index] = resolution[index];
      icm->variantFlags[index] = variants[size_t(variant) * 12 + flagOrder[index]];
    }
    icm->variantScratchBytes = scratchBytes;
    for (size_t index = 0; index < 2; ++index)
      icm->variantValues[index] = integerAt(variantValues, (index * 5 + variant) * 4);
  }
  int32_t transformParameters[3] = {};
  for (int32_t& parameter : transformParameters) parameter = reader.integer();
  result.autoBottomHeight = reader.integer();
  const uint8_t pageFlags[2] = {reader.byte(), reader.byte()};
  result.page.physicalAdjustment = pageFlags[0] != 0;
  result.page.selectedChannelsOnly = pageFlags[1] != 0;
  const auto* transformMasks = reader.take(8);
  const size_t units = reader.count();
  const size_t unitBase = reader.count();
  const int16_t expansionOffset = reader.word();
  const uint8_t expandedUnits = reader.byte();
  const int16_t expansionKind = reader.word();
  const size_t expansionCount = reader.count();
  const uint8_t pol = reader.byte();
  const uint8_t similar = reader.byte();
  const uint8_t alternate = reader.byte();
  const uint8_t extra = reader.byte();
  const uint8_t correction = reader.byte();
  const uint8_t specialMask = reader.byte();
  PackedEscModel command;
  command.commandKind = reader.byte();
  command.rasterKind = reader.byte();
  command.extraKind = reader.byte();
  command.commandMode = reader.word();
  command.commands = reader.bytes(255);
  for (int16_t& parameter : command.parameters) parameter = reader.word();
  const uint8_t extraColors = reader.byte();
  command.additionalEnabled = extraColors;
  const size_t colors = reader.count();
  if (colors < 1 || colors > 16) return WeaveStatus::Unsupported;
  result.page.colorCount = colors;
  const auto* mappings = reader.take(5, 8);
  const size_t sourceRuleCount = reader.count();
  const auto* positioning = reader.take(5, 4);
  if (!reader.okay || sourceRuleCount > 32767) return WeaveStatus::InvalidData;
  if (units > 16) return WeaveStatus::Unsupported;
  if (scratchBytes <= 0) return WeaveStatus::InvalidData;
  if (icm) {
    for (size_t index = 0; index < 3; ++index)
      icm->transformParameters[index] = transformParameters[index];
    for (size_t index = 0; index < 2; ++index) icm->pageFlags[index] = pageFlags[index];
    for (size_t index = 0; index < 8; ++index) icm->transformMasks[index] = transformMasks[index];
    icm->unitCount = uint8_t(units);
    icm->expansionColumns = int16_t(unitBase);
    icm->expansionOffset = expansionOffset;
    icm->expansionEnabled = expandedUnits;
    icm->expansionKind = expansionKind;
    icm->expansionRows = int16_t(expansionCount);
    icm->pol.enabled = pol;
    icm->similarEnabled = similar;
    icm->alternateEnabled = alternate;
    icm->extra.enabled = extra;
    icm->correction.enabled = correction;
    icm->planeCount = uint8_t(units);
    icm->mask.enabled = specialMask;
  }
  int16_t selected[4] = {};
  for (size_t index = 0; index < 4; ++index) {
    selected[index] = wordAt(mappings, size_t(variant) * 8 + index * 2);
    if (selected[index] < -1 || selected[index] >= int(sourceRuleCount))
      return WeaveStatus::InvalidData;
  }
  result.page.initialPosition = integerAt(positioning, size_t(variant) * 4);

  // RSC places all ICM/EPC variable data before the MLE color/rule records.
  icmUnits(reader, units, icm);
  if (expandedUnits) {
    if (expansionCount && unitBase > size_t(INT16_MAX) / expansionCount)
      return WeaveStatus::InvalidData;
    const auto keys = reader.words(expansionCount);
    const auto data = reader.words(expansionCount * unitBase);
    if (icm) {
      icm->expansionKeys = keys;
      icm->expansionData = data;
    }
  }
  if (pol) {
    PackedIcmPol value;
    value.enabled = pol;
    value.kind = reader.byte();
    for (int32_t& parameter : value.parameters) parameter = reader.integer();
    value.mode = reader.word();
    value.first = reader.bytes(reader.count());
    value.second = reader.bytes(reader.count());
    if (icm) icm->pol = value;
  }
  size_t similarLength = 0, extraLength = 0;
  if (similar) {
    similarLength = reader.count();
    const auto masks = reader.bytes(colors * similarLength);
    if (icm) {
      icm->similarPeriod = int16_t(similarLength);
      icm->similarMasks = masks;
    }
  }
  if (alternate) {
    const int16_t kind = reader.word();
    const auto values = reader.words(reader.count());
    if (icm) {
      icm->alternateKind = kind;
      icm->alternate = values;
    }
  }
  if (extra) {
    const uint8_t kind = reader.byte();
    extraLength = reader.count();
    const auto values = reader.bytes(extraLength);
    if (icm) {
      icm->extra.kind = kind;
      icm->extra.values = values;
    }
  }
  if (correction) {
    const uint8_t channels[2] = {reader.byte(), reader.byte()};
    const int16_t kind = reader.word();
    if (icm) {
      icm->correction.channels[0] = channels[0];
      icm->correction.channels[1] = channels[1];
      icm->correction.kind = kind;
    }
  }
  if (specialMask) {
    if (!similar && !extra) return WeaveStatus::InvalidData;
    PackedIcmMask mask;
    mask.enabled = specialMask;
    mask.height = int16_t(similar ? similarLength : extraLength);
    for (uint8_t& kind : mask.kinds) kind = reader.byte();
    for (int32_t& origin : mask.origins) origin = reader.integer();
    for (int16_t& parameter : mask.parameters) parameter = reader.word();
    const uint8_t count = reader.byte();
    if (count > INT8_MAX) return WeaveStatus::InvalidData;
    mask.colors = reader.bytes(count);
    if (count && size_t(mask.height) > size_t(INT16_MAX) / count)
      return WeaveStatus::InvalidData;
    mask.offsets = reader.bytes(size_t(mask.height) * count, 4);
    if (icm) icm->mask = mask;
  }
  if (extraColors) {
    const size_t count = reader.count();
    command.additionalSources = reader.bytes(count);
    command.additionalDestinations = reader.bytes(count);
  }
  result.page.colors = reader.take(colors);
  result.page.physicalOffsets = reader.words(colors);
  const auto* lengths = reader.take(sourceRuleCount, 4);
  if (!reader.okay) return WeaveStatus::InvalidData;
  for (size_t source = 0; source < sourceRuleCount; ++source) {
    bool used = false;
    for (int16_t selection : selected)
      if (selection == int(source)) used = true;
    const int32_t size = integerAt(lengths, source * 4);
    if (size < 0) return WeaveStatus::InvalidData;
    const auto* data = reader.take(size_t(size));
    if (!reader.okay) return WeaveStatus::InvalidData;
    if (!used) continue;
    if (result.ruleCount >= 4) return WeaveStatus::Unsupported;
    const uint8_t mapped = result.ruleCount;
    Reader ruleReader(data, size_t(size));
    if (!parseRule(ruleReader, result.rules[mapped]) ||
        ruleReader.cursor != ruleReader.source.bytes)
      return WeaveStatus::InvalidData;
    result.sourceRules[mapped] = int16_t(source);
    for (size_t index = 0; index < 4; ++index)
      if (selected[index] == int(source)) result.modes[index] = int16_t(mapped);
    ++result.ruleCount;
  }
  if (!result.ruleCount || !reader.okay) return WeaveStatus::InvalidData;
  output = result;
  if (esc) *esc = command;
  return WeaveStatus::Okay;
}
}  // namespace

WeaveStatus selectModelResource(const ModelResourceBytes& base, uint8_t identifier,
                               ModelResourceLink& output) {
  BaseView view;
  if (!parseBase(base, view)) return WeaveStatus::InvalidData;
  for (size_t index = 0; index < view.linkCount; ++index) {
    const auto* item = view.links + index * 5;
    if (item[0] != identifier) continue;
    const uint32_t resource = uint32_t(integerAt(item, 1));
    if (!resource) return WeaveStatus::InvalidData;
    output.modeResource = resource;
    output.paletteResource = view.palette;
    return WeaveStatus::Okay;
  }
  return WeaveStatus::InvalidData;
}

WeaveStatus parseWeaveModel(const ModelResourceBytes& base, const ModelResourceBytes& mode,
                           uint8_t variant, PackedWeaveModel& output) {
  return parseModel(base, mode, variant, output, nullptr, nullptr);
}

WeaveStatus parsePrinterModel(const ModelResourceBytes& base, const ModelResourceBytes& mode,
                             const ModelResourceBytes& palette, uint8_t variant,
                             PackedPrinterModel& output) {
  PackedPrinterModel result;
  Reader reader{palette};
  uint16_t version = 0;
  if (!header(reader, version)) return WeaveStatus::InvalidData;
  if (version != 1) return WeaveStatus::Unsupported;
  const size_t count = reader.count();
  result.icm.paletteSources = reader.bytes(count);
  result.icm.paletteDestinations = reader.bytes(count);
  if (!reader.okay) return WeaveStatus::InvalidData;
  const auto status = parseModel(base, mode, variant, result.weave, &result.icm, &result.esc);
  if (status != WeaveStatus::Okay) return status;
  output = result;
  return WeaveStatus::Okay;
}

WeaveStatus selectNormalWeaveRule(const PackedWeaveModel& model, uint8_t mode,
                                NormalWeaveRuleView& output) {
  if (mode >= 4 || model.ruleCount > 4 || model.modes[mode] < 0 ||
      model.modes[mode] >= model.ruleCount)
    return WeaveStatus::InvalidData;
  const auto& source = model.rules[model.modes[mode]];
  if (source.layerCount != 1 || source.layers[0].type != 1) return WeaveStatus::Unsupported;
  const auto& layer = source.layers[0];
  NormalWeaveRuleView result;
  result.layerType = layer.type;
  result.pitch = source.pitch;
  result.pageOffset = source.pageOffset;
  result.maskPhase = layer.maskPhase;
  result.begin = layer.begin;
  result.end = layer.end;
  result.feeds = layer.feeds;
  result.ranges = layer.ranges;
  result.horizontal = layer.horizontal;
  result.masks = layer.masks;
  result.pol = layer.pol;
  result.bottomFeeds = source.headFeeds;
  output = result;
  return WeaveStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
