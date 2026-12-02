#pragma once

#include "vendor_color.h"
#include "vendor_halftone.h"
#include "vendor_lut.h"

namespace l310 {
namespace vendor {

struct Cmyk4Options {
  uint8_t sourceFormat = 7;
  int32_t horizontalMode = 0;
  uint8_t colors[4] = {1, 2, 3, 0};
};

struct Cmyk4Storage {
  uint32_t* cells = nullptr;
  size_t cellCount = 0;
  uint32_t* pretable = nullptr;
  size_t pretableWords = 0;
};

struct Cmyk4State {
  Lut32View lut;
  HorizontalConversion horizontal;
  uint8_t sourceFormat = 0;
  uint8_t colors[4] = {};
  bool initialized = false;
};

// Rebuilds a four-channel expand-path constructor from a decoded LUT resource.
// Cells, pretable, workspace, state and resource must occupy disjoint storage.
// The cube retains resource channel order even when logical colors repeat or permute.
// Reduction, clear-ink and upstream color-adjustment controls are not supported.
// Failure preserves state and output storage; workspace is scratch.
LutStatus initializeCmyk4(const uint8_t* resource, size_t bytes,
                         const Cmyk4Options& options, const Cmyk4Storage& storage,
                         Cmyk4State& state, LutWorkspace& workspace);
bool convertInitializedCmyk4(const Cmyk4State& state, RgbxRowPair& input,
                            const InkRowView& output, uint32_t begin,
                            uint32_t end, uint32_t& random);

struct Ubec2Resources {
  const uint8_t* sml = nullptr;
  size_t smlBytes = 0;
  const uint8_t* matrix = nullptr;
  size_t matrixBytes = 0;
  const uint8_t* offsets = nullptr;
  size_t offsetBytes = 0;
};

struct Ubec2InitWorkspace {
  SmlTable cumulative;
};

struct Ubec2State {
  SmlTable cumulative;
  UbecMatrixView matrix;
  uint32_t horizontalAdvance = 0;
  uint32_t conversion[256] = {};
  uint32_t offsetX[10] = {};
  uint32_t offsetY[10] = {};
  uint8_t colors[10] = {};
  uint8_t channelCount = 0;
  RandomState working;
  bool initialized = false;
};

// SMB v3 selects one shared three-drop bank and identity conversion tables.
// UBEC v2 cells are borrowed; offsets use the original count-dependent order.
// No native instance, dense bank, conversion buffer or allocator is imported.
// All resources, workspace and state must occupy disjoint storage.
HalftoneStatus initializeUbec2(const Ubec2Resources& resources,
                               const uint8_t* colors, size_t count,
                               Ubec2State& state, Ubec2InitWorkspace& workspace);
HalftoneStatus renderInitializedUbec2(Ubec2State& state,
                                     const HalftoneRowView* input, size_t count,
                                     const TwoBitPlanesOutput& output,
                                     uint32_t x, uint32_t y, uint32_t width,
                                     uint32_t fraction, const RandomState& initial);

struct InkRowsStorage {
  uint32_t* planes = nullptr;
  size_t planeWords = 0;
  uint32_t* edges = nullptr;
  size_t edgeWords = 0;
};

struct InkRowsLayout {
  size_t wordStride = 0;
  size_t planeWords = 0;
  size_t edgeWords = 0;
};

struct InkRowsState {
  InkRowsStorage storage;
  InkRowsLayout layout;
  uint32_t width = 0;
  uint8_t channelCount = 0;
  bool initialized = false;
};

// The bounded native layout includes its twelve-pixel allocation allowance.
// Initialization binds caller-owned storage without defining native-undefined
// initial ink/edge bytes. Failure changes neither state nor buffer contents.
bool measureInkRows(uint32_t width, size_t channels, InkRowsLayout& layout);
bool initializeInkRows(uint32_t width, size_t channels, const InkRowsStorage& storage,
                       InkRowsState& state);
bool getCmyk4InkView(const InkRowsState& state, InkRowView& view);
// A subview starts on a 32-word boundary so its edge bits retain their meaning.
bool getHalftoneInkViews(const InkRowsState& state, size_t firstWord,
                         HalftoneRowView* views, size_t count);

}  // namespace vendor
}  // namespace l310
