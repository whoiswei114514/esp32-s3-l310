#include "vendor_weave.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

static_assert(sizeof(WeaveFooterCell) == 6, "Original footer cells contain six bytes");

bool integer(int64_t value) {
  return value >= std::numeric_limits<int32_t>::min() &&
         value <= std::numeric_limits<int32_t>::max();
}
bool span(const void* pointer, size_t bytes) {
  return (!bytes || pointer) &&
      bytes <= std::numeric_limits<uintptr_t>::max() - reinterpret_cast<uintptr_t>(pointer);
}
bool avoids(const void* first, size_t firstBytes, const void* second, size_t secondBytes) {
  if (!span(first, firstBytes) || !span(second, secondBytes)) return false;
  if (!firstBytes || !secondBytes) return true;
  const auto a = reinterpret_cast<uintptr_t>(first), b = reinterpret_cast<uintptr_t>(second);
  return a >= b + secondBytes || b >= a + firstBytes;
}
int16_t word(const WeaveWords& source, size_t index) {
  const uint8_t* data = source.data + index * 2;
  const uint16_t value = uint16_t(data[0]) | uint16_t(uint16_t(data[1]) << 8);
  return int16_t(value < 32768 ? int(value) : int(value) - 65536);
}
int8_t byte(int16_t value) {
  const uint8_t raw = uint8_t(uint16_t(value) & 255u);
  return int8_t(raw < 128 ? int(raw) : int(raw) - 256);
}
bool words(const WeaveWords& source, bool optional = false) {
  return (!source.count && optional) ||
      (source.count && source.count <= 32767 && span(source.data, source.count * 2));
}
bool sum(const WeaveWords& source, int16_t& result) {
  if (!words(source)) return false;
  int32_t value = 0;
  for (size_t index = 0; index < source.count; ++index) {
    const int16_t feed = word(source, index);
    if (feed <= 0 || value > 32767 - feed) return false;
    value += feed;
  }
  result = int16_t(value);
  return true;
}
bool pageValid(const WeavePage& page) {
  if (page.height <= 0 || page.colorCount < 1 || page.colorCount > 16 ||
      page.referenceChannel >= page.colorCount || page.passes <= 0 ||
      page.offsets[page.referenceChannel] || page.minimumOffset > 0)
    return false;
  int16_t minimum = 0;
  for (size_t channel = 0; channel < page.colorCount; ++channel) {
    if (page.offsets[channel] > 0 || page.ranks[channel] < 0) return false;
    if (page.offsets[channel] < minimum) minimum = page.offsets[channel];
  }
  return minimum == page.minimumOffset;
}
bool avoidsRule(const PackedWeaveRule& rule, const void* target, size_t bytes) {
  if (rule.layerCount > 16 || !avoids(target, bytes, &rule, sizeof(rule))) return false;
  for (const auto& source : {rule.headOffsets, rule.headFeeds, rule.headFlags,
      rule.headAdjustments, rule.headIndices, rule.footerFeeds, rule.footerAdjustments,
      rule.footerIndices})
    if (source.count > SIZE_MAX / 2 ||
        !avoids(target, bytes, source.data, source.count * 2))
      return false;
  for (size_t index = 0; index < rule.layerCount; ++index) {
    const auto& layer = rule.layers[index];
    for (const auto& source : {layer.feeds, layer.ranges, layer.horizontal,
                              layer.masks, layer.pol})
      if (source.count > SIZE_MAX / 2 ||
          !avoids(target, bytes, source.data, source.count * 2))
        return false;
  }
  return true;
}
bool avoidsModel(const PackedWeaveModel& model, const void* target, size_t bytes) {
  if (model.ruleCount < 1 || model.ruleCount > 4 ||
      !avoids(target, bytes, &model, sizeof(model)) ||
      !avoids(target, bytes, model.page.colors, model.page.colorCount) ||
      !avoids(target, bytes, model.specialColors, model.specialColorCount))
    return false;
  for (const auto& source : {model.page.physicalOffsets, model.physicalAdjustments})
    if (source.count > SIZE_MAX / 2 ||
        !avoids(target, bytes, source.data, source.count * 2))
      return false;
  for (size_t index = 0; index < model.ruleCount; ++index)
    if (!avoidsRule(model.rules[index], target, bytes)) return false;
  return true;
}
WeaveStatus selectRule(const PackedWeaveModel& model, uint8_t selection,
                       PackedWeaveRule& output) {
  if (model.ruleCount < 1 || model.ruleCount > 4 || selection >= 4)
    return WeaveStatus::InvalidData;
  if (model.page.specialColors || model.page.physicalAdjustment ||
      model.page.selectedChannelsOnly)
    return WeaveStatus::Unsupported;
  const int16_t index = model.modes[selection];
  if (index < 0) return WeaveStatus::Unsupported;
  if (index >= model.ruleCount) return WeaveStatus::InvalidData;
  output = model.rules[index];
  return WeaveStatus::Okay;
}
const WeaveLayerPlan* find(const LayeredWeavePlan& plan, int16_t type) {
  for (size_t index = 0; index < plan.source.layerCount; ++index)
    if (plan.layers[index].source.type == type) return &plan.layers[index];
  return nullptr;
}
int64_t positionAt(const WeaveLayerPlan& layer, uint32_t index, int32_t adjustment = 0) {
  const auto& feeds = layer.source.feeds;
  int64_t value = int64_t(layer.begin) + adjustment +
                  int64_t(layer.cycle) * (index / feeds.count);
  const size_t remaining = index % feeds.count;
  for (size_t step = 0; step < remaining; ++step)
    value += word(feeds, (size_t(layer.feedPhase) + step) % feeds.count);
  return value;
}
size_t feedAt(const WeaveLayerPlan& layer, uint32_t index) {
  return (size_t(layer.feedPhase) + index) % layer.source.feeds.count;
}
int16_t horizontalAt(const WeaveLayerPlan& layer, uint32_t index) {
  return word(layer.source.horizontal,
      (size_t(layer.horizontalPhase) + index) % layer.source.horizontal.count);
}
int16_t maskAt(const WeaveLayerPlan& layer, uint32_t index) {
  return word(layer.source.masks,
      (size_t(layer.maskPhase) + index) % layer.source.masks.count);
}
WeaveStatus countThrough(const WeaveLayerPlan& layer, int32_t adjustment, uint32_t& output) {
  const int64_t begin = int64_t(layer.begin) + adjustment;
  const int64_t interval = int64_t(layer.end) - begin;
  if (!integer(begin) || !integer(interval)) return WeaveStatus::InvalidData;
  int64_t count = int64_t(layer.source.feeds.count) * (interval / layer.cycle);
  if (count < 0) return WeaveStatus::Unsupported;
  int64_t position = begin + int64_t(layer.cycle) *
                    (count / int64_t(layer.source.feeds.count));
  size_t phase = size_t(layer.feedPhase);
  while (position <= layer.end) {
    position += word(layer.source.feeds, phase);
    phase = (phase + 1) % layer.source.feeds.count;
    ++count;
  }
  if (count >= INT32_MAX || !integer(position)) return WeaveStatus::InvalidData;
  output = uint32_t(count);
  return WeaveStatus::Okay;
}
WeaveStatus layout(const WeavePage& page, const PackedWeaveRule& rule,
                   LayeredWeavePlan& plan, LayeredWeaveSizing& sizing) {
  if (!pageValid(page) || rule.pitch <= 0 || rule.layerCount < 1 ||
      rule.layerCount > 16 || !words(rule.headFeeds) ||
      rule.headFlags.count != rule.headFeeds.count ||
      rule.headAdjustments.count != rule.headFeeds.count ||
      !words(rule.headFlags) || !words(rule.headAdjustments) ||
      !words(rule.headIndices, true) ||
      (rule.headIndices.count && rule.headIndices.count != rule.headFeeds.count))
    return WeaveStatus::InvalidData;
  int16_t headCycle = 0;
  if (!sum(rule.headFeeds, headCycle)) return WeaveStatus::InvalidData;
  int counts[6] = {};
  int32_t normalBegin = 0, footerBegin = 0;
  for (size_t index = 0; index < rule.layerCount; ++index) {
    const auto& source = rule.layers[index];
    if (source.type < 0 || source.type > 5) return WeaveStatus::Unsupported;
    if (++counts[source.type] > 1 && source.type != 3 && source.type != 4)
      return WeaveStatus::InvalidData;
    if (source.type == 1) normalBegin = source.begin;
    if (source.type == 2) footerBegin = source.begin;
    auto& target = plan.layers[index];
    if (!sum(source.feeds, target.cycle) ||
        source.ranges.count != source.feeds.count * 2 || !words(source.ranges) ||
        !words(source.horizontal) || !words(source.masks) ||
        !words(source.pol, true) ||
        (source.polKind && source.pol.count != source.feeds.count) ||
        source.maskPhase < 0)
      return WeaveStatus::InvalidData;
    for (size_t phase = 0; phase < source.feeds.count; ++phase) {
      const int16_t first = word(source.ranges, phase * 2);
      const int16_t last = word(source.ranges, phase * 2 + 1);
      if (first < 0 || last < first) return WeaveStatus::InvalidData;
      if (last > plan.nozzles) plan.nozzles = last;
    }
    target.source = source;
    target.maskPhase = source.maskPhase;
  }
  if (counts[1] != 1 || counts[2] != counts[5] || !plan.nozzles)
    return WeaveStatus::Unsupported;
  const int64_t phaseInput = int64_t(page.height) + footerBegin +
                             rule.pageOffset - normalBegin;
  if (!integer(phaseInput) || phaseInput < 0) return WeaveStatus::Unsupported;
  const int32_t phase = int32_t(phaseInput % headCycle);
  int32_t prefix = 0;
  size_t headIndex = 0;
  while (headIndex + 1 < rule.headFeeds.count) {
    const int16_t feed = word(rule.headFeeds, headIndex);
    if (phase - prefix < feed) break;
    prefix += feed;
    ++headIndex;
  }
  const int64_t headAdjustment = int64_t(word(rule.headAdjustments, headIndex)) +
      (word(rule.headFlags, headIndex) ? phase - prefix : 0);
  if (!integer(headAdjustment)) return WeaveStatus::InvalidData;
  plan.source = rule;
  plan.height = page.height;
  plan.alignedBottom = page.height - phase;
  for (size_t index = 0; index < rule.layerCount; ++index) {
    auto& target = plan.layers[index];
    const auto& source = target.source;
    int64_t begin = source.begin >= 0 ? int64_t(source.begin) - rule.pageOffset :
        int64_t(plan.alignedBottom) + source.begin;
    int64_t end = !source.end ? int64_t(page.height) - 1 : source.end > 0 ?
        int64_t(source.end) - rule.pageOffset :
        int64_t(plan.alignedBottom) + prefix + source.end;
    if (source.type == 2) {
      if (source.begin < 0) begin += prefix + headAdjustment;
      if (source.end < 0) end += headAdjustment;
      target.feedPhase = rule.headIndices.count ? word(rule.headIndices, headIndex) : 0;
    }
    if (!integer(begin) || !integer(end) || target.feedPhase < 0 ||
        size_t(target.feedPhase) >= source.feeds.count)
      return WeaveStatus::InvalidData;
    target.begin = int32_t(begin);
    target.end = int32_t(end);
    if (source.type == 3 || source.type == 4) continue;
    uint32_t count = 0;
    const auto status = countThrough(target,
        source.type == 2 || source.type == 5 ? page.minimumOffset : 0, count);
    if (status != WeaveStatus::Okay) return status;
    switch (source.type) {
      case 0: plan.headPasses = count; break;
      case 1: plan.normalPasses = count; break;
      case 2: plan.footerPasses = count; break;
      case 5:
        if (count <= plan.normalPasses) return WeaveStatus::Unsupported;
        plan.tailPasses = count - plan.normalPasses;
        break;
      default: break;
    }
  }
  if (plan.footerPasses) {
    if (!plan.tailPasses) return WeaveStatus::Unsupported;
    sizing.footerCells = plan.footerPasses;
    sizing.scratchCells = plan.tailPasses;
  } else {
    const auto* normal = find(plan, 1);
    auto status = countThrough(*normal, page.minimumOffset, plan.normalPasses);
    if (status != WeaveStatus::Okay) return status;
    int64_t position = positionAt(*normal, plan.normalPasses, page.minimumOffset);
    while (true) {
      bool reachesPage = false;
      for (size_t index = 0; index < rule.layerCount; ++index) {
        const auto& layer = plan.layers[index];
        if (layer.source.type != 1 && layer.source.type != 3) continue;
        const size_t phaseIndex = feedAt(*normal, plan.normalPasses);
        if (phaseIndex >= layer.source.feeds.count) return WeaveStatus::InvalidData;
        const int16_t first = word(layer.source.ranges, phaseIndex * 2);
        if (position + int64_t(rule.pitch) * first < page.height) reachesPage = true;
      }
      if (reachesPage) break;
      if (!plan.normalPasses) return WeaveStatus::Unsupported;
      --plan.normalPasses;
      position -= word(normal->source.feeds, feedAt(*normal, plan.normalPasses));
    }
    if (plan.normalPasses == uint32_t(INT32_MAX)) return WeaveStatus::InvalidData;
    ++plan.normalPasses;
  }
  if (uint64_t(plan.headPasses) + plan.normalPasses + plan.footerPasses > uint32_t(INT32_MAX))
    return WeaveStatus::InvalidData;
  sizing.nozzles = plan.nozzles;
  return WeaveStatus::Okay;
}

// Matching a footer range consumes the independently expanded tail cells.
// Native SearchNozzle recurses for a range spanning several cells; the loop
// below preserves that consumption without growing the embedded stack.
int32_t consumeTail(const LayeredWeavePlan& plan, const WeaveLayerPlan& tail,
                    int32_t adjustment, int32_t first, int32_t last,
                    WeaveFooterCell* scratch) {
  int32_t found = -1;
  int16_t horizontal = 0;
  for (size_t consumed = 0; consumed <= plan.tailPasses; ++consumed) {
    bool matched = false;
    for (uint32_t index = 0; index < plan.tailPasses; ++index) {
      auto& cell = scratch[index];
      const int64_t position = positionAt(tail, plan.normalPasses + index, adjustment);
      if (cell.first >= cell.last || (horizontal && cell.horizontal != horizontal) ||
          position + int64_t(plan.source.pitch) * cell.first != first)
        continue;
      if (found < 0) found = int32_t(index);
      matched = true;
      const int64_t end = (int64_t(last) - position) / plan.source.pitch;
      if (end <= cell.last) {
        cell.first = int16_t(end);
        return found;
      }
      first = int32_t(position + int64_t(plan.source.pitch) * cell.last);
      cell.first = cell.last;
      horizontal = cell.horizontal;
      break;
    }
    if (!matched) return found;
  }
  return found;
}
void footerTable(const WeavePage& page, LayeredWeavePlan& plan,
                 WeaveFooterCell* footer, WeaveFooterCell* scratch) {
  const auto& tail = *find(plan, 5);
  const auto& bottom = *find(plan, 2);
  for (uint32_t index = 0; index < plan.tailPasses; ++index) {
    const uint32_t pass = plan.normalPasses + index;
    const size_t phase = feedAt(tail, pass);
    auto& cell = scratch[index];
    cell.first = word(tail.source.ranges, phase * 2);
    cell.last = word(tail.source.ranges, phase * 2 + 1);
    cell.horizontal = byte(horizontalAt(tail, pass));
    cell.mask = byte(maskAt(tail, pass));
  }
  const uint32_t fullCount = plan.footerPasses;
  uint32_t final = 0;
  for (uint32_t index = 0; index < fullCount; ++index) {
    auto& cell = footer[index];
    cell = WeaveFooterCell{};
    const size_t phase = feedAt(bottom, index);
    const int32_t position = int32_t(positionAt(bottom, index, page.minimumOffset));
    const int16_t first = word(bottom.source.ranges, phase * 2);
    const int16_t last = word(bottom.source.ranges, phase * 2 + 1);
    for (int16_t nozzle = first; nozzle < last; ++nozzle) {
      const int32_t selected = consumeTail(plan, tail, page.minimumOffset,
          position + plan.source.pitch * nozzle, position + plan.source.pitch * last, scratch);
      if (selected < 0) continue;
      cell.first = nozzle;
      cell.last = last;
      cell.horizontal = scratch[selected].horizontal;
      cell.mask = scratch[selected].mask;
      break;
    }
    if (cell.first < cell.last &&
        int64_t(position) + int64_t(plan.source.pitch) * cell.first < page.height)
      final = index;
  }
  plan.footerPasses = final + 1;
}
bool planValid(const WeavePage& page, const LayeredWeavePlan& plan,
               bool footerReady = true) {
  if (!pageValid(page) || plan.height != page.height || plan.source.pitch <= 0 ||
      plan.source.layerCount < 1 || plan.source.layerCount > 16 || plan.nozzles <= 0 ||
      uint64_t(plan.headPasses) + plan.normalPasses + plan.footerPasses > uint32_t(INT32_MAX) ||
      !plan.normalPasses || (plan.footerPasses && (plan.footerCells < plan.footerPasses ||
          plan.footerCells > SIZE_MAX / sizeof(WeaveFooterCell) ||
          reinterpret_cast<uintptr_t>(plan.footer) % alignof(WeaveFooterCell) ||
          !span(plan.footer, plan.footerCells * sizeof(WeaveFooterCell)))))
    return false;
  for (size_t index = 0; index < plan.source.layerCount; ++index) {
    const auto& layer = plan.layers[index];
    int16_t cycle = 0;
    if (layer.source.type < 0 || layer.source.type > 5 ||
        !sum(layer.source.feeds, cycle) || cycle != layer.cycle ||
        !words(layer.source.ranges) ||
        layer.source.ranges.count != layer.source.feeds.count * 2 ||
        !words(layer.source.horizontal) || !words(layer.source.masks) ||
        !words(layer.source.pol, true) ||
        (layer.source.polKind && layer.source.pol.count != layer.source.feeds.count) ||
        layer.feedPhase < 0 || size_t(layer.feedPhase) >= layer.source.feeds.count ||
        layer.horizontalPhase < 0 || layer.maskPhase < 0)
      return false;
    for (size_t phase = 0; phase < layer.source.feeds.count; ++phase) {
      const int16_t first = word(layer.source.ranges, phase * 2);
      const int16_t last = word(layer.source.ranges, phase * 2 + 1);
      if (first < 0 || last < first || last > plan.nozzles) return false;
    }
  }
  if (footerReady)
    for (size_t index = 0; index < plan.footerPasses; ++index)
      if (plan.footer[index].first < 0 || plan.footer[index].last < plan.footer[index].first ||
          plan.footer[index].last > plan.nozzles)
        return false;
  return find(plan, 1) && (!plan.footerPasses || find(plan, 2));
}
bool avoidsPlan(const LayeredWeavePlan& plan, const void* target, size_t bytes) {
  if (!avoids(target, bytes, &plan, sizeof(plan)) ||
      !avoidsRule(plan.source, target, bytes) ||
      plan.footerCells > SIZE_MAX / sizeof(WeaveFooterCell) ||
      !avoids(target, bytes, plan.footer, plan.footerCells * sizeof(WeaveFooterCell)))
    return false;
  for (size_t index = 0; index < plan.source.layerCount; ++index) {
    const auto& layer = plan.layers[index].source;
    for (const auto& source : {layer.feeds, layer.ranges, layer.horizontal, layer.masks, layer.pol})
      if (source.count > SIZE_MAX / 2 ||
          !avoids(target, bytes, source.data, source.count * 2))
        return false;
  }
  return true;
}
WeaveStatus buildPositions(const WeavePage& page, const LayeredWeavePlan& plan) {
  for (size_t index = 0; index < plan.source.layerCount; ++index) {
    const auto& layer = plan.layers[index];
    uint32_t count = 0;
    const auto status = countThrough(layer,
        layer.source.type == 2 || layer.source.type == 5 ? page.minimumOffset : 0, count);
    if (status != WeaveStatus::Okay) return status;
    const int64_t first = positionAt(layer, 0, page.minimumOffset);
    const int64_t last = positionAt(layer, count, page.minimumOffset);
    if (!integer(first) || !integer(last) ||
        !integer(last + int64_t(plan.source.pitch) * plan.nozzles))
      return WeaveStatus::InvalidData;
  }
  return WeaveStatus::Okay;
}
WeaveStatus scheduleInputs(const WeavePage& page, const LayeredWeavePlan& plan,
                           uint32_t index, size_t channel, int32_t clipTop,
                           int32_t clipBottom, const WeaveSchedule& output,
                           bool footerReady = true) {
  if (!planValid(page, plan, footerReady) || channel >= page.colorCount ||
      clipTop < 0 || clipBottom < clipTop || clipBottom > page.height)
    return WeaveStatus::InvalidData;
  const uint32_t total = plan.headPasses + plan.normalPasses + plan.footerPasses;
  if (index >= total) return WeaveStatus::EndOfPage;
  if (output.capacity < size_t(plan.nozzles)) return WeaveStatus::OutputTooSmall;
  const void* targets[] = {&output, output.rasterIndices, output.polIndices, output.flags};
  const size_t sizes[] = {sizeof(output), size_t(plan.nozzles) * 4,
                          size_t(plan.nozzles) * 2, size_t(plan.nozzles)};
  for (size_t first = 0; first < 4; ++first) {
    if (!avoids(targets[first], sizes[first], &page, sizeof(page)) ||
        !avoidsPlan(plan, targets[first], sizes[first]))
      return WeaveStatus::InvalidData;
    for (size_t second = 0; second < first; ++second)
      if (!avoids(targets[first], sizes[first], targets[second], sizes[second]))
        return WeaveStatus::InvalidData;
  }
  if (reinterpret_cast<uintptr_t>(output.rasterIndices) % alignof(int32_t) ||
      reinterpret_cast<uintptr_t>(output.polIndices) % alignof(int16_t))
    return WeaveStatus::InvalidData;
  for (size_t item = 0; item < plan.source.layerCount; ++item) {
    const auto& layer = plan.layers[item];
    if ((layer.source.type == 3 || layer.source.type == 4) && !layer.source.pol.count)
      return WeaveStatus::InvalidData;
    const int64_t first = positionAt(layer, 0);
    const int64_t last = positionAt(layer, total);
    if (!integer(first) || !integer(last) ||
        !integer(last + int64_t(plan.source.pitch) * plan.nozzles) ||
        !integer(first + page.offsets[channel]))
      return WeaveStatus::InvalidData;
  }
  return WeaveStatus::Okay;
}
WeaveStatus changeLayout(const PackedWeaveModel& model, const LayeredWeaveRuntime& current,
                         int32_t kind, int32_t argument, PackedWeaveRule& rule,
                         LayeredWeaveRuntime& next, LayeredWeaveSizing& sizing) {
  if (!current.active || !planValid(current.page, current.plan) ||
      current.cursor.index >= current.plan.headPasses + current.plan.normalPasses +
                              current.plan.footerPasses ||
      kind < -1 || kind > 3 || current.clipTop < 0 ||
      current.clipBottom < current.clipTop || current.clipBottom > current.page.height)
    return WeaveStatus::InvalidData;
  const uint8_t selection = kind < 0 ? 0 : uint8_t(kind);
  const auto selected = selectRule(model, selection, rule);
  if (selected != WeaveStatus::Okay) return selected;
  if (rule.layerCount < 1 || rule.layerCount > 16) return WeaveStatus::InvalidData;
  next = current;
  next.plan = LayeredWeavePlan{};
  next.selection = selection;
  int32_t shift = 0;
  if (kind == -1) next.page.height = argument;
  else if (kind == 3) {
    next.page.height = current.autoBottomHeight;
    if (current.origin > 0) shift = current.origin;
  } else {
    next.origin = argument;
    next.cursor.index = 0;
    if (argument > 0 || kind == 2) shift = argument;
  }
  for (size_t index = 0; index < rule.layerCount; ++index) {
    auto& layer = rule.layers[index];
    if (layer.begin < 0) continue;
    const int64_t begin = int64_t(layer.begin) + shift;
    if (!integer(begin)) return WeaveStatus::InvalidData;
    layer.begin = int32_t(begin);
  }
  const auto status = layout(next.page, rule, next.plan, sizing);
  if (status != WeaveStatus::Okay) return status;
  const auto positions = buildPositions(next.page, next.plan);
  if (positions != WeaveStatus::Okay) return positions;
  if (kind == 1) {
    if (current.options & 4) {
      next.plan.layers[0].begin = current.page.minimumOffset;
      next.options &= uint16_t(~uint16_t(4));
    } else if (argument < 0) {
      const int64_t begin = int64_t(next.plan.layers[0].begin) + argument;
      if (!integer(begin)) return WeaveStatus::InvalidData;
      next.plan.layers[0].begin = int32_t(begin);
    }
  }
  next.clipBottom = next.page.height;
  return WeaveStatus::Okay;
}
void appendLayer(const WeaveLayerPlan& layer, uint32_t index,
                 uint8_t flag, WeaveSchedule& output) {
  const size_t phase = feedAt(layer, index);
  if (flag == 1) {
    output.position = int32_t(positionAt(layer, index));
    output.horizontal = horizontalAt(layer, index);
    output.mask = maskAt(layer, index);
  }
  const int16_t first = word(layer.source.ranges, phase * 2);
  const int16_t last = word(layer.source.ranges, phase * 2 + 1);
  for (int16_t nozzle = first; nozzle < last; ++nozzle) {
    output.flags[nozzle] = flag;
    output.rasterIndices[nozzle] = nozzle - first;
    if (layer.source.polKind) output.polIndices[nozzle] = word(layer.source.pol, phase);
  }
}
void trimHead(const LayeredWeavePlan& plan, const WeaveLayerPlan& layer,
              WeaveSchedule& output) {
  const int32_t pitch = plan.source.pitch;
  const int64_t lastPosition = std::min(int64_t(layer.end),
      int64_t(output.position) + int64_t(pitch) * (plan.nozzles - 1));
  for (uint32_t index = 0; ; ++index) {
    const int64_t position = positionAt(layer, index);
    if (position > lastPosition) break;
    if (output.horizontal != horizontalAt(layer, index) ||
        output.position >= position || (position - output.position) % pitch)
      continue;
    const size_t phase = feedAt(layer, index);
    const int16_t first = word(layer.source.ranges, phase * 2);
    const int16_t last = word(layer.source.ranges, phase * 2 + 1);
    const int64_t begin = (position + int64_t(pitch) * first - output.position) / pitch;
    const int64_t end = std::min(int64_t(plan.nozzles), begin + last - first);
    for (int64_t nozzle = std::max(int64_t(0), begin); nozzle < end; ++nozzle)
      if (output.flags[nozzle] == 1) output.flags[nozzle] = 0;
  }
}
void overlayPol(const LayeredWeavePlan& plan, const WeaveLayerPlan& layer,
                uint8_t flag, WeaveSchedule& output) {
  const int32_t pitch = plan.source.pitch;
  const int64_t lastPosition = std::min(int64_t(layer.end),
      int64_t(output.position) + int64_t(pitch) * (plan.nozzles - 1));
  for (uint32_t index = 0; ; ++index) {
    const int64_t position = positionAt(layer, index);
    if (position > lastPosition) break;
    if (output.horizontal != horizontalAt(layer, index) ||
        ((flag == 3) && output.position >= position) ||
        (position - output.position) % pitch)
      continue;
    const size_t phase = feedAt(layer, index);
    const int16_t first = word(layer.source.ranges, phase * 2);
    const int16_t last = word(layer.source.ranges, phase * 2 + 1);
    const int64_t begin = (position + int64_t(pitch) * first - output.position) / pitch;
    const int64_t end = std::min(int64_t(plan.nozzles), begin + last - first);
    int32_t rasterIndex = begin < 0 ? int32_t(-begin) : 0;
    bool changed = false;
    for (int64_t nozzle = std::max(int64_t(0), begin); nozzle < end; ++nozzle, ++rasterIndex) {
      if (output.flags[nozzle] != 1) continue;
      output.flags[nozzle] = flag;
      output.rasterIndices[nozzle] = rasterIndex;
      output.polIndices[nozzle] = word(layer.source.pol, phase);
      changed = true;
    }
    if (changed) {
      if (flag == 2) output.index = int32_t(index);
      else if (flag == 3) output.secondaryIndex = int32_t(index);
    }
  }
}

}  // namespace

WeaveStatus measureLayeredWeave(const WeavePage& page, const PackedWeaveRule& rule,
                               LayeredWeaveSizing& output) {
  LayeredWeavePlan plan;
  LayeredWeaveSizing sizing;
  const auto status = layout(page, rule, plan, sizing);
  if (status != WeaveStatus::Okay) return status;
  if (!avoids(&output, sizeof(output), &page, sizeof(page)) ||
      !avoidsRule(rule, &output, sizeof(output)))
    return WeaveStatus::InvalidData;
  output = sizing;
  return WeaveStatus::Okay;
}

WeaveStatus buildLayeredWeave(const WeavePage& page, const PackedWeaveRule& rule,
                             WeaveFooterCell* footer, size_t footerCells,
                             WeaveFooterCell* scratch, size_t scratchCells,
                             LayeredWeavePlan& output) {
  LayeredWeavePlan plan;
  LayeredWeaveSizing sizing;
  const auto status = layout(page, rule, plan, sizing);
  if (status != WeaveStatus::Okay) return status;
  if (footerCells < sizing.footerCells || scratchCells < sizing.scratchCells)
    return WeaveStatus::OutputTooSmall;
  const void* targets[] = {&output, footer, scratch};
  const size_t sizes[] = {sizeof(output), sizing.footerCells * sizeof(WeaveFooterCell),
                          sizing.scratchCells * sizeof(WeaveFooterCell)};
  for (size_t first = 0; first < 3; ++first) {
    if (!avoids(targets[first], sizes[first], &page, sizeof(page)) ||
        !avoidsRule(rule, targets[first], sizes[first]))
      return WeaveStatus::InvalidData;
    for (size_t second = 0; second < first; ++second)
      if (!avoids(targets[first], sizes[first], targets[second], sizes[second]))
        return WeaveStatus::InvalidData;
  }
  if ((sizing.footerCells && reinterpret_cast<uintptr_t>(footer) % alignof(WeaveFooterCell)) ||
      (sizing.scratchCells && reinterpret_cast<uintptr_t>(scratch) % alignof(WeaveFooterCell)))
    return WeaveStatus::InvalidData;
  const auto positions = buildPositions(page, plan);
  if (positions != WeaveStatus::Okay) return positions;
  plan.footer = sizing.footerCells ? footer : nullptr;
  plan.footerCells = sizing.footerCells;
  if (sizing.footerCells) footerTable(page, plan, footer, scratch);
  output = plan;
  return WeaveStatus::Okay;
}

WeaveStatus layeredWeaveSchedule(const WeavePage& page, const LayeredWeavePlan& plan,
                                uint32_t index, size_t channel,
                                int32_t clipTop, int32_t clipBottom, uint16_t options,
                                WeaveSchedule& output) {
  const auto status = scheduleInputs(page, plan, index, channel, clipTop, clipBottom, output);
  if (status != WeaveStatus::Okay) return status;
  std::fill(output.flags, output.flags + plan.nozzles, uint8_t(0));
  std::fill(output.rasterIndices, output.rasterIndices + plan.nozzles, int32_t(0));
  std::fill(output.polIndices, output.polIndices + plan.nozzles, int16_t(-1));
  output.direction = -1;
  output.index = -1;
  output.secondaryIndex = -1;
  if (index < plan.headPasses) {
    for (size_t item = 0; item < plan.source.layerCount; ++item) {
      const auto& layer = plan.layers[item];
      if (layer.source.type == 0) {
        appendLayer(layer, index, 1, output);
        trimHead(plan, layer, output);
      } else if (layer.source.type == 1) {
        trimHead(plan, layer, output);
      } else if (layer.source.type == 3) {
        overlayPol(plan, layer, 3, output);
      }
    }
    if (output.secondaryIndex >= 0)
      output.direction = int16_t(((output.secondaryIndex % page.passes +
          output.secondaryIndex / page.passes % 2) ^ 1) & 1);
  } else if (index - plan.headPasses < plan.normalPasses) {
    const uint32_t pass = index - plan.headPasses;
    for (size_t item = 0; item < plan.source.layerCount; ++item) {
      const auto& layer = plan.layers[item];
      switch (layer.source.type) {
        case 1: appendLayer(layer, pass, 1, output); break;
        case 3:
          if (options & 2) overlayPol(plan, layer, 0, output);
          else appendLayer(layer, pass, pass + plan.headPasses >= uint32_t(page.passes) ? 2 : 1,
                           output);
          break;
        case 4: appendLayer(layer, pass, options & 1 ? 1 : 3, output); break;
        default: break;
      }
    }
    output.index = int32_t(pass);
    output.secondaryIndex = int32_t(pass) + page.passes;
    output.direction = int16_t((pass / uint32_t(page.passes) % 2 +
                                pass % uint32_t(page.passes)) % 2);
  } else {
    const uint32_t pass = index - plan.headPasses - plan.normalPasses;
    const auto& bottom = *find(plan, 2);
    const auto& cell = plan.footer[pass];
    output.position = int32_t(positionAt(bottom, pass));
    output.horizontal = cell.horizontal;
    output.mask = cell.mask;
    for (int16_t nozzle = cell.first; nozzle < cell.last; ++nozzle) output.flags[nozzle] = 1;
    for (size_t item = 0; item < plan.source.layerCount; ++item) {
      const auto& layer = plan.layers[item];
      if (layer.source.type == 4) overlayPol(plan, layer, options & 1 ? 0 : 2, output);
    }
    if (output.index >= 0) {
      output.direction = int16_t(((output.index % page.passes +
          output.index / page.passes % 2) ^ 1) & 1);
      output.index += page.passes;
    }
  }
  const int64_t position = int64_t(output.position) + page.offsets[channel];
  const int64_t first = (plan.source.pitch + int64_t(clipTop) - 1 - position) /
                        plan.source.pitch;
  const int64_t last = (int64_t(clipBottom) + plan.source.pitch - 1 - position) /
                       plan.source.pitch;
  for (int16_t nozzle = 0; nozzle < plan.nozzles; ++nozzle)
    if (nozzle < first || nozzle >= last) output.flags[nozzle] = 0;
  output.position = int32_t(position);
  return WeaveStatus::Okay;
}

WeaveStatus layeredWeaveNext(const WeavePage& page, const LayeredWeavePlan& plan,
                            int32_t clipTop, int32_t clipBottom, uint16_t options,
                            WeaveCursor& cursor, WeaveSchedule& output, bool& end) {
  if (!planValid(page, plan) ||
      cursor.index >= plan.headPasses + plan.normalPasses + plan.footerPasses ||
      !avoids(&cursor, sizeof(cursor), &output, sizeof(output)) ||
      !avoids(&end, sizeof(end), &output, sizeof(output)) ||
      !avoids(&end, sizeof(end), &cursor, sizeof(cursor)))
    return WeaveStatus::InvalidData;
  const void* targets[] = {&cursor, &end};
  const size_t sizes[] = {sizeof(cursor), sizeof(end)};
  for (size_t index = 0; index < 2; ++index)
    if (!avoids(targets[index], sizes[index], &page, sizeof(page)) ||
        !avoidsPlan(plan, targets[index], sizes[index]) ||
        !avoids(targets[index], sizes[index], output.flags, size_t(plan.nozzles)) ||
        !avoids(targets[index], sizes[index], output.rasterIndices, size_t(plan.nozzles) * 4) ||
        !avoids(targets[index], sizes[index], output.polIndices, size_t(plan.nozzles) * 2))
      return WeaveStatus::InvalidData;
  if (cursor.index + 1 == plan.headPasses + plan.normalPasses + plan.footerPasses) {
    end = true;
    return WeaveStatus::Okay;
  }
  const auto status = layeredWeaveSchedule(page, plan, cursor.index + 1, page.referenceChannel,
                                          clipTop, clipBottom, options, output);
  if (status != WeaveStatus::Okay) return status;
  ++cursor.index;
  cursor.position = output.position;
  end = false;
  return WeaveStatus::Okay;
}

WeaveStatus startLayeredWeave(const WeavePage& page, const PackedWeaveModel& model,
                             uint8_t selection, WeaveFooterCell* footer, size_t footerCells,
                             WeaveFooterCell* scratch, size_t scratchCells,
                             LayeredWeaveRuntime& output) {
  PackedWeaveRule rule;
  const auto selected = selectRule(model, selection, rule);
  if (selected != WeaveStatus::Okay) return selected;
  LayeredWeaveSizing sizing;
  LayeredWeaveRuntime next;
  const auto status = layout(page, rule, next.plan, sizing);
  if (status != WeaveStatus::Okay) return status;
  const void* targets[] = {&output, footer, scratch};
  const size_t sizes[] = {sizeof(output), sizing.footerCells * sizeof(WeaveFooterCell),
                          sizing.scratchCells * sizeof(WeaveFooterCell)};
  for (size_t first = 0; first < 3; ++first) {
    if (!avoidsModel(model, targets[first], sizes[first]) ||
        !avoids(targets[first], sizes[first], &page, sizeof(page)))
      return WeaveStatus::InvalidData;
    for (size_t second = 0; second < first; ++second)
      if (!avoids(targets[first], sizes[first], targets[second], sizes[second]))
        return WeaveStatus::InvalidData;
  }
  const auto built = buildLayeredWeave(page, rule, footer, footerCells, scratch, scratchCells,
                                      next.plan);
  if (built != WeaveStatus::Okay) return built;
  next.page = page;
  next.clipBottom = page.height;
  next.selection = selection;
  next.cursor.position = page.initialPosition;
  for (size_t index = 0; index < rule.layerCount; ++index)
    if (rule.layers[index].type <= 1) {
      next.cursor.position = next.plan.layers[index].begin;
      break;
    }
  next.active = true;
  output = next;
  return WeaveStatus::Okay;
}

WeaveStatus measureLayeredWeaveChange(const PackedWeaveModel& model,
                                    const LayeredWeaveRuntime& runtime,
                                    int32_t kind, int32_t argument,
                                    LayeredWeaveSizing& output) {
  PackedWeaveRule rule;
  LayeredWeaveRuntime next;
  LayeredWeaveSizing sizing;
  const auto status = changeLayout(model, runtime, kind, argument, rule, next, sizing);
  if (status != WeaveStatus::Okay) return status;
  if (!avoidsModel(model, &output, sizeof(output)) ||
      !avoids(&output, sizeof(output), &runtime, sizeof(runtime)) ||
      !avoidsPlan(runtime.plan, &output, sizeof(output)))
    return WeaveStatus::InvalidData;
  output = sizing;
  return WeaveStatus::Okay;
}

WeaveStatus changeLayeredWeave(const PackedWeaveModel& model, int32_t kind, int32_t argument,
                              WeaveFooterCell* footer, size_t footerCells,
                              WeaveFooterCell* scratch, size_t scratchCells,
                              LayeredWeaveRuntime& runtime, WeaveSchedule& output,
                              int32_t& position) {
  PackedWeaveRule rule;
  LayeredWeaveRuntime next;
  LayeredWeaveSizing sizing;
  const auto status = changeLayout(model, runtime, kind, argument, rule, next, sizing);
  if (status != WeaveStatus::Okay) return status;
  if (footerCells < sizing.footerCells || scratchCells < sizing.scratchCells)
    return WeaveStatus::OutputTooSmall;
  const void* targets[] = {&runtime, &output, &position, footer, scratch,
                          output.rasterIndices, output.polIndices, output.flags};
  const size_t sizes[] = {sizeof(runtime), sizeof(output), sizeof(position),
      sizing.footerCells * sizeof(WeaveFooterCell), sizing.scratchCells * sizeof(WeaveFooterCell),
      size_t(next.plan.nozzles) * 4, size_t(next.plan.nozzles) * 2, size_t(next.plan.nozzles)};
  for (size_t first = 0; first < 8; ++first) {
    if (!avoidsModel(model, targets[first], sizes[first])) return WeaveStatus::InvalidData;
    for (size_t second = 0; second < first; ++second)
      if (!avoids(targets[first], sizes[first], targets[second], sizes[second]))
        return WeaveStatus::InvalidData;
  }
  next.plan.footer = sizing.footerCells ? footer : nullptr;
  next.plan.footerCells = sizing.footerCells;
  const auto inputs = scheduleInputs(next.page, next.plan, next.cursor.index,
      next.page.referenceChannel, next.clipTop, next.clipBottom, output, false);
  if (inputs != WeaveStatus::Okay) return inputs;
  const int32_t firstBegin = next.plan.layers[0].begin;
  const auto built = buildLayeredWeave(next.page, rule, footer, footerCells,
                                      scratch, scratchCells, next.plan);
  if (built != WeaveStatus::Okay) return built;
  next.plan.layers[0].begin = firstBegin;
  runtime = next;
  const auto queried = layeredWeaveSchedule(runtime.page, runtime.plan, runtime.cursor.index,
      runtime.page.referenceChannel, runtime.clipTop, runtime.clipBottom, runtime.options, output);
  if (queried == WeaveStatus::Okay) {
    runtime.cursor.position = output.position;
    position = output.position;
  }
  return queried;
}

WeaveStatus layeredWeaveAutoBottomHeight(const PackedWeaveModel& model,
                                        int32_t height, int32_t& output) {
  if (height <= 0 || model.basePitch <= 0 || model.targetPitch <= 0 ||
      !avoidsModel(model, &output, sizeof(output)))
    return WeaveStatus::InvalidData;
  const int64_t head = int64_t(model.headHeight) * model.targetPitch;
  const int64_t numerator = head - model.basePitch + 1;
  const int64_t extent = int64_t(height) + numerator / model.basePitch;
  if (!integer(head) || !integer(numerator) || !integer(extent))
    return WeaveStatus::InvalidData;
  int64_t result = extent;
  if (model.autoBottomOffset) {
    result += model.autoBottomOffset;
  } else {
    const int16_t selected = model.modes[3];
    if (selected < 0) return WeaveStatus::Unsupported;
    if (selected >= model.ruleCount) return WeaveStatus::InvalidData;
    const auto& rule = model.rules[selected];
    int32_t first = -32768, last = 0;
    for (size_t index = 0; index < rule.layerCount; ++index) {
      const auto& layer = rule.layers[index];
      if (layer.type != 2) continue;
      if (first < layer.begin) first = layer.begin;
      if (last > layer.end) last = layer.end;
    }
    result += first;
    if (!integer(result)) return WeaveStatus::InvalidData;
    result -= last;
  }
  if (!integer(result)) return WeaveStatus::InvalidData;
  output = int32_t(result);
  return WeaveStatus::Okay;
}

WeaveRangeStatus layeredWeaveAutoBottomRange(const PackedWeaveModel& model,
                                            const LayeredWeaveRuntime& runtime,
                                            int16_t multiple, int32_t& first,
                                            int32_t& count) {
  if (!runtime.active || !planValid(runtime.page, runtime.plan) ||
      model.basePitch <= 0 || model.targetPitch <= 0 || multiple <= 0 ||
      !avoids(&first, sizeof(first), &count, sizeof(count)) ||
      !avoids(&first, sizeof(first), &runtime, sizeof(runtime)) ||
      !avoids(&count, sizeof(count), &runtime, sizeof(runtime)) ||
      !avoidsModel(model, &first, sizeof(first)) || !avoidsModel(model, &count, sizeof(count)) ||
      !avoidsPlan(runtime.plan, &first, sizeof(first)) ||
      !avoidsPlan(runtime.plan, &count, sizeof(count)))
    return WeaveRangeStatus::InvalidData;
  const WeaveLayerPlan* layer = nullptr;
  for (size_t index = 0; index < runtime.plan.source.layerCount; ++index)
    if (runtime.plan.layers[index].source.type == 1 ||
        runtime.plan.layers[index].source.type == 3)
      layer = &runtime.plan.layers[index];
  if (!layer) return WeaveRangeStatus::MissingLayer;
  int64_t position = layer->begin;
  if (model.autoBottomHeight & 2) {
    position += int64_t(runtime.plan.source.pitch) *
                word(layer->source.ranges, size_t(layer->feedPhase) * 2);
  } else {
    const int64_t extent = int64_t(model.headHeight) * model.targetPitch - model.basePitch + 1;
    const int64_t target = int64_t(runtime.page.height) + extent / model.basePitch +
        int64_t(runtime.plan.source.pitch) * (1 - int64_t(model.adjustmentParameters[0]) * multiple);
    if (!integer(extent) || !integer(target)) return WeaveRangeStatus::InvalidData;
    if (target < position) return WeaveRangeStatus::BeforeLayer;
    int64_t index = int64_t(layer->source.feeds.count) * ((target - position) / layer->cycle);
    position += int64_t(layer->cycle) * (index / int64_t(layer->source.feeds.count));
    size_t phase = size_t(layer->feedPhase);
    for (size_t step = 0; step < layer->source.feeds.count && position < target; ++step) {
      position += word(layer->source.feeds, phase);
      phase = (phase + 1) % layer->source.feeds.count;
      ++index;
    }
    if (!integer(index) || !integer(position)) return WeaveRangeStatus::InvalidData;
    if (layer->source.type == 1 && index >= runtime.plan.normalPasses)
      return WeaveRangeStatus::Exhausted;
  }
  const int64_t begin = position + runtime.page.minimumOffset;
  const int64_t size = int64_t(runtime.autoBottomHeight) - position;
  if (!integer(begin) || !integer(size)) return WeaveRangeStatus::InvalidData;
  first = int32_t(begin);
  count = int32_t(size);
  return WeaveRangeStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
