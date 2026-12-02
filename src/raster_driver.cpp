#include "config.h"

#if APP_PRODUCTION || defined(APP_NATIVE_RASTER)
#include "raster_driver.h"
#include "photo_renderer.h"
#include <pthread.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_pthread.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

namespace l310 {
namespace {
constexpr size_t kRows = 8;
constexpr size_t kRenderStack = 32768;
pthread_mutex_t rendererMutex = PTHREAD_MUTEX_INITIALIZER;
const printer_paper_t papers[] = {{"A4", "iso_a4_210x297mm", 21000, 29700}};

struct RasterJob {
  printer_io_t io;
  int dpi = 300;
  int sourceWidth = 0;
  int sourceHeight = 0;
  int sourceBpp = 3;
  int cropLeft = 0;
  int width = 0;
  int height = 0;
  int nextRow = 0;
  int renderedRow = -1;
  int queueRows[kRows] = {};
  size_t rowBytes = 0;
  uint8_t* queue = nullptr;
  uint8_t* cached = nullptr;
  size_t head = 0;
  size_t count = 0;
  bool inputClosed = false;
  bool failed = false;
  bool running = false;
  bool started = false;
  pthread_t thread{};
  pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
  PhotoRenderResult result;
};

void* allocate(size_t bytes) {
#ifdef ESP_PLATFORM
  return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  return malloc(bytes);
#endif
}

bool readRow(void* argument, uint8_t* bytes, size_t length, uint32_t row) {
  auto* job = static_cast<RasterJob*>(argument);
  pthread_mutex_lock(&job->mutex);
  bool okay = !job->failed && length == job->rowBytes && int(row) >= job->renderedRow;
  while (okay && job->renderedRow < int(row)) {
    while (!job->count && !job->inputClosed && !job->failed) {
      pthread_cond_wait(&job->changed, &job->mutex);
    }
    if (job->failed || !job->count || job->queueRows[job->head] > int(row)) {
      okay = false;
      break;
    }
    job->renderedRow = job->queueRows[job->head];
    memcpy(job->cached, job->queue + job->head * job->rowBytes, job->rowBytes);
    job->head = (job->head + 1) % kRows;
    --job->count;
    pthread_cond_broadcast(&job->changed);
  }
  if (okay) memcpy(bytes, job->cached, length);
  else job->failed = true;
  pthread_mutex_unlock(&job->mutex);
  return okay;
}

bool writeOutput(void* argument, const uint8_t* bytes, size_t length) {
  auto* job = static_cast<RasterJob*>(argument);
  const bool okay = job->io.write && job->io.write(job->io.ctx, bytes, length) >= 0;
  if (!okay) {
    pthread_mutex_lock(&job->mutex);
    job->failed = true;
    pthread_cond_broadcast(&job->changed);
    pthread_mutex_unlock(&job->mutex);
  }
  return okay;
}

bool canceled(void* argument) {
  auto* job = static_cast<RasterJob*>(argument);
  pthread_mutex_lock(&job->mutex);
  const bool failed = job->failed;
  pthread_mutex_unlock(&job->mutex);
  return failed;
}

void yieldRender(void*) {
#ifdef ESP_PLATFORM
  vTaskDelay(1);
#endif
}

void* renderThread(void* argument) {
  auto* job = static_cast<RasterJob*>(argument);
  RasterImage source;
  source.context = job;
  source.width = job->width;
  source.height = job->height;
  source.readRow = readRow;
  source.widthMm = job->width * 25.4 / job->dpi;
  source.heightMm = job->height * 25.4 / job->dpi;
  RendererHooks hooks;
  hooks.context = job;
  hooks.write = writeOutput;
  hooks.canceled = canceled;
  hooks.yield = yieldRender;
  pthread_mutex_lock(&rendererMutex);
  const bool okay = renderRaster(source, false, hooks, job->result, "360sw");
  pthread_mutex_unlock(&rendererMutex);
  pthread_mutex_lock(&job->mutex);
  job->failed = job->failed || !okay;
  job->running = false;
  pthread_cond_broadcast(&job->changed);
  pthread_mutex_unlock(&job->mutex);
  return nullptr;
}

void freePage(RasterJob* job) {
  free(job->queue);
  free(job->cached);
  job->queue = job->cached = nullptr;
}

void* beginJob(const printer_driver_t*, const printer_io_t* io, int dpi, int paper) {
  if (!io || !io->write || (dpi != 300 && dpi != 600) || paper != 0) return nullptr;
  auto* job = new (std::nothrow) RasterJob;
  if (!job) return nullptr;
  job->io = *io;
  job->dpi = dpi;
  return job;
}

int beginPage(void* argument, int width, int height, int bpp) {
  auto* job = static_cast<RasterJob*>(argument);
  if (job->started || job->failed || width < 1 || height < 1 ||
      width > 5100 || height > 7100 || (bpp != 1 && bpp != 3)) return -1;
  const int expectedWidth = (21000 * job->dpi + 1270) / 2540;
  const int expectedHeight = (29700 * job->dpi + 1270) / 2540;
  if (abs(width - expectedWidth) > 2 || abs(height - expectedHeight) > 2) return -1;
  job->sourceWidth = width;
  job->sourceHeight = height;
  job->sourceBpp = bpp;
  job->cropLeft = (318 * job->dpi + 2539) / 2540;
  job->width = (20355 * job->dpi) / 2540;
  job->height = (29386 * job->dpi) / 2540;
  if (job->cropLeft + job->width > width || job->height > height) return -1;
  job->rowBytes = size_t(job->width) * 3;
  job->queue = static_cast<uint8_t*>(allocate(job->rowBytes * kRows));
  job->cached = static_cast<uint8_t*>(allocate(job->rowBytes));
  if (!job->queue || !job->cached) {
    freePage(job);
    return -1;
  }
  job->head = job->count = 0;
  job->nextRow = 0;
  job->renderedRow = -1;
  job->inputClosed = false;
  job->running = true;
#ifdef ESP_PLATFORM
  esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
  cfg.stack_size = kRenderStack;
  cfg.prio = 1;
  cfg.thread_name = "l310_render";
  cfg.pin_to_core = 1;
  cfg.inherit_cfg = false;
  if (esp_pthread_set_cfg(&cfg) != ESP_OK) {
    freePage(job);
    return -1;
  }
#endif
  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, kRenderStack);
  const int result = pthread_create(&job->thread, &attributes, renderThread, job);
  pthread_attr_destroy(&attributes);
  job->started = result == 0;
  if (!job->started) {
    job->running = false;
    freePage(job);
  }
  return job->started ? 0 : -1;
}

int addLine(void* argument, int row, const uint8_t* pixels) {
  auto* job = static_cast<RasterJob*>(argument);
  if (!job->started || row != job->nextRow || row >= job->sourceHeight) return -1;
  ++job->nextRow;
  if (row >= job->height) return 0;
  pthread_mutex_lock(&job->mutex);
  while (job->count == kRows && job->running && !job->failed) {
    pthread_cond_wait(&job->changed, &job->mutex);
  }
  if (job->failed || !job->running) {
    const bool okay = !job->failed && job->result.success;
    pthread_mutex_unlock(&job->mutex);
    return okay ? 0 : -1;
  }
  const size_t tail = (job->head + job->count) % kRows;
  uint8_t* target = job->queue + tail * job->rowBytes;
  if (!pixels) memset(target, 255, job->rowBytes);
  else if (job->sourceBpp == 3) memcpy(target, pixels + job->cropLeft * 3, job->rowBytes);
  else for (int x = 0; x < job->width; ++x) {
    memset(target + x * 3, pixels[job->cropLeft + x], 3);
  }
  job->queueRows[tail] = row;
  ++job->count;
  pthread_cond_broadcast(&job->changed);
  pthread_mutex_unlock(&job->mutex);
  return 0;
}

int endPage(void* argument) {
  auto* job = static_cast<RasterJob*>(argument);
  if (!job->started) return -1;
  pthread_mutex_lock(&job->mutex);
  job->inputClosed = true;
  if (job->nextRow != job->sourceHeight) job->failed = true;
  pthread_cond_broadcast(&job->changed);
  pthread_mutex_unlock(&job->mutex);
  pthread_join(job->thread, nullptr);
  job->started = false;
  freePage(job);
  return !job->failed && job->result.success ? 0 : -1;
}

int endJob(void* argument) {
  auto* job = static_cast<RasterJob*>(argument);
  if (job->started) {
    pthread_mutex_lock(&job->mutex);
    job->failed = job->inputClosed = true;
    pthread_cond_broadcast(&job->changed);
    pthread_mutex_unlock(&job->mutex);
    pthread_join(job->thread, nullptr);
  }
  const bool okay = !job->failed;
  freePage(job);
  pthread_cond_destroy(&job->changed);
  pthread_mutex_destroy(&job->mutex);
  delete job;
  return okay ? 0 : -1;
}

void stats(void* argument, char* text, size_t capacity) {
  const auto* job = static_cast<RasterJob*>(argument);
  snprintf(text, capacity, "L310 360 DPI output; bytes=%llu CRC=%08lx; line queue=%u",
           static_cast<unsigned long long>(job->result.generatedBytes),
           static_cast<unsigned long>(job->result.outputCrc32), unsigned(kRows));
}
}  // namespace

const printer_driver_t rasterDriver = {
  "epson-l310", "EPSON L310 Series", "EPSON", "L310 Series", 0x04b8, 0x007b,
  true, false, {300, 600}, 2, papers, 1, 318, 318, 0, 318, nullptr,
  beginJob, beginPage, addLine, endPage, endJob, stats, nullptr, nullptr, 300
};
}  // namespace l310
#endif
