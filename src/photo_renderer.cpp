#include "config.h"

#if APP_PRODUCTION || (APP_PHOTO_TEST && defined(APP_NATIVE_RENDERER))
#include "photo_renderer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "l310_escp2.h"
#include <pngle.h>
#include <miniz.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"

#endif

namespace l310 {
namespace {
struct DecodeContext {
  RgbPhoto* photo;
  const RendererHooks* hooks;
  bool done = false;
  bool failed = false;
};

void* allocatePixels(size_t bytes) {
#ifdef ESP_PLATFORM
  return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  return malloc(bytes);
#endif
}

void pngInitialized(pngle_t* decoder, uint32_t width, uint32_t height) {
  auto* context = static_cast<DecodeContext*>(pngle_get_user_data(decoder));
  const uint64_t bytes = uint64_t(width) * height * 3;
  if (!width || !height || width > INT_MAX || height > INT_MAX || bytes > 6 * 1024 * 1024) {
    context->failed = true;
    return;
  }
  auto& photo = *context->photo;
  photo.pixels = static_cast<uint8_t*>(allocatePixels(static_cast<size_t>(bytes)));
  if (!photo.pixels) { context->failed = true; return; }
  memset(photo.pixels, 255, static_cast<size_t>(bytes));
  photo.width = width;
  photo.height = height;
}

void pngDraw(pngle_t* decoder, uint32_t x, uint32_t y, uint32_t width,
             uint32_t height, const uint8_t rgba[4]) {
  auto* context = static_cast<DecodeContext*>(pngle_get_user_data(decoder));
  if (context->failed) return;
  auto& photo = *context->photo;
  if (!photo.pixels || x >= photo.width || y >= photo.height ||
      width > photo.width - x || height > photo.height - y) {
    context->failed = true;
    return;
  }
  uint8_t color[3];
  for (unsigned c = 0; c < 3; ++c) {
    color[c] = (uint32_t(rgba[c]) * rgba[3] + 255u * (255 - rgba[3]) + 127) / 255;
  }
  for (uint32_t row = y; row < y + height; ++row) {
    for (uint32_t column = x; column < x + width; ++column) {
      memcpy(photo.pixels + (size_t(row) * photo.width + column) * 3, color, 3);
    }
  }
}

void pngDone(pngle_t* decoder) {
  static_cast<DecodeContext*>(pngle_get_user_data(decoder))->done = true;
}

}  // namespace

bool decodePhoto(const char* path, RgbPhoto& photo, char* error, size_t capacity,
                 const RendererHooks& hooks) {
  releasePhoto(photo);
  FILE* file = fopen(path, "rb");
  if (!file) { snprintf(error, capacity, "Photo file could not be opened"); return false; }
  pngle_t* decoder = pngle_new();
  if (!decoder) { fclose(file); snprintf(error, capacity, "PNG decoder allocation failed"); return false; }
  DecodeContext context;
  context.photo = &photo;
  context.hooks = &hooks;
  pngle_set_user_data(decoder, &context);
  pngle_set_init_callback(decoder, pngInitialized);
  pngle_set_draw_callback(decoder, pngDraw);
  pngle_set_done_callback(decoder, pngDone);
  uint8_t buffer[4096];
  size_t used = 0;
  while (!context.done && !context.failed) {
    if (hooks.canceled && hooks.canceled(hooks.context)) { context.failed = true; break; }
    const size_t read = fread(buffer + used, 1, sizeof(buffer) - used, file);
    used += read;
    if (!used) break;
    const int consumed = pngle_feed(decoder, buffer, used);
    if (consumed < 0) { context.failed = true; break; }
    if (!consumed && (!read || used == sizeof(buffer))) { context.failed = true; break; }
    used -= consumed;
    if (used) memmove(buffer, buffer + consumed, used);
    if (hooks.yield) hooks.yield(hooks.context);
  }
  const bool okay = context.done && !context.failed && photo.pixels;
  if (!okay) snprintf(error, capacity, "PNG decoding failed: %s", pngle_error(decoder));
  pngle_destroy(decoder);
  fclose(file);
  if (!okay) { releasePhoto(photo); return false; }
  photo.crc32 = mz_crc32(0, photo.pixels, size_t(photo.width) * photo.height * 3);
  return true;
}

void releasePhoto(RgbPhoto& photo) {
#ifdef ESP_PLATFORM
  heap_caps_free(photo.pixels);
#else
  free(photo.pixels);
#endif
  photo = RgbPhoto{};
}

bool describePhotoProfile(uint32_t width, uint32_t height, bool photoPaper,
                          PhotoRenderResult& result, const char* resolution) {
  RasterImage image;
  image.width = width;
  image.height = height;
  if (photoPaper || (resolution && strcmp(resolution, "360dpi"))) {
    result = PhotoRenderResult{};
    strcpy(result.error, "L310 supports only A4 plain paper at 360 dpi");
    return false;
  }
  return escp2::describe(image, result);
}

bool renderPhoto(const char* path, bool photoPaper, const RendererHooks& hooks,
                 PhotoRenderResult& result, const char* resolution) {
  result = PhotoRenderResult{};
  RgbPhoto photo;
  if (!decodePhoto(path, photo, result.error, sizeof(result.error), hooks)) return false;
  RasterImage source;
  source.context = &photo;
  source.width = photo.width;
  source.height = photo.height;
  source.readRow = [](void* context, uint8_t* bytes, size_t length, uint32_t row) {
    const auto& image = *static_cast<RgbPhoto*>(context);
    memcpy(bytes, image.pixels + size_t(row) * image.width * 3, length);
    return true;
  };
  const bool okay = renderRaster(source, photoPaper, hooks, result, resolution);
  result.imageCrc32 = photo.crc32;
  releasePhoto(photo);
  return okay;
}

bool renderRaster(const RasterImage& source, bool photoPaper, const RendererHooks& hooks,
                  PhotoRenderResult& result, const char* resolution) {
  result = PhotoRenderResult{};
  if (!source.readRow || photoPaper || (resolution && strcmp(resolution, "360dpi"))) {
    strcpy(result.error, "Invalid raster source or unsupported print mode");
    return false;
  }
  if (!escp2::describe(source, result)) return false;
  const size_t length = source.width * (source.monochrome ? 1u : 3u);
  auto* row = static_cast<uint8_t*>(allocatePixels(length));
  if (!row) { strcpy(result.error, "Row allocation failed"); return false; }
  escp2::Page page;
  bool okay = page.start(source, hooks, result);
  if (okay) result.workspaceBytes += length;
  for (uint32_t y = 0; okay && y < source.height; ++y) {
    if (!source.readRow(source.context, row, length, y)) {
      strcpy(result.error, "Input row unavailable");
      okay = false;
    } else okay = page.push(row);
  }
  free(row);
  return okay && page.finish();
}
}  // namespace l310
#endif
