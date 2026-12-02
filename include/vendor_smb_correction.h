#pragma once

#include "vendor_halftone.h"

namespace l310 {
namespace vendor {

struct SmbWeightTableView {
  const uint32_t* rates = nullptr;
  size_t rateWords = 0;
  uint32_t dropSizes[6] = {};
  uint32_t densityCount = 256;
  uint8_t drops = 0;
};

struct SmbIdGroupView {
  const uint8_t* curve = nullptr;
  size_t curveBytes = 0;
  uint8_t indices[2] = {255, 255};
  uint8_t indexCount = 0;
  bool linear = false;
};

struct SmbIdFactors {
  uint32_t values[6] = {65536, 65536, 65536, 65536, 65536, 65536};
  uint8_t count = 0;
};

struct SmbWeightWorkspace {
  uint32_t reference[256] = {};
  uint32_t mapped[256] = {};
};

// Numeric correction only; config/rate-resource selection is not implemented here.
// Uses six-word rate rows and the original unsigned fixed-point arithmetic.
// densityCount is 1..65536. Output and borrowed input spans must be disjoint.
HalftoneStatus calculateSmbWeight(const SmbWeightTableView& table,
                                 const SmbIdFactors& factors, uint32_t density,
                                 uint32_t& output);

// Each group selects one or two ID bytes; 255 denotes a missing selection.
// A missing curve supplies the original identity adjustment. Present curves
// contain 256 LE16 values or two LE16 x/y points. Rejection preserves output.
HalftoneStatus calculateSmbIdFactors(const uint8_t* ids, size_t idBytes,
                                    const SmbIdGroupView* groups, size_t groupCount,
                                    SmbIdFactors& output);

// Inverts adjusted ink weight through the existing 256-position density curve.
// Retains the native moving bracket and rounded unsigned division, including
// its large-denominator branch. Output is committed only after all entries
// succeed. Workspace may change on rejection; all input/output spans and
// descriptors must be disjoint from writable storage.
HalftoneStatus buildSmbWeightIndices(const SmbWeightTableView& table,
                                    const uint32_t* positions, size_t positionWords,
                                    const SmbIdFactors& factors,
                                    uint32_t* output, size_t outputWords,
                                    SmbWeightWorkspace& workspace);

}  // namespace vendor
}  // namespace l310
