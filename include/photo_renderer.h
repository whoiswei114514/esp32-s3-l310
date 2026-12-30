#pragma once

#include <stddef.h>
#include <stdint.h>

namespace l310 {
struct RendererHooks {
  void* context = nullptr;
  bool (*write)(void*, const uint8_t*, size_t) = nullptr;
  bool (*canceled)(void*) = nullptr;
  void (*progress)(void*, uint32_t, uint32_t) = nullptr;
  void (*yield)(void*) = nullptr;
};

struct RgbPhoto {
  uint8_t* pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t crc32 = 0;
};

struct RasterImage {
  void* context = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  bool (*readRow)(void*, uint8_t*, size_t, uint32_t) = nullptr;
  double widthMm = 0;
  double heightMm = 0;
  bool monochrome = false;
  uint8_t ink[3] = {100,100,100};
};

struct PhotoRenderResult {
  bool success = false;
  uint32_t imageWidth = 0;
  uint32_t imageHeight = 0;
  uint32_t imageCrc32 = 0;
  uint32_t sourceRowsRead = 0;
  size_t workspaceBytes = 0;
  uint32_t dpiX = 0;
  uint32_t dpiY = 0;
  uint32_t outputCrc32 = 0;
  uint64_t generatedBytes = 0;
  double paperWidthMm = 0;
  double paperHeightMm = 0;
  double imageWidthMm = 0;
  double imageHeightMm = 0;
  double leftMm = 0;
  double topMm = 0;
  char resolution[64] = {};
  char media[64] = {};
  char error[192] = {};
};

bool decodePhoto(const char* path, RgbPhoto& photo, char* error, size_t capacity,
                 const RendererHooks& hooks = {});
void releasePhoto(RgbPhoto& photo);
bool describePhotoProfile(uint32_t width, uint32_t height, bool photoPaper,
                          PhotoRenderResult& result, const char* resolution = nullptr);
bool renderPhoto(const char* path, bool photoPaper, const RendererHooks& hooks,
                 PhotoRenderResult& result, const char* resolution = nullptr);
bool renderRaster(const RasterImage& image, bool photoPaper, const RendererHooks& hooks,
                  PhotoRenderResult& result, const char* resolution = nullptr);
}  // namespace l310
