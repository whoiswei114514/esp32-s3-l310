#include "vendor_schedule.h"

#include <limits.h>
#include <string.h>

namespace l310 {
namespace vendor {
namespace {
int16_t word(const WeaveWords& words, size_t index) {
  const auto* bytes = words.data + index * 2;
  const uint16_t value = uint16_t(bytes[0]) | uint16_t(uint16_t(bytes[1]) << 8);
  return value < 0x8000 ? int16_t(value) : int16_t(int32_t(value) - 65536);
}

bool valid(const WeaveWords& words, bool optional = false) {
  return (!words.count && optional) ||
      (words.data && words.count && words.count <= 32767 &&
       reinterpret_cast<uintptr_t>(words.data) <= UINTPTR_MAX - words.count * 2);
}

bool sumFeeds(const WeaveWords& words, int32_t& sum) {
  if (!valid(words)) return false;
  sum = 0;
  for (size_t index = 0; index < words.count; ++index) {
    const int16_t value = word(words, index);
    if (value <= 0 || sum > INT16_MAX - value) return false;
    sum += value;
  }
  return true;
}

bool inInt32(int64_t value) { return value >= INT32_MIN && value <= INT32_MAX; }

bool overlap(const void* first, size_t firstBytes, const void* second, size_t secondBytes) {
  if (!firstBytes || !secondBytes) return false;
  const uintptr_t a = reinterpret_cast<uintptr_t>(first);
  const uintptr_t b = reinterpret_cast<uintptr_t>(second);
  if (!first || !second || a > UINTPTR_MAX - firstBytes || b > UINTPTR_MAX - secondBytes)
    return true;
  return a < b + secondBytes && b < a + firstBytes;
}

int64_t positionAt(const NormalWeavePlan& plan, int64_t index, int32_t adjustment = 0) {
  const int64_t period = int64_t(plan.rule.feeds.count);
  int64_t position = int64_t(plan.begin) + adjustment + plan.cycle * (index / period);
  const int64_t remainder = index % period;
  for (int64_t step = 0; step < remainder; ++step)
    position += word(plan.rule.feeds, size_t(step));
  return position;
}

bool validPage(const WeavePage& page) {
  if (page.height <= 0 || !page.colorCount || page.colorCount > 16 ||
      page.referenceChannel >= page.colorCount || page.passes <= 0 ||
      page.offsets[page.referenceChannel] != 0 || page.minimumOffset > 0)
    return false;
  int16_t minimum = 0;
  for (size_t channel = 0; channel < page.colorCount; ++channel) {
    if (page.offsets[channel] > 0) return false;
    if (minimum > page.offsets[channel]) minimum = page.offsets[channel];
  }
  return minimum == page.minimumOffset;
}

WeaveStatus validateRule(const NormalWeaveRuleView& rule, int32_t& cycle, int32_t& bottomCycle,
                         int16_t& nozzles) {
  if (rule.layerType != 1) return WeaveStatus::Unsupported;
  if (rule.pitch <= 0 || rule.maskPhase < 0 || !sumFeeds(rule.feeds, cycle) ||
      !sumFeeds(rule.bottomFeeds, bottomCycle) || !valid(rule.ranges) ||
      rule.ranges.count != rule.feeds.count * 2 || !valid(rule.horizontal) ||
      !valid(rule.masks) || !valid(rule.pol, true) ||
      (rule.pol.count && rule.pol.count != rule.feeds.count))
    return WeaveStatus::InvalidData;
  nozzles = 0;
  for (size_t index = 0; index < rule.feeds.count; ++index) {
    const int16_t begin = word(rule.ranges, index * 2);
    const int16_t end = word(rule.ranges, index * 2 + 1);
    if (begin < 0 || end < begin) return WeaveStatus::InvalidData;
    if (nozzles < end) nozzles = end;
  }
  return nozzles ? WeaveStatus::Okay : WeaveStatus::InvalidData;
}
}  // namespace

WeaveStatus prepareWeavePage(const WeaveModelView& model, int32_t height,
                            const uint8_t* colors, size_t count, WeavePage& output) {
  if (model.physicalAdjustment || model.selectedChannelsOnly || model.specialColors)
    return WeaveStatus::Unsupported;
  if (height <= 0 || !colors || !count || count > 16 || !model.colors ||
      !model.colorCount || model.colorCount > 16 || !valid(model.physicalOffsets) ||
      model.physicalOffsets.count < model.colorCount || model.passes <= 0)
    return WeaveStatus::InvalidData;
  for (size_t index = 0; index < model.colorCount; ++index) {
    if (word(model.physicalOffsets, index) < 0) return WeaveStatus::Unsupported;
    for (size_t previous = 0; previous < index; ++previous)
      if (model.colors[index] == model.colors[previous]) return WeaveStatus::InvalidData;
  }
  WeavePage result;
  result.height = height;
  result.colorCount = uint8_t(count);
  result.passes = model.passes;
  int16_t physical[16] = {};
  int16_t maximumRaw = INT16_MIN, minimumRaw = 0;
  for (size_t channel = 0; channel < count; ++channel) {
    size_t mapping = 0;
    while (mapping < model.colorCount && model.colors[mapping] != colors[channel]) ++mapping;
    if (mapping == model.colorCount) return WeaveStatus::InvalidData;
    physical[channel] = word(model.physicalOffsets, mapping);
    result.offsets[channel] = int16_t(-physical[channel]);
    if (maximumRaw < result.offsets[channel]) {
      maximumRaw = result.offsets[channel];
      result.referenceChannel = uint8_t(channel);
    }
    if (minimumRaw > result.offsets[channel]) minimumRaw = result.offsets[channel];
  }
  for (size_t channel = 0; channel < count; ++channel) {
    result.offsets[channel] = int16_t(result.offsets[channel] - maximumRaw);
    if (result.minimumOffset > result.offsets[channel])
      result.minimumOffset = result.offsets[channel];
    int16_t rank = 0;
    for (size_t other = 0; other < count; ++other) {
      if (physical[other] >= physical[channel]) continue;
      bool first = true;
      for (size_t earlier = 0; earlier < other; ++earlier)
        if (physical[earlier] == physical[other]) first = false;
      if (first) ++rank;
    }
    result.ranks[channel] = rank;
  }
  const int64_t position = int64_t(model.initialPosition) + minimumRaw - result.minimumOffset;
  if (!inInt32(position)) return WeaveStatus::InvalidData;
  result.initialPosition = int32_t(position);
  output = result;
  return WeaveStatus::Okay;
}

WeaveStatus buildNormalWeave(const WeavePage& page, const NormalWeaveRuleView& rule,
                            NormalWeavePlan& output) {
  if (!validPage(page)) return WeaveStatus::InvalidData;
  NormalWeavePlan result;
  result.rule = rule;
  int32_t cycle = 0, bottomCycle = 0;
  const auto status = validateRule(rule, cycle, bottomCycle, result.nozzleCount);
  if (status != WeaveStatus::Okay) return status;
  result.cycle = int16_t(cycle);
  const int64_t phaseInput = int64_t(page.height) + rule.pageOffset - rule.begin;
  if (!inInt32(phaseInput) || phaseInput < 0) return WeaveStatus::Unsupported;
  const int32_t phase = int32_t(phaseInput % bottomCycle);
  int32_t prefix = 0;
  for (size_t index = 0; index < rule.bottomFeeds.count; ++index) {
    const int16_t feed = word(rule.bottomFeeds, index);
    if (phase - prefix < feed) break;
    prefix += feed;
  }
  result.alignedBottom = page.height - phase;
  const int64_t begin = rule.begin < 0 ? int64_t(result.alignedBottom) + rule.begin :
      int64_t(rule.begin) - rule.pageOffset;
  const int64_t end = rule.end == 0 ? int64_t(page.height) - 1 : rule.end < 0 ?
      int64_t(prefix) + result.alignedBottom + rule.end :
      int64_t(rule.end) - rule.pageOffset;
  if (!inInt32(begin) || !inInt32(end) || begin > end) return WeaveStatus::Unsupported;
  result.begin = int32_t(begin);
  result.end = int32_t(end);
  const int64_t adjustedBegin = begin + page.minimumOffset;
  if (!inInt32(adjustedBegin)) return WeaveStatus::InvalidData;
  int64_t count = int64_t(rule.feeds.count) * ((end - adjustedBegin) / cycle);
  int64_t position = adjustedBegin + cycle * (count / int64_t(rule.feeds.count));
  size_t feed = 0;
  while (position <= end) {
    position += word(rule.feeds, feed);
    feed = (feed + 1) % rule.feeds.count;
    ++count;
  }
  if (count < 0 || count >= INT32_MAX) return WeaveStatus::InvalidData;
  size_t nozzlePhase = size_t(count % int64_t(rule.feeds.count));
  position = positionAt(result, count, page.minimumOffset);
  // The native terminal pass is retained only when its first nozzle reaches the page.
  while (position + int64_t(rule.pitch) * word(rule.ranges, nozzlePhase * 2) >= page.height) {
    if (count == 0) return WeaveStatus::Unsupported;
    nozzlePhase = nozzlePhase ? nozzlePhase - 1 : rule.feeds.count - 1;
    position -= word(rule.feeds, nozzlePhase);
    --count;
  }
  result.passCount = uint32_t(count + 1);
  if (!inInt32(positionAt(result, count)) ||
      !inInt32(positionAt(result, 0) + page.minimumOffset))
    return WeaveStatus::InvalidData;
  output = result;
  return WeaveStatus::Okay;
}

WeaveStatus normalWeaveSchedule(const WeavePage& page, const NormalWeavePlan& plan,
                               uint32_t index, size_t channel,
                               int32_t clipTop, int32_t clipBottom, WeaveSchedule& output) {
  if (!validPage(page) || channel >= page.colorCount || clipTop < 0 ||
      clipBottom < clipTop || clipBottom > page.height || !plan.passCount)
    return WeaveStatus::InvalidData;
  if (overlap(&output, sizeof(output), &page, sizeof(page)) ||
      overlap(&output, sizeof(output), &plan, sizeof(plan)))
    return WeaveStatus::InvalidData;
  if (index >= plan.passCount) return WeaveStatus::EndOfPage;
  int32_t cycle = 0, bottomCycle = 0;
  int16_t nozzles = 0;
  const auto status = validateRule(plan.rule, cycle, bottomCycle, nozzles);
  if (status != WeaveStatus::Okay) return status;
  if (cycle != plan.cycle || nozzles != plan.nozzleCount) return WeaveStatus::InvalidData;
  if (output.capacity < size_t(nozzles)) return WeaveStatus::OutputTooSmall;
  const size_t sizes[] = {size_t(nozzles) * 4, size_t(nozzles) * 2, size_t(nozzles)};
  void* buffers[] = {output.rasterIndices, output.polIndices, output.flags};
  const WeaveWords inputs[] = {plan.rule.feeds, plan.rule.ranges, plan.rule.horizontal,
                              plan.rule.masks, plan.rule.pol, plan.rule.bottomFeeds};
  for (const auto& input : inputs)
    if (overlap(&output, sizeof(output), input.data, input.count * 2))
      return WeaveStatus::InvalidData;
  for (size_t buffer = 0; buffer < 3; ++buffer) {
    if (!buffers[buffer] || reinterpret_cast<uintptr_t>(buffers[buffer]) >
        UINTPTR_MAX - sizes[buffer]) return WeaveStatus::InvalidData;
    if (overlap(buffers[buffer], sizes[buffer], &page, sizeof(page)) ||
        overlap(buffers[buffer], sizes[buffer], &plan, sizeof(plan)) ||
        overlap(buffers[buffer], sizes[buffer], &output, sizeof(output)))
      return WeaveStatus::InvalidData;
    for (size_t other = 0; other < buffer; ++other)
      if (overlap(buffers[buffer], sizes[buffer], buffers[other], sizes[other]))
        return WeaveStatus::InvalidData;
    for (const auto& input : inputs)
      if (overlap(buffers[buffer], sizes[buffer], input.data, input.count * 2))
        return WeaveStatus::InvalidData;
  }
  if (reinterpret_cast<uintptr_t>(output.rasterIndices) % alignof(int32_t) ||
      reinterpret_cast<uintptr_t>(output.polIndices) % alignof(int16_t))
    return WeaveStatus::InvalidData;
  const int64_t position = positionAt(plan, index) + page.offsets[channel];
  const int64_t secondary = int64_t(index) + page.passes;
  const int64_t pitch = plan.rule.pitch;
  const int64_t firstAllowed = (pitch + clipTop - 1 - position) / pitch;
  const int64_t lastAllowed = (clipBottom + pitch - 1 - position) / pitch;
  if (!inInt32(position) || !inInt32(secondary) ||
      !inInt32(pitch + clipTop - 1 - position) ||
      !inInt32(clipBottom + pitch - 1 - position))
    return WeaveStatus::InvalidData;
  const size_t phase = index % plan.rule.feeds.count;
  const int16_t first = word(plan.rule.ranges, phase * 2);
  const int16_t last = word(plan.rule.ranges, phase * 2 + 1);
  const int16_t pol = plan.rule.pol.count ? word(plan.rule.pol, phase) : int16_t(-1);
  for (int16_t nozzle = 0; nozzle < nozzles; ++nozzle) {
    const bool active = nozzle >= first && nozzle < last;
    output.rasterIndices[nozzle] = active ? nozzle - first : 0;
    output.polIndices[nozzle] = active ? pol : int16_t(-1);
    output.flags[nozzle] = active && nozzle >= firstAllowed && nozzle < lastAllowed ? 1 : 0;
  }
  output.position = int32_t(position);
  output.horizontal = word(plan.rule.horizontal, index % plan.rule.horizontal.count);
  output.mask = word(plan.rule.masks,
                     (size_t(index) + uint16_t(plan.rule.maskPhase)) % plan.rule.masks.count);
  output.direction = int16_t((index / uint32_t(page.passes) % 2 +
                              index % uint32_t(page.passes)) % 2);
  output.index = int32_t(index);
  output.secondaryIndex = int32_t(secondary);
  return WeaveStatus::Okay;
}

WeaveStatus normalWeaveNext(const WeavePage& page, const NormalWeavePlan& plan,
                           int32_t clipTop, int32_t clipBottom, WeaveCursor& cursor,
                           WeaveSchedule& output, bool& end) {
  if (!validPage(page) || !plan.passCount || cursor.index >= plan.passCount)
    return WeaveStatus::InvalidData;
  if (overlap(&cursor, sizeof(cursor), &output, sizeof(output)) ||
      overlap(&end, sizeof(end), &cursor, sizeof(cursor)) ||
      overlap(&end, sizeof(end), &output, sizeof(output)) ||
      overlap(&cursor, sizeof(cursor), output.rasterIndices, size_t(plan.nozzleCount) * 4) ||
      overlap(&cursor, sizeof(cursor), output.polIndices, size_t(plan.nozzleCount) * 2) ||
      overlap(&cursor, sizeof(cursor), output.flags, size_t(plan.nozzleCount)) ||
      overlap(&end, sizeof(end), output.rasterIndices, size_t(plan.nozzleCount) * 4) ||
      overlap(&end, sizeof(end), output.polIndices, size_t(plan.nozzleCount) * 2) ||
      overlap(&end, sizeof(end), output.flags, size_t(plan.nozzleCount)))
    return WeaveStatus::InvalidData;
  if (overlap(&end, sizeof(end), &page, sizeof(page)) ||
      overlap(&end, sizeof(end), &plan, sizeof(plan)) ||
      overlap(&cursor, sizeof(cursor), &page, sizeof(page)) ||
      overlap(&cursor, sizeof(cursor), &plan, sizeof(plan)))
    return WeaveStatus::InvalidData;
  if (cursor.index == plan.passCount - 1) {
    end = true;
    return WeaveStatus::Okay;
  }
  const auto status = normalWeaveSchedule(page, plan, cursor.index + 1, page.referenceChannel,
                                        clipTop, clipBottom, output);
  if (status != WeaveStatus::Okay) return status;
  ++cursor.index;
  cursor.position = output.position;
  end = false;
  return WeaveStatus::Okay;
}

}  // namespace vendor
}  // namespace l310
