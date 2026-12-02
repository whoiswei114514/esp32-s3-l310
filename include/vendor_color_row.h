#pragma once

#include "vendor_color_init.h"

namespace l310 {
namespace vendor {

enum class CmykRowStatus : uint8_t {
  Okay = 0, InvalidAlignment = 11, InvalidData = 19, Unsupported = 20
};

// Ordinary four-channel JFKChangeCmyk, including dummy pixels and odd boundaries.
// Width obeys native expansion alignment. Input cursors are local, not published.
// One source row is repeated vertically; random advances once even for width zero.
// Clear-ink and reduction controls remain unsupported. Rejection is atomic.
CmykRowStatus renderCmyk4Row(const Cmyk4State& state, const RgbxRowPair& input,
                            const InkRowsState& ink, uint32_t width, uint32_t offset,
                            uint8_t sourceRows, RandomState& random);

}  // namespace vendor
}  // namespace l310
