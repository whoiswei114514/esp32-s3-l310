#include "config.h"

#if APP_PRODUCTION || (APP_PHOTO_TEST && defined(APP_NATIVE_RENDERER))
#include "photo_renderer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <gutenprint/gutenprint.h>
#include <pngle.h>
#include <miniz.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
extern "C" bool l310_gp_initialize_memory(void);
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

bool hasChoice(stp_vars_t* variables, const char* parameter, const char* choice) {
  stp_parameter_t description;
  stp_describe_parameter(variables, parameter, &description);
  bool found = false;
  if (description.p_type == STP_PARAMETER_TYPE_STRING_LIST && description.bounds.str) {
    for (size_t i = 0; i < stp_string_list_count(description.bounds.str); ++i) {
      if (strcmp(stp_string_list_param(description.bounds.str, i)->name, choice) == 0) found = true;
    }
  }
  stp_parameter_description_destroy(&description);
  return found;
}

stp_vars_t* profile(uint32_t width, uint32_t height, bool photoPaper,
                    PhotoRenderResult& result, const char* requestedResolution,
                    double widthMm = 0, double heightMm = 0) {
  static bool initialized = false;
  if (!initialized) {
#ifdef ESP_PLATFORM
    if (!l310_gp_initialize_memory()) {
      snprintf(result.error, sizeof(result.error), "Gutenprint parameter heap allocation failed");
      return nullptr;
    }
#endif
    if (stp_init() != 0) {
      snprintf(result.error, sizeof(result.error), "Gutenprint initialization failed");
      return nullptr;
    }
    initialized = true;
  }
  const stp_printer_t* printer = stp_get_printer_by_driver("escp2-l310");
  if (!printer) {
    snprintf(result.error, sizeof(result.error), "L310 profile was not loaded");
    return nullptr;
  }
  stp_vars_t* variables = stp_vars_create_copy(stp_printer_get_defaults(printer));
  if (!variables) return nullptr;
  stp_set_printer_defaults(variables, printer);
  stp_set_string_parameter(variables, "PrintingMode", "Color");
  stp_set_string_parameter(variables, "ImageType", "Photo");
  stp_set_string_parameter(variables, "InputImageType", "RGB");
  stp_set_string_parameter(variables, "ChannelBitDepth", "8");
  stp_set_string_parameter(variables, "PageSize", "A4");
  stp_set_string_parameter(variables, "JobMode", "Job");
  const char* medium = photoPaper ? "Photo" : "Plain";
  if (!hasChoice(variables, "MediaType", medium)) {
    snprintf(result.error, sizeof(result.error), "Requested paper type is not supported");
    stp_vars_destroy(variables);
    return nullptr;
  }
  stp_set_string_parameter(variables, "MediaType", medium);
  snprintf(result.media, sizeof(result.media), "%s", medium);
  if (hasChoice(variables, "Quality", "Manual")) stp_set_string_parameter(variables, "Quality", "Manual");
  stp_parameter_t resolutions;
  stp_describe_parameter(variables, "Resolution", &resolutions);
  uint64_t best = 0;
  if (resolutions.p_type == STP_PARAMETER_TYPE_STRING_LIST && resolutions.bounds.str) {
    for (size_t i = 0; i < stp_string_list_count(resolutions.bounds.str); ++i) {
      const char* name = stp_string_list_param(resolutions.bounds.str, i)->name;
      if (requestedResolution && strcmp(requestedResolution, name) != 0) continue;
      stp_set_string_parameter(variables, "Resolution", name);
      int x = 0, y = 0;
      stp_describe_resolution(variables, &x, &y);
      const uint64_t dots = x > 0 && y > 0 ? uint64_t(x) * y : 0;
      if (dots > best) {
        best = dots;
        result.dpiX = x;
        result.dpiY = y;
        snprintf(result.resolution, sizeof(result.resolution), "%s", name);
      }
    }
  }
  stp_parameter_description_destroy(&resolutions);
  if (!best || !width || !height) {
    snprintf(result.error, sizeof(result.error), "No valid L310 resolution or image size");
    stp_vars_destroy(variables);
    return nullptr;
  }
  stp_set_string_parameter(variables, "Resolution", result.resolution);
  stp_set_printer_defaults_soft(variables, printer);
  stp_dimension_t left, right, bottom, top, paperWidth, paperHeight;
  stp_get_media_size(variables, &paperWidth, &paperHeight);
  stp_get_imageable_area(variables, &left, &right, &bottom, &top);
  const double scaleX = double(right - left) / width;
  const double scaleY = double(bottom - top) / height;
  const double scale = scaleX < scaleY ? scaleX : scaleY;
  if (scale <= 0) {
    snprintf(result.error, sizeof(result.error), "Invalid A4 printable area");
    stp_vars_destroy(variables);
    return nullptr;
  }
  const double imageWidth = widthMm > 0 ? widthMm * 72 / 25.4 : width * scale;
  const double imageHeight = heightMm > 0 ? heightMm * 72 / 25.4 : height * scale;
  if (imageWidth > right - left || imageHeight > bottom - top) {
    snprintf(result.error, sizeof(result.error), "Requested image does not fit A4");
    stp_vars_destroy(variables);
    return nullptr;
  }
  const double imageLeft = widthMm > 0 ? left : left + (right - left - imageWidth) / 2;
  const double imageTop = heightMm > 0 ? top : top + (bottom - top - imageHeight) / 2;
  stp_set_width(variables, imageWidth);
  stp_set_height(variables, imageHeight);
  stp_set_left(variables, imageLeft);
  stp_set_top(variables, imageTop);
  result.imageWidth = width;
  result.imageHeight = height;
  constexpr double mm = 25.4 / 72;
  result.paperWidthMm = paperWidth * mm;
  result.paperHeightMm = paperHeight * mm;
  result.imageWidthMm = imageWidth * mm;
  result.imageHeightMm = imageHeight * mm;
  result.leftMm = imageLeft * mm;
  result.topMm = imageTop * mm;
  if (!stp_verify(variables)) {
    snprintf(result.error, sizeof(result.error), "Gutenprint rejected the A4 colour profile");
    stp_vars_destroy(variables);
    return nullptr;
  }
  return variables;
}

struct RenderContext {
  const RasterImage* source;
  const RendererHooks* hooks;
  PhotoRenderResult* result;
  bool failed = false;
  uint32_t writesSinceYield = 0;
  uint64_t bytesAtYield = 0;
};

int imageWidth(stp_image_t* image) {
  return static_cast<RenderContext*>(image->rep)->source->width;
}
int imageHeight(stp_image_t* image) {
  return static_cast<RenderContext*>(image->rep)->source->height;
}
stp_image_status_t imageRow(stp_image_t* image, unsigned char* data,
                            size_t limit, int row) {
  auto* context = static_cast<RenderContext*>(image->rep);
  const auto& hooks = *context->hooks;
  const auto& source = *context->source;
  if (context->failed || row < 0 || uint32_t(row) >= source.height ||
      limit < size_t(source.width) * 3 ||
      (hooks.canceled && hooks.canceled(hooks.context))) {
    context->failed = true;
    return STP_IMAGE_STATUS_ABORT;
  }
  ++context->result->sourceRowsRead;
  if (!source.readRow(source.context, data, size_t(source.width) * 3, row)) {
    context->failed = true;
    return STP_IMAGE_STATUS_ABORT;
  }
  if (hooks.progress) hooks.progress(hooks.context, row + 1, source.height);
  if (hooks.yield) hooks.yield(hooks.context);
  return STP_IMAGE_STATUS_OK;
}
const char* imageName(stp_image_t*) { return "L310 raster"; }
void imageNoop(stp_image_t*) {}

void output(void* argument, const char* data, size_t bytes) {
  auto* context = static_cast<RenderContext*>(argument);
  if (context->failed) return;
  const auto& hooks = *context->hooks;
  if ((hooks.canceled && hooks.canceled(hooks.context)) ||
      (hooks.write && !hooks.write(hooks.context, reinterpret_cast<const uint8_t*>(data), bytes))) {
    context->failed = true;
    return;
  }
  context->result->generatedBytes += bytes;
  context->result->outputCrc32 = mz_crc32(context->result->outputCrc32,
      reinterpret_cast<const uint8_t*>(data), bytes);
  if (hooks.yield && (++context->writesSinceYield >= 64 ||
      context->result->generatedBytes - context->bytesAtYield >= 4096)) {
    hooks.yield(hooks.context);
    context->writesSinceYield = 0;
    context->bytesAtYield = context->result->generatedBytes;
  }
}

void renderError(void* argument, const char* data, size_t bytes) {
  auto* result = static_cast<PhotoRenderResult*>(argument);
  if (bytes && !result->error[0]) {
    const size_t count = bytes < sizeof(result->error) - 1 ? bytes : sizeof(result->error) - 1;
    memcpy(result->error, data, count);
    result->error[count] = '\0';
  }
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
  result = PhotoRenderResult{};
  stp_vars_t* variables = profile(width, height, photoPaper, result, resolution);
  if (!variables) return false;
  stp_vars_destroy(variables);
  return true;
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
  if (!source.width || !source.height || !source.readRow) {
    snprintf(result.error, sizeof(result.error), "Invalid raster source");
    return false;
  }
  stp_vars_t* variables = profile(source.width, source.height, photoPaper, result, resolution,
                                source.widthMm, source.heightMm);
  if (!variables) return false;
  RenderContext context;
  context.source = &source;
  context.hooks = &hooks;
  context.result = &result;
  stp_image_t image = {imageNoop, imageNoop, imageWidth, imageHeight, imageRow,
                       imageName, imageNoop, &context};
  stp_set_outfunc(variables, output);
  stp_set_outdata(variables, &context);
  stp_set_errfunc(variables, renderError);
  stp_set_errdata(variables, &result);
  const bool started = stp_start_job(variables, &image) == 1;
  const bool printed = started && stp_print(variables, &image) == 1;
  const bool ended = started && stp_end_job(variables, &image) == 1;
  result.success = started && printed && ended && !context.failed && result.sourceRowsRead != 0;
  if (!result.success && !result.error[0]) snprintf(result.error, sizeof(result.error), "Print conversion canceled or failed");
  stp_vars_destroy(variables);
  return result.success;
}
}  // namespace l310
#endif
