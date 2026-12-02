#include "vendor_icm_job.h"

#include <cstring>
#include <initializer_list>
#include <limits>

namespace l310 {
namespace vendor {
namespace {

bool integer(int64_t value) {
  return value >= INT32_MIN && value <= INT32_MAX;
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
bool avoidsWords(const void* target, size_t bytes, const WeaveWords& source) {
  return source.count <= std::numeric_limits<size_t>::max() / 2 &&
      avoids(target, bytes, source.data, source.count * 2);
}
int16_t word(const WeaveWords& source, size_t index) {
  const uint8_t* data = source.data + index * 2;
  const uint16_t value = uint16_t(data[0]) | uint16_t(uint16_t(data[1]) << 8);
  return int16_t(value < 32768 ? int32_t(value) : int32_t(value) - 65536);
}

bool avoidsResources(const PackedPrinterModel& model, const void* target, size_t bytes) {
  const auto& icm = model.icm;
  const auto& weave = model.weave;
  if (!avoids(target, bytes, &model, sizeof(model)) ||
      icm.unitCount > 16 || weave.ruleCount > 4 ||
      !avoids(target, bytes, weave.page.colors, weave.page.colorCount) ||
      !avoids(target, bytes, weave.specialColors, weave.specialColorCount))
    return false;
  for (const auto& table : icm.globalTables)
    if (!avoids(target, bytes, table.data, table.bytes)) return false;
  for (size_t index = 0; index < icm.unitCount; ++index)
    if (!avoidsWords(target, bytes, icm.units[index].positions) ||
        !avoids(target, bytes, icm.units[index].pol.data, icm.units[index].pol.bytes))
      return false;
  for (const auto& source : {icm.pol.first, icm.pol.second, icm.similarMasks,
      icm.extra.values, icm.mask.colors, icm.mask.offsets,
      icm.paletteSources, icm.paletteDestinations, model.esc.commands,
      model.esc.additionalSources, model.esc.additionalDestinations})
    if (!avoids(target, bytes, source.data, source.bytes)) return false;
  for (const auto& source : {icm.expansionKeys, icm.expansionData, icm.alternate,
      weave.page.physicalOffsets, weave.physicalAdjustments})
    if (!avoidsWords(target, bytes, source)) return false;
  for (size_t index = 0; index < weave.ruleCount; ++index) {
    const auto& rule = weave.rules[index];
    if (rule.layerCount > 16) return false;
    for (const auto& source : {rule.headOffsets, rule.headFeeds, rule.headFlags,
        rule.headAdjustments, rule.headIndices, rule.footerFeeds,
        rule.footerAdjustments, rule.footerIndices})
      if (!avoidsWords(target, bytes, source)) return false;
    for (size_t layer = 0; layer < rule.layerCount; ++layer)
      for (const auto& source : {rule.layers[layer].feeds, rule.layers[layer].ranges,
          rule.layers[layer].horizontal, rule.layers[layer].masks, rule.layers[layer].pol})
        if (!avoidsWords(target, bytes, source)) return false;
  }
  return true;
}

struct Ranges {
  const void* pointers[64] = {};
  size_t sizes[64] = {};
  size_t count = 0;
  bool add(const void* pointer, size_t bytes) {
    if (count == 64 || !span(pointer, bytes)) return false;
    pointers[count] = pointer;
    sizes[count++] = bytes;
    return true;
  }
  bool separate() const {
    for (size_t first = 0; first < count; ++first)
      for (size_t second = 0; second < first; ++second)
        if (!avoids(pointers[first], sizes[first], pointers[second], sizes[second]))
          return false;
    return true;
  }
};

bool addStorage(const IcmJobSizing& sizing, const RasterBuffer& buffer,
                const IcmJobStorage& storage, Ranges& ranges) {
  if (!ranges.add(storage.masks, size_t(sizing.bufferingRows) * 2) ||
      !ranges.add(storage.raster, sizing.print.rasterBytes) ||
      !ranges.add(storage.blank, sizing.print.blankBytes) ||
      !ranges.add(storage.scratch, size_t(sizing.print.rasterBytes) * 2) ||
      !ranges.add(storage.cached, size_t(sizing.print.rasterBytes) * 2) ||
      !ranges.add(storage.colors, sizing.colorBytes) ||
      !ranges.add(storage.monoColors, sizing.monoColorBytes))
    return false;
  for (size_t plane = 0; plane < buffer.planeCount; ++plane) {
    const auto& block = buffer.planes[plane];
    if (!ranges.add(block.raster, sizing.buffer.planeBytes) ||
        !ranges.add(block.leading, size_t(sizing.bufferingRows) * 4) ||
        !ranges.add(block.trailing, size_t(sizing.bufferingRows) * 4))
      return false;
  }
  return true;
}

IcmJobStorage storageView(const IcmJob& job) {
  IcmJobStorage result;
  result.masks = job.buffer.masks;
  result.raster = job.raster.output.raster;
  result.blank = const_cast<uint8_t*>(job.raster.output.blank);
  result.scratch = job.framing.scratch;
  result.cached = job.framing.cached;
  result.colors = job.colorStorage;
  result.monoColors = job.monoColorStorage;
  return result;
}

bool bound(const IcmJob& job) {
  return job.ready && job.source && job.raster.output.model == &job.model &&
      job.raster.output.buffer == &job.buffer && job.raster.inputBuffer == &job.buffer &&
      job.raster.output.framing == &job.framing && job.framing.model == &job.source->esc;
}

bool pageStorage(const IcmJob& job, const IcmLayeredWeave& weave,
                 const uint8_t* colors, size_t count) {
  if (weave.footerCells > std::numeric_limits<size_t>::max() / sizeof(WeaveFooterCell) ||
      weave.scratchCells > std::numeric_limits<size_t>::max() / sizeof(WeaveFooterCell) ||
      weave.schedule.capacity < 1 || weave.schedule.capacity > 32767 ||
      reinterpret_cast<uintptr_t>(weave.footer) % alignof(WeaveFooterCell) ||
      reinterpret_cast<uintptr_t>(weave.scratch) % alignof(WeaveFooterCell) ||
      reinterpret_cast<uintptr_t>(weave.schedule.rasterIndices) % alignof(int32_t) ||
      reinterpret_cast<uintptr_t>(weave.schedule.polIndices) % alignof(int16_t))
    return false;
  Ranges ranges;
  if (!ranges.add(&job, sizeof(job)) ||
      !addStorage(job.sizing, job.buffer, storageView(job), ranges) ||
      !ranges.add(&weave, sizeof(weave)) ||
      !ranges.add(weave.footer, weave.footerCells * sizeof(WeaveFooterCell)) ||
      !ranges.add(weave.scratch, weave.scratchCells * sizeof(WeaveFooterCell)) ||
      !ranges.add(weave.schedule.rasterIndices, weave.schedule.capacity * 4) ||
      !ranges.add(weave.schedule.polIndices, weave.schedule.capacity * 2) ||
      !ranges.add(weave.schedule.flags, weave.schedule.capacity) ||
      !ranges.separate())
    return false;
  for (size_t index = 0; index < ranges.count; ++index)
    if (!avoidsResources(*job.source, ranges.pointers[index], ranges.sizes[index]) ||
        !avoids(ranges.pointers[index], ranges.sizes[index], colors, count))
      return false;
  return true;
}

uint32_t weaveStatus(WeaveStatus status) {
  switch (status) {
    case WeaveStatus::Okay: return 0;
    case WeaveStatus::OutputTooSmall: return uint32_t(IcmStatus::OutputTooSmall);
    case WeaveStatus::Unsupported: return uint32_t(IcmStatus::Unsupported);
    case WeaveStatus::InvalidData:
    case WeaveStatus::EndOfPage: return uint32_t(IcmStatus::InvalidData);
  }
  return uint32_t(IcmStatus::InvalidData);
}

uint32_t failPage(IcmJob& job, IcmLayeredWeave& weave, uint32_t status) {
  weave.runtime.active = false;
  job.raster.page.pageState = 4;
  return status;
}

IcmStatus validateModel(const PackedPrinterModel& source, const IcmJobOptions& options,
                        PackedIcmModel& controlled) {
  if (!options.rowBytes || options.height <= 0 ||
      options.channels < 1 || options.channels > 16)
    return IcmStatus::InvalidData;
  const auto status = prepareIcmJobControls(source.weave, source.icm, options.kind,
      options.flags, options.physicalAdjustment, controlled);
  if (status != IcmStatus::Okay) return status;
  if (controlled.similarEnabled || controlled.extra.enabled || controlled.correction.enabled ||
      controlled.mask.enabled || controlled.pageFlags[1] || source.weave.page.specialColors ||
      source.weave.page.selectedChannelsOnly || source.weave.page.physicalAdjustment)
    return IcmStatus::Unsupported;
  const auto height = int64_t(options.height) - controlled.variantValues[1] -
                      controlled.variantValues[0];
  if (!integer(int64_t(options.height) - controlled.variantValues[1]) ||
      !integer(height) || height <= 0 ||
      controlled.paletteSources.bytes < 1 || controlled.paletteSources.bytes > 32767 ||
      controlled.paletteSources.bytes != controlled.paletteDestinations.bytes ||
      !span(controlled.paletteSources.data, controlled.paletteSources.bytes) ||
      !span(controlled.paletteDestinations.data, controlled.paletteDestinations.bytes) ||
      controlled.planeCount > 16)
    return IcmStatus::InvalidData;
  if (controlled.pol.enabled &&
      (controlled.resolution[3] <= 0 || controlled.pol.first.bytes > 32767 ||
       !span(controlled.pol.first.data, controlled.pol.first.bytes) ||
       !integer(int64_t(controlled.pol.parameters[1]) - controlled.pol.parameters[0]) ||
       ((controlled.pol.kind & 4u) &&
        (controlled.pol.second.bytes < 1 || controlled.pol.second.bytes > 32767 ||
         !span(controlled.pol.second.data, controlled.pol.second.bytes)))))
    return IcmStatus::InvalidData;
  if (controlled.alternateEnabled &&
      (controlled.alternateKind <= 0 || controlled.alternate.count < 1 ||
       controlled.alternate.count > 32767 ||
       !span(controlled.alternate.data, controlled.alternate.count * 2)))
    return IcmStatus::InvalidData;
  return IcmStatus::Okay;
}

}  // namespace

IcmStatus measureIcmJob(const PackedPrinterModel& source, const IcmJobOptions& options,
                       IcmJobSizing& output) {
  if (!avoidsResources(source, &output, sizeof(output)) ||
      !avoids(&output, sizeof(output), &options, sizeof(options)))
    return IcmStatus::InvalidData;
  PackedIcmModel controlled;
  const auto valid = validateModel(source, options, controlled);
  if (valid != IcmStatus::Okay) return valid;
  IcmJobSizing result;
  const auto measured = measureIcmPrintLayout(source, options.rowBytes, result.print);
  if (measured != IcmStatus::Okay) return measured;
  result.bufferingRows = uint32_t(controlled.variantScratchBytes);
  if (result.print.rasterBytes > 32767 ||
      measureRasterBuffer(result.bufferingRows, result.print.pitch, options.channels,
                          result.buffer) != RasterBufferStatus::Okay)
    return IcmStatus::InvalidData;
  result.colorBytes = options.channels;
  result.monoColorBytes = controlled.pol.enabled ?
      uint32_t((controlled.pol.kind & 4u) ? controlled.pol.second.bytes : 1) : 0;
  output = result;
  return IcmStatus::Okay;
}

IcmStatus initializeIcmJob(const PackedPrinterModel& source, const IcmJobOptions& options,
                          const IcmJobStorage& storage, EscWrite write, void* context,
                          IcmJob& output) {
  if (!avoidsResources(source, &output, sizeof(output)) ||
      !avoids(&output, sizeof(output), &options, sizeof(options)) ||
      !avoids(&output, sizeof(output), &storage, sizeof(storage)) ||
      !avoids(&output, sizeof(output), storage.planes,
              size_t(options.channels) * sizeof(*storage.planes)) || output.ready)
    return IcmStatus::InvalidData;
  IcmJobSizing sizing;
  const auto measured = measureIcmJob(source, options, sizing);
  if (measured != IcmStatus::Okay) return measured;
  RasterBuffer buffer;
  const auto buffered = initializeRasterBuffer(sizing.bufferingRows, sizing.print.pitch,
      options.channels, storage.planes, storage.planeCount, storage.masks,
      storage.maskCells, buffer);
  if (buffered != RasterBufferStatus::Okay)
    return buffered == RasterBufferStatus::StorageTooSmall ?
        IcmStatus::OutputTooSmall : IcmStatus::InvalidData;
  if (storage.rasterBytes < sizing.print.rasterBytes ||
      storage.blankBytes < sizing.print.blankBytes ||
      storage.colorBytes < sizing.colorBytes || storage.monoColorBytes < sizing.monoColorBytes)
    return IcmStatus::OutputTooSmall;
  EscFraming framing;
  const auto framed = initializeEscFraming(source.esc, uint8_t(source.icm.resolution[2]),
      sizing.print.rasterBytes, write, context, storage.scratch, storage.scratchBytes,
      storage.cached, storage.cachedBytes, framing);
  if (framed != EscStatus::Okay)
    return framed == EscStatus::OutputTooSmall ? IcmStatus::OutputTooSmall : IcmStatus::InvalidData;
  Ranges ranges;
  if (!ranges.add(&output, sizeof(output)) ||
      !addStorage(sizing, buffer, storage, ranges) || !ranges.separate())
    return IcmStatus::InvalidData;
  for (size_t index = 0; index < ranges.count; ++index)
    if (!avoidsResources(source, ranges.pointers[index], ranges.sizes[index]) ||
        !avoids(ranges.pointers[index], ranges.sizes[index], &options, sizeof(options)) ||
        !avoids(ranges.pointers[index], ranges.sizes[index], &storage, sizeof(storage)) ||
        !avoids(ranges.pointers[index], ranges.sizes[index], storage.planes,
                size_t(options.channels) * sizeof(*storage.planes)))
      return IcmStatus::InvalidData;
  PackedIcmModel controlled;
  const auto valid = validateModel(source, options, controlled);
  if (valid != IcmStatus::Okay) return valid;

  output.source = &source;
  output.model = controlled;
  output.options = options;
  output.sizing = sizing;
  output.buffer = buffer;
  output.framing = framing;
  output.colorStorage = storage.colors;
  output.monoColorStorage = storage.monoColors;
  std::memset(output.physicalColors, 0, sizeof(output.physicalColors));
  std::memset(output.planeMap, 0, sizeof(output.planeMap));
  for (size_t index = 0; index < controlled.planeCount; ++index)
    output.planeMap[index * 2] = uint8_t(index);
  output.raster = IcmNormalRaster();
  auto& raster = output.raster;
  raster.output.model = &output.model;
  raster.output.buffer = &output.buffer;
  raster.output.framing = &output.framing;
  raster.output.jump = sizing.print.jump;
  raster.output.nozzleStep = 0;
  raster.output.raster = storage.raster;
  raster.output.rasterBytes = sizing.print.rasterBytes;
  raster.output.blank = storage.blank;
  raster.output.blankBytes = sizing.print.blankBytes;
  if (controlled.planeCount) {
    raster.output.remap.planes = 1;
    raster.output.remap.units.data = output.planeMap;
    raster.output.remap.units.count = controlled.planeCount;
  }
  raster.inputBuffer = &output.buffer;
  raster.horizontal.alignment = int32_t(sizing.print.alignment);
  raster.horizontal.pitch = int32_t(sizing.print.pitch);
  raster.horizontal.repeat = sizing.print.jump.repeat;
  raster.channels = options.channels;
  raster.colors = storage.colors;
  raster.colorStride = 1;
  raster.colorBytes = sizing.colorBytes;
  raster.pol.colors = storage.monoColors;
  raster.pol.colorBytes = sizing.monoColorBytes;
  raster.pol.changePosition = 0;
  raster.page.cycle = 0;
  raster.page.monoMode = 0;
  raster.page.jobKind = options.kind;
  raster.declaredHeight = options.height;
  std::memset(storage.raster, 0, sizing.print.rasterBytes);
  std::memset(storage.blank, 0, sizing.print.blankBytes);
  output.ready = true;
  return IcmStatus::Okay;
}

uint32_t startIcmJobPage(IcmJob& job, IcmLayeredWeave& weave, int32_t left,
                        const uint8_t* colors, size_t colorCount) {
  if (!job.ready) return 1;
  if (!bound(job)) return uint32_t(IcmStatus::InvalidData);
  if (job.raster.page.pageState != 1) return 51;
  if (!colors || left < 0) {
    job.raster.page.pageState = 4;
    return 11;
  }
  if (colorCount != job.options.channels || !span(colors, colorCount) ||
      !pageStorage(job, weave, colors, colorCount))
    return uint32_t(IcmStatus::InvalidData);
  const auto& model = job.model;
  const int64_t window = int64_t(job.sizing.print.alignment) * 8 / model.resolution[2];
  const int64_t origin = window * (left / window);
  const int64_t remainder = int64_t(left) - origin;
  const int64_t offset = remainder * model.resolution[2] / 8;
  if (!integer(window) || !integer(origin) || !integer(offset) ||
      uint64_t(offset) + job.options.rowBytes > job.buffer.pitch)
    return uint32_t(IcmStatus::InvalidData);
  job.raster.page.pageState = 2;
  for (size_t channel = 0; channel < colorCount; ++channel) {
    size_t index = 0;
    while (index < model.paletteSources.bytes && model.paletteSources.data[index] != colors[channel])
      ++index;
    if (index == model.paletteSources.bytes) return failPage(job, weave, 12);
    job.physicalColors[channel] = model.paletteDestinations.data[index];
  }

  auto& raster = job.raster;
  raster.page.height = job.options.height - model.variantValues[1] - model.variantValues[0];
  raster.page.pass = 0;
  raster.bufferedRows = 0;
  raster.acceptedRows = 0;
  raster.nextInputRow = 0;
  raster.heightChanged = false;
  raster.terminal = false;
  raster.transferPending = model.variantFlags[3] != 0;
  raster.blankSkipping = model.variantFlags[0] != 0;
  raster.autoBottom = model.variantFlags[1] != 0;
  if (raster.blankSkipping) {
    raster.blank.position = 0;
    raster.blank.end = 0;
    raster.blank.pending = false;
  }
  raster.horizontal.origin = int32_t(origin);
  raster.output.jump.fraction = uint8_t(remainder % (8 / model.resolution[2]));
  WeavePage page;
  const auto prepared = prepareWeavePage(job.source->weave.page, raster.page.height,
                                         job.physicalColors, colorCount, page);
  if (prepared != WeaveStatus::Okay) return failPage(job, weave, weaveStatus(prepared));
  weave.model = &job.source->weave;
  const auto started = startLayeredWeave(page, *weave.model, 0,
      weave.footer, weave.footerCells, weave.scratch, weave.scratchCells, weave.runtime);
  if (started != WeaveStatus::Okay) return failPage(job, weave, weaveStatus(started));
  raster.page.position = weave.runtime.cursor.position;
  raster.page.maximumNozzle = page.minimumOffset;
  raster.output.nozzleStep = 1;
  if (model.expansionEnabled) {
    raster.expansionRow = 0;
    raster.expansionPass = 0;
  }

  uint16_t colorMask = 0;
  raster.pol.changePosition = INT32_MAX;
  raster.pol.nextSearch = 0;
  if (model.pol.enabled) {
    raster.pol.delayedColor = false;
    raster.page.monoMode = 1;
    raster.page.cycle = model.resolution[3];
    raster.pol.monoRun = model.pol.parameters[1] - model.pol.parameters[0];
    raster.pol.bandRows = job.source->weave.adjustmentParameters[0];
    raster.pol.bandTail = 0;
    const auto& plan = weave.runtime.plan;
    for (size_t index = 0; index < plan.source.layerCount; ++index) {
      const auto& layer = plan.source.layers[index];
      if (layer.type != 1) continue;
      for (size_t feed = 0; feed < layer.feeds.count; ++feed)
        if (raster.pol.bandTail < word(layer.feeds, feed))
          raster.pol.bandTail = word(layer.feeds, feed);
      break;
    }
    uint16_t bit = 1;
    for (size_t channel = 0; channel < colorCount; ++channel) {
      colorMask = uint16_t(colorMask | bit);
      for (size_t index = 0; index < model.pol.first.bytes; ++index)
        if (job.physicalColors[channel] == model.pol.first.data[index]) {
          colorMask = uint16_t(colorMask ^ bit);
          raster.pol.channel = int16_t(channel);
        }
      bit = uint16_t(uint32_t(bit) * 2);
    }
    const int64_t movement = int64_t(model.pol.parameters[2]) -
                             page.offsets[size_t(raster.pol.channel)];
    if (!integer(movement)) return failPage(job, weave, uint32_t(IcmStatus::InvalidData));
    raster.pol.headMovement = int32_t(movement);
    weave.runtime.options = uint16_t(weave.runtime.options & uint16_t(~4u));
  }
  for (size_t channel = 0; channel < colorCount; ++channel)
    job.colorStorage[channel] = job.physicalColors[channel];
  if (model.pol.enabled) {
    if (model.pol.kind & 4u)
      std::memcpy(job.monoColorStorage, model.pol.second.data, job.sizing.monoColorBytes);
    else
      job.monoColorStorage[0] = job.physicalColors[size_t(raster.pol.channel)];
  }
  const auto buffering = updateIcmBuffering(model, raster.page);
  if (buffering != IcmStatus::Okay) return failPage(job, weave, uint32_t(buffering));

  if (raster.blankSkipping) {
    const auto& runtime = weave.runtime;
    if (runtime.plan.footerPasses) {
      const auto queried = layeredWeaveSchedule(runtime.page, runtime.plan,
          runtime.plan.headPasses + runtime.plan.normalPasses, runtime.page.referenceChannel,
          runtime.clipTop, runtime.clipBottom, runtime.options, weave.schedule);
      if (queried != WeaveStatus::Okay) return failPage(job, weave, 224);
      raster.blank.limited = true;
      raster.blank.limit = weave.schedule.position;
    } else raster.blank.limited = false;
    for (size_t index = 0; index < runtime.plan.source.layerCount; ++index)
      if (runtime.plan.source.layers[index].type == 1)
        raster.blank.minimumPosition = runtime.plan.layers[index].begin;
  }
  if (raster.autoBottom) {
    const auto extent = layeredWeaveAutoBottomHeight(*weave.model, page.height,
                                                    weave.runtime.autoBottomHeight);
    if (extent != WeaveStatus::Okay) return failPage(job, weave, weaveStatus(extent));
    if (raster.blankSkipping) {
      const int64_t limit = int64_t(page.minimumOffset) -
          (int64_t(job.source->weave.adjustmentParameters[0]) - 1) *
              weave.runtime.plan.source.pitch +
          weave.runtime.autoBottomHeight - 2;
      if (!integer(limit)) return failPage(job, weave, uint32_t(IcmStatus::InvalidData));
      if (!raster.blank.limited || raster.blank.limit > limit) {
        raster.blank.limited = true;
        raster.blank.limit = int32_t(limit);
      }
    }
  }
  const auto buffered = startRasterBuffer(job.buffer, job.options.rowBytes, int32_t(offset),
                                           0, 0, colorMask, raster.pol.monoRun);
  if (buffered != RasterBufferStatus::Okay)
    return failPage(job, weave, uint32_t(IcmStatus::InvalidData));
  startEscPage(job.framing, page.initialPosition);
  if (model.alternateEnabled) {
    raster.alternatePosition = page.initialPosition;
    const int64_t numerator = (int64_t(raster.page.position) - page.initialPosition) *
                              model.alternateKind + model.resolution[1] - 1;
    const int64_t movement = numerator / model.resolution[1] + word(model.alternate, 0);
    if (!integer(numerator) || !integer(movement))
      return failPage(job, weave, uint32_t(IcmStatus::InvalidData));
    raster.alternatePosition = raster.page.position;
    raster.alternatePass = 1;
    accumulateEscVertical(job.framing, int32_t(movement));
  }
  const bool transferComplete = model.variantFlags[3] && job.options.kind == 2 &&
                                (job.options.flags & 1u);
  if (transferComplete) raster.transferPending = false;
  const auto initialized = sendEscInitialize(job.framing, raster.page.position, transferComplete);
  return initialized == EscStatus::Okay ? 0 : failPage(job, weave, uint32_t(initialized));
}

uint32_t drawIcmJobData(IcmJob& job, IcmLayeredWeave& weave, const IcmRasterInput* input) {
  if (!job.ready) return 1;
  if (!bound(job) || weave.model != &job.source->weave) return uint32_t(IcmStatus::InvalidData);
  return drawIcmNormalData(job.raster, layeredIcmWeaveHooks(weave), input);
}

uint32_t endIcmJobPage(IcmJob& job, IcmLayeredWeave& weave) {
  if (!job.ready) return 1;
  if (!bound(job) || weave.model != &job.source->weave) return uint32_t(IcmStatus::InvalidData);
  return endIcmNormalPage(job.raster, layeredIcmWeaveHooks(weave));
}

uint32_t getIcmJobValue(const IcmJob& job, int32_t selector, void* output, size_t outputBytes) {
  if (!job.ready || !output || (selector != 0 && selector != 1)) return 22;
  if (!bound(job) || !span(output, outputBytes) || outputBytes < (selector == 0 ? 16u : 12u))
    return uint32_t(IcmStatus::InvalidData);
  const auto state = job.raster.page.pageState;
  if ((selector == 0 && state != 1 && state != 2) || (selector == 1 && state != 2))
    return 54;
  const auto& weave = job.source->weave;
  const int16_t ruleIndex = weave.modes[0];
  if (weave.ruleCount < 1 || weave.ruleCount > 4 ||
      ruleIndex < 0 || ruleIndex >= weave.ruleCount)
    return uint32_t(IcmStatus::InvalidData);
  const auto& rule = weave.rules[ruleIndex];
  if (!rule.footerFlag) return 61;
  if (job.model.variantFlags[0]) return 62;
  if (selector == 1) return uint32_t(IcmStatus::Unsupported);
  if (rule.layerCount > 16 || !avoidsResources(*job.source, output, outputBytes) ||
      !avoids(output, outputBytes, &job, sizeof(job)))
    return uint32_t(IcmStatus::InvalidData);
  Ranges ranges;
  if (!addStorage(job.sizing, job.buffer, storageView(job), ranges))
    return uint32_t(IcmStatus::InvalidData);
  for (size_t index = 0; index < ranges.count; ++index)
    if (!avoids(output, outputBytes, ranges.pointers[index], ranges.sizes[index]))
      return uint32_t(IcmStatus::InvalidData);
  bool top = false, bottom = false;
  for (size_t index = 0; index < rule.layerCount; ++index) {
    top = top || rule.layers[index].type == 0;
    bottom = bottom || rule.layers[index].type == 2;
  }
  const bool automatic = weave.modes[3] >= 0;
  const uint32_t skip = job.options.kind == 2 ? uint32_t(job.model.variantValues[0]) : 0;
  auto* data = static_cast<uint8_t*>(output);
  for (unsigned index = 0; index < 4; ++index)
    data[4 + index] = uint8_t(skip >> (index * 8));
  data[12] = uint8_t(top);
  data[13] = uint8_t(bottom || automatic);
  data[14] = uint8_t(automatic);
  return 0;
}

void abortIcmJob(IcmJob& job, IcmLayeredWeave& weave) {
  if (!bound(job)) return;
  if (job.raster.page.pageState == 2) {
    if (weave.model != &job.source->weave) return;
    weave.runtime.active = false;
    job.raster.page.pageState = 1;
  }
  if (job.raster.page.pageState == 1) endIcmJob(job);
}

void endIcmJob(IcmJob& job) {
  if (job.ready && (job.raster.page.pageState == 1 || job.raster.page.pageState == 4)) {
    job.ready = false;
    job.source = nullptr;
    job.raster.output.model = nullptr;
    job.raster.output.buffer = nullptr;
    job.raster.output.framing = nullptr;
    job.raster.inputBuffer = nullptr;
    job.framing.model = nullptr;
  }
}

}  // namespace vendor
}  // namespace l310
