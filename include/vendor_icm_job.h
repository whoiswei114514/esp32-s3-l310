#pragma once

#include "vendor_icm_weave.h"

namespace l310 {
namespace vendor {

struct IcmJobOptions {
  uint32_t rowBytes = 0;
  int32_t height = 0;
  uint8_t channels = 0;
  uint8_t kind = 1;
  uint32_t flags = 0;
  int16_t physicalAdjustment = 0;
};

struct IcmJobSizing {
  IcmPrintLayout print;
  RasterBufferSizing buffer;
  uint32_t bufferingRows = 0;
  uint32_t colorBytes = 0;
  uint32_t monoColorBytes = 0;
};

struct IcmJobStorage {
  const RasterBufferPlane* planes = nullptr;
  size_t planeCount = 0;
  uint16_t* masks = nullptr;
  size_t maskCells = 0;
  uint8_t* raster = nullptr;
  size_t rasterBytes = 0;
  uint8_t* blank = nullptr;
  size_t blankBytes = 0;
  uint8_t* scratch = nullptr;
  size_t scratchBytes = 0;
  uint8_t* cached = nullptr;
  size_t cachedBytes = 0;
  uint8_t* colors = nullptr;
  size_t colorBytes = 0;
  uint8_t* monoColors = nullptr;
  size_t monoColorBytes = 0;
};

struct IcmJob {
  const PackedPrinterModel* source = nullptr;
  PackedIcmModel model;
  IcmJobOptions options;
  IcmJobSizing sizing;
  RasterBuffer buffer;
  EscFraming framing;
  IcmNormalRaster raster;
  uint8_t physicalColors[16] = {};
  uint8_t planeMap[32] = {};
  uint8_t* colorStorage = nullptr;
  uint8_t* monoColorStorage = nullptr;
  bool ready = false;
};

// Restores supported ordinary/POL IRAC construction without native allocations.
// The model/resources and all storage remain caller-owned. An initialized job
// must retain its address, and storage must remain live until endIcmJob.
// Treat options, model data and storage bindings as read-only after initialization.
// Schedule/footer storage is supplied separately when the page starts.
// Invalid inputs leave job/storage unchanged. Raster and blank buffers are
// zeroed; unsupplied RBM masks/bounds and EPC scratch/cache are not invented.
IcmStatus measureIcmJob(const PackedPrinterModel& source, const IcmJobOptions& options,
                       IcmJobSizing& output);
IcmStatus initializeIcmJob(const PackedPrinterModel& source, const IcmJobOptions& options,
                          const IcmJobStorage& storage, EscWrite write, void* context,
                          IcmJob& output);

// Independently maps the source palette and initializes page/POL/blank controls,
// jump fraction, layered scheduling, RBM and EPC. Native write failures retain
// emitted bytes/partial state and end the page. Unsafe storage and horizontal
// overflow inputs are rejected before mutation, unlike unsafe native paths.
// Similar/merged/special-color and dynamic correction construction are rejected.
uint32_t startIcmJobPage(IcmJob& job, IcmLayeredWeave& weave, int32_t left,
                        const uint8_t* colors, size_t colorCount);
uint32_t drawIcmJobData(IcmJob& job, IcmLayeredWeave& weave, const IcmRasterInput* input);
uint32_t endIcmJobPage(IcmJob& job, IcmLayeredWeave& weave);

// GetValue restores native lifecycle/unsupported-BRS errors and selector-0
// BRS information (only output bytes 4..7 and 12..14 are written).
// Selector-1 lower-position correction/gap computation remains unsupported.
uint32_t getIcmJobValue(const IcmJob& job, int32_t selector, void* output, size_t outputBytes);
void abortIcmJob(IcmJob& job, IcmLayeredWeave& weave);

// Like IRAC_EndJob, an active page is not implicitly flushed or freed.
// After a not-started or ended page this releases references, not caller storage.
void endIcmJob(IcmJob& job);

}  // namespace vendor
}  // namespace l310
