#include "vendor_icm_weave.h"

namespace l310 {
namespace vendor {
namespace {

uint32_t status(WeaveStatus value, uint32_t end) {
  switch (value) {
    case WeaveStatus::Okay: return 0;
    case WeaveStatus::EndOfPage: return end;
    case WeaveStatus::Unsupported: return uint32_t(IcmStatus::Unsupported);
    case WeaveStatus::OutputTooSmall: return uint32_t(IcmStatus::OutputTooSmall);
    case WeaveStatus::InvalidData: return uint32_t(IcmStatus::InvalidData);
  }
  return uint32_t(IcmStatus::InvalidData);
}

uint32_t query(void* opaque, uint8_t channel, IcmChannelSchedule& output) {
  auto& context = *static_cast<IcmLayeredWeave*>(opaque);
  auto& runtime = context.runtime;
  if (!context.model || !runtime.active || channel >= runtime.page.colorCount)
    return uint32_t(IcmStatus::InvalidData);
  const auto result = layeredWeaveSchedule(runtime.page, runtime.plan, runtime.cursor.index,
      channel, runtime.clipTop, runtime.clipBottom, runtime.options, context.schedule);
  if (result != WeaveStatus::Okay) return status(result, 221);
  output.schedule = context.schedule;
  output.nozzles = runtime.plan.nozzles;
  output.pitch = runtime.plan.source.pitch;
  output.indexNozzle = runtime.page.ranks[channel];
  output.vertical = runtime.cursor.position;
  return 0;
}

uint32_t next(void* opaque, int32_t& position, bool& terminal) {
  auto& context = *static_cast<IcmLayeredWeave*>(opaque);
  auto& runtime = context.runtime;
  if (!context.model || !runtime.active) return uint32_t(IcmStatus::InvalidData);
  const auto result = layeredWeaveNext(runtime.page, runtime.plan, runtime.clipTop,
      runtime.clipBottom, runtime.options, runtime.cursor, context.schedule, terminal);
  if (result != WeaveStatus::Okay) return status(result, 222);
  if (!terminal) position = runtime.cursor.position;
  return 0;
}

void endPage(void* opaque) {
  static_cast<IcmLayeredWeave*>(opaque)->runtime.active = false;
}

uint32_t inspect(void* opaque, IcmWeaveRuntime& output) {
  const auto& context = *static_cast<IcmLayeredWeave*>(opaque);
  const auto& runtime = context.runtime;
  if (!context.model || runtime.page.colorCount < 1 || runtime.page.colorCount > 16 ||
      runtime.page.referenceChannel >= runtime.page.colorCount ||
      runtime.plan.source.layerCount > 16)
    return uint32_t(IcmStatus::InvalidData);
  output.maximumNozzle = runtime.page.minimumOffset;
  output.currentIndex = runtime.page.referenceChannel;
  output.pitch = runtime.plan.source.pitch;
  output.vertical = runtime.cursor.position;
  output.blankLayer = false;
  for (size_t channel = 0; channel < runtime.page.colorCount; ++channel) {
    output.offsets[channel] = runtime.page.offsets[channel];
    output.indexNozzles[channel] = runtime.page.ranks[channel];
  }
  if (runtime.active)
    for (size_t index = 0; index < runtime.plan.source.layerCount; ++index) {
      const auto& layer = runtime.plan.source.layers[index];
      if (layer.type != 3) continue;
      if (!layer.ranges.data || layer.ranges.count < 2)
        return uint32_t(IcmStatus::InvalidData);
      const uint8_t* data = layer.ranges.data;
      const uint16_t first = uint16_t(data[0]) | uint16_t(uint16_t(data[1]) << 8);
      const uint16_t last = uint16_t(data[2]) | uint16_t(uint16_t(data[3]) << 8);
      output.blankLayer = last > first;
      break;
    }
  return 0;
}

uint32_t change(void* opaque, uint32_t kind, int32_t argument, int32_t& position) {
  auto& context = *static_cast<IcmLayeredWeave*>(opaque);
  if (!context.model || (kind > 3 && kind != UINT32_MAX))
    return uint32_t(IcmStatus::InvalidData);
  const uint8_t selection = kind == UINT32_MAX ? 0 : uint8_t(kind);
  if (context.model->ruleCount < 1 || context.model->ruleCount > 4)
    return uint32_t(IcmStatus::InvalidData);
  if (context.model->modes[selection] < 0) {
    context.runtime.active = false;
    return 242;
  }
  const auto result = changeLayeredWeave(*context.model,
      kind == UINT32_MAX ? -1 : int32_t(kind), argument, context.footer, context.footerCells,
      context.scratch, context.scratchCells, context.runtime, context.schedule, position);
  return status(result, 223);
}

void clip(void* opaque, int32_t top, int32_t bottom) {
  auto& runtime = static_cast<IcmLayeredWeave*>(opaque)->runtime;
  if (top >= 0) runtime.clipTop = top;
  if (bottom >= 0) runtime.clipBottom = bottom;
}

void option(void* opaque, uint16_t mask, bool enabled) {
  auto& flags = static_cast<IcmLayeredWeave*>(opaque)->runtime.options;
  flags = enabled ? uint16_t(flags | mask) : uint16_t(flags & uint16_t(~mask));
}

uint32_t autoBottom(void* opaque, int32_t& first, int32_t& count, int16_t multiple) {
  const auto& context = *static_cast<IcmLayeredWeave*>(opaque);
  if (!context.model) return uint32_t(IcmStatus::InvalidData);
  switch (layeredWeaveAutoBottomRange(*context.model, context.runtime, multiple, first, count)) {
    case WeaveRangeStatus::Okay: return 0;
    case WeaveRangeStatus::MissingLayer: return 241;
    case WeaveRangeStatus::BeforeLayer: return 245;
    case WeaveRangeStatus::Exhausted: return 240;
    case WeaveRangeStatus::InvalidData: return uint32_t(IcmStatus::InvalidData);
  }
  return uint32_t(IcmStatus::InvalidData);
}

}  // namespace

IcmNormalHooks layeredIcmWeaveHooks(IcmLayeredWeave& context) {
  IcmNormalHooks hooks;
  hooks.context = &context;
  hooks.schedule = query;
  hooks.next = next;
  hooks.endPage = endPage;
  hooks.runtime = inspect;
  hooks.change = change;
  hooks.clip = clip;
  hooks.option = option;
  hooks.autoBottomRange = autoBottom;
  return hooks;
}

}  // namespace vendor
}  // namespace l310
