#pragma once

#include <stddef.h>
#include <stdint.h>

namespace l310 {
namespace vendor {

struct Rgb8 {
  uint8_t red;
  uint8_t green;
  uint8_t blue;
};

struct Lut32View {
  const uint32_t* pretable = nullptr;
  const uint32_t* cells = nullptr;
  size_t cellCount = 0;
};

struct RandomState {
  uint32_t words[4] = {544883813u, 562495918u, 1109772984u, 398001691u};
};

struct HorizontalConversion {
  int32_t mode = 0;
  uint32_t samplePattern = 0x22222222u;
  uint32_t advancePattern = 0x22222222u;
  int32_t patternLength = 8;
};

struct RgbxRowPair {
  const uint8_t* rows[2] = {};
  size_t bytes[2] = {};
};

struct InkRowView {
  uint32_t* planes[4] = {};
  size_t wordCount = 0;
  uint32_t* edges = nullptr;
  size_t edgeWordCount = 0;
};

struct Row32Span {
  uint32_t finish = 0;
  size_t consumed = 0;
};

uint32_t nextRandom(RandomState& state);
uint32_t startRandom(RandomState& state);

bool buildPreTable32(const uint16_t positions[32], uint32_t output[256]);
bool buildHorizontalConversion(int32_t mode, HorizontalConversion& output);

// Four samples become four packed C, M, Y, K plane words, in sample order.
bool sampleQuad32(const Lut32View& lut, const Rgb8 samples[4],
                  uint32_t random, uint32_t packed[4]);

// Two RGBx rows become plane words at position / 2 and edge bits at position / 2.
// Successful conversion advances both input cursors; failure leaves all state unchanged.
// Empty rows preserve ink/cursors/random but truncate a partially filled edge block.
bool convertRow32(const Lut32View& lut, const HorizontalConversion& conversion,
                  RgbxRowPair& input, const InkRowView& output,
                  uint32_t begin, uint32_t end, uint32_t& random);

// The outer native converter can produce odd or empty/reversed callback spans.
// Measurement validates every read/write before rendering and preserves span on failure.
bool measureNativeRow32Span(const Lut32View& lut, const HorizontalConversion& conversion,
                            const RgbxRowPair& input, const InkRowView& output,
                            uint32_t begin, uint32_t end, Row32Span& span);
bool convertNativeRow32Span(const Lut32View& lut, const HorizontalConversion& conversion,
                            RgbxRowPair& input, const InkRowView& output,
                            uint32_t begin, uint32_t end, uint32_t& random);

}  // namespace vendor
}  // namespace l310
