#pragma once

#include <stdint.h>

namespace l310 {
inline void rasterTestPixel(uint32_t x, uint32_t y, bool noise, uint8_t* rgb) {
  if (!noise) {
    const uint8_t colors[4][3] = {{0,255,255},{255,0,255},{255,255,0},{0,0,0}};
    const auto* color = colors[(y / 868) % 4];
    for (unsigned c = 0; c < 3; ++c) rgb[c] = color[c];
    return;
  }
  uint32_t value = (x + 1) * 0x9e3779b9u ^ (y + 1) * 0x85ebca6bu;
  value ^= value >> 16;
  value *= 0x7feb352du;
  value ^= value >> 15;
  value *= 0x846ca68bu;
  value ^= value >> 16;
  for (unsigned c = 0; c < 3; ++c) rgb[c] = value >> (c * 8);
}
}  // namespace l310
