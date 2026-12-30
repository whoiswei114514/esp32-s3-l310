#pragma once

#include "photo_renderer.h"

namespace l310 {
namespace escp2 {
// A4, units of 1/360 inch. Reserve room above the image for the staggered
// colour banks. See docs/L310-ESC-P2.md for assumptions and paper checks.
constexpr int dpi = 360;
constexpr int left = 46, top = 246;
constexpr int width = 2884, height = 3918;
constexpr int sideMargin = 325, topMargin = 1736, bottomMargin = 318;  // 0.01 mm
constexpr int maxInputWidth = 5100, maxInputHeight = 7100;
constexpr int band = 118;

// rows are supplied in source order, without keeping the page in memory.
class Page {
 public:
  Page() = default;
  ~Page();
  Page(const Page&) = delete;
  Page& operator=(const Page&) = delete;
  bool start(const RasterImage&, const RendererHooks&, PhotoRenderResult&);
  bool push(const uint8_t* row);  // null means white
  bool finish();

 private:
  bool emit(const uint8_t*, size_t);
  bool passes();
  bool plane(int channel, int first);
  uint8_t* line(int channel, int row);
  bool fail(const char*);
  RasterImage image_;
  RendererHooks hooks_;
  PhotoRenderResult* result_ = nullptr;
  uint8_t* memory_ = nullptr;
  uint8_t* planes_[4] = {};
  uint8_t* scratch_ = nullptr;
  uint16_t* xmap_ = nullptr;
  int w_ = 0, h_ = 0, stride_ = 0;
  int y_ = 0, base_ = 0, feed_ = 0;
  bool finished_ = false;
};

bool describe(const RasterImage&, PhotoRenderResult&);
}  // namespace escp2
}  // namespace l310
