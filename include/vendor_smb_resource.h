#pragma once

#include "vendor_smb_correction.h"
#include "vendor_smb_density.h"

namespace l310 {
namespace vendor {

struct SmbIdCorrectionRequest {
  const uint8_t* response = nullptr;
  size_t responseBytes = 0;
  const char* printerName = nullptr;
  size_t printerNameBytes = 0;
  const char* headName = nullptr;
  size_t headNameBytes = 0;
  uint32_t rateIdentifier = 0xffffffffu;
  uint32_t outputKind = 0;
  uint32_t dropMode = 0;
};

struct SmbIdResponseView {
  const uint8_t* ids = nullptr;
  size_t idBytes = 0;
  char printerName[16] = {};
  char headName[16] = {};
  uint32_t outputKind = 0;
  uint32_t dropMode = 0;
  bool active = false;
};

struct SmbOutputLayout {
  uint8_t colors[10] = {};
  uint8_t groups[10] = {};
  uint8_t channelCount = 0;
  uint8_t totalGroups = 0;
  bool supported = false;
};

struct SmbIdChannelMapping {
  uint8_t indices[6][2] = {
      {255, 255}, {255, 255}, {255, 255},
      {255, 255}, {255, 255}, {255, 255}};
  uint8_t groupCount = 0;
  uint8_t indexCount = 0;
};

struct SmbIdConfigSelection {
  SmbIdChannelMapping channels[10];
  uint8_t channelCount = 0;
  uint8_t version = 0;
  bool enabled = false;
};

struct SmbIdRateView {
  SmbIdGroupView channels[10][6];
  uint8_t groupCounts[10] = {};
  uint8_t channelCount = 0;
  bool linear = false;
};

struct SmbIdCorrectionResources {
  const uint8_t* config = nullptr;
  size_t configBytes = 0;
  const uint8_t* rate = nullptr;
  size_t rateBytes = 0;
  uint32_t rateIdentifier = 0xffffffffu;
};

// Caller-owned scratch; allocate outside the task stack on the S3.
struct SmbIdCorrectionWorkspace {
  SmbDensityState pending;
  uint32_t indices[10][256] = {};
  SmbWeightWorkspace weights;
  SmbDensityWorkspace density;
  SmbIdResponseView response;
  SmbIdConfigSelection selection;
  SmbIdRateView rates;
};

// Missing correction IDs/responses and all-zero ID bytes are native no-ops.
// Names are bounded NUL-terminated byte strings, at most 15 non-NUL bytes.
// Failure preserves output; all borrowed spans must be disjoint from output.
HalftoneStatus parseSmbIdResponse(const SmbIdCorrectionRequest& request,
                                SmbIdResponseView& output);

// Pinned original output kinds 0..28, ordinary modes 1/2 and special 34/66.
// Unknown combinations yield supported=false, matching config-v2 no-selection.
HalftoneStatus describeSmbOutput(uint32_t kind, uint32_t dropMode,
                               SmbOutputLayout& output);

// Parses decoded config resource 991, versions 1/2, including first-match dictionaries,
// bank/group selection, color fallback and missing (255) ID selectors.
// Selection is disabled on a native no-match. Native undefined/over-capacity
// mappings are rejected; no input, state or output is changed on rejection.
HalftoneStatus parseSmbIdConfig(const uint8_t* resource, size_t bytes,
                              const SmbIdResponseView& response,
                              const SmbDensityState& state,
                              SmbIdConfigSelection& output);

// Borrows bounded LE16 table/linear curves from a decoded rate resource.
// Missing resource colors use
// identity curves. The native six-group, ten-output-channel limits apply.
HalftoneStatus parseSmbIdRates(const uint8_t* resource, size_t bytes,
                             const SmbDensityState& state,
                             const SmbIdConfigSelection& selection,
                             SmbIdRateView& output);

// Complete response/config/rate/numeric dispatch for one correction resource.
// Each table already corresponds to its density channel. No original parser,
// allocator, resource selector or numeric/rendering callback is invoked.
// Writable state/workspace and all borrowed inputs must be disjoint.
// Failure preserves state; workspace may change. Multi-bank halftone
// construction and production profile selection are separate upstream work.
HalftoneStatus applySmbIdCorrection(const SmbIdCorrectionRequest& request,
                                  const SmbIdCorrectionResources& resources,
                                  const SmbWeightTableView* tables, size_t tableCount,
                                  SmbDensityState& state,
                                  SmbIdCorrectionWorkspace& workspace);

}  // namespace vendor
}  // namespace l310
