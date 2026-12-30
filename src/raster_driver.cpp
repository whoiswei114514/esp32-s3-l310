#include "config.h"

#if APP_PRODUCTION || defined(APP_NATIVE_RASTER)
#include "raster_driver.h"
#include "photo_renderer.h"
#include "l310_escp2.h"
#include <atomic>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

namespace l310 {
static std::atomic<uint32_t> packedInk{0x646464};
bool setInk(unsigned c, unsigned m, unsigned y) {
  if (c < 70 || c > 120 || m < 70 || m > 120 || y < 70 || y > 120) return false;
  packedInk.store(c | (m << 8) | (y << 16));
  return true;
}
void readInk(uint8_t (&ink)[3]) {
  const auto v = packedInk.load();
  for (unsigned i = 0; i < 3; ++i) ink[i] = uint8_t(v >> (8*i));
}
namespace {
const printer_paper_t papers[] = {{"A4", "iso_a4_210x297mm", 21000, 29700}};

struct RasterJob {
  printer_io_t io;
  int dpi = 300;
  int sourceHeight = 0, bpp = 0, cropLeft = 0, cropTop = 0, rows = 0, next = 0;
  bool failed = false;
  escp2::Page* page = nullptr;
  PhotoRenderResult result;
  ~RasterJob() { delete page; }
};

bool writeOutput(void* context, const uint8_t* data, size_t length) {
  auto& io = static_cast<RasterJob*>(context)->io;
  return io.write(io.ctx, data, length) >= 0;
}

void yieldRender(void*) {
#ifdef ESP_PLATFORM
  vTaskDelay(1);
#endif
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
  if (!job || job->failed || job->page || width < 1 || height < 1 ||
      width > escp2::maxInputWidth || height > escp2::maxInputHeight ||
      (bpp != 1 && bpp != 3)) return -1;
  const auto pixels = [job](int hundredths) { return (hundredths * job->dpi + 1270) / 2540; };
  if (abs(width - pixels(21000)) > 2 || abs(height - pixels(29700)) > 2) return -1;
  job->sourceHeight = height;
  job->next = 0;
  job->bpp = bpp;
  job->cropLeft = pixels(escp2::sideMargin);
  job->cropTop = pixels(escp2::topMargin);
  job->rows = height - job->cropTop - pixels(escp2::bottomMargin);
  RasterImage image;
  image.width = width - 2 * job->cropLeft;
  image.height = job->rows;
  image.widthMm = escp2::width * 25.4 / escp2::dpi;
  image.heightMm = escp2::height * 25.4 / escp2::dpi;
  image.monochrome = bpp == 1;
  readInk(image.ink);
  RendererHooks hooks;
  hooks.context = job;
  hooks.write = writeOutput;
  hooks.yield = yieldRender;
  job->page = new (std::nothrow) escp2::Page;
  job->failed = !job->page || !job->page->start(image, hooks, job->result);
  return job->failed ? -1 : 0;
}

int addLine(void* argument, int row, const uint8_t* pixels) {
  auto* job = static_cast<RasterJob*>(argument);
  if (!job || !job->page || job->failed) return -1;
  if (row != job->next || row >= job->sourceHeight) {
    job->failed = true;
    return -1;
  }
  ++job->next;
  if (row < job->cropTop || row >= job->cropTop + job->rows) return 0;
  job->failed = !job->page->push(pixels ? pixels + job->cropLeft * job->bpp : nullptr);
  return job->failed ? -1 : 0;
}

int endPage(void* argument) {
  auto* job = static_cast<RasterJob*>(argument);
  if (!job || !job->page) return -1;
  job->failed = job->failed || job->next != job->sourceHeight || !job->page->finish();
  delete job->page;
  job->page = nullptr;
  return job->failed ? -1 : 0;
}

int endJob(void* argument) {
  auto* job = static_cast<RasterJob*>(argument);
  const bool okay = job && !job->failed && !job->page;
  delete job;
  return okay ? 0 : -1;
}

void stats(void* argument, char* text, size_t capacity) {
  const auto& r = static_cast<RasterJob*>(argument)->result;
  snprintf(text, capacity, "L310 ESC/P2 360 dpi; bytes=%llu CRC=%08lx workspace=%u",
           static_cast<unsigned long long>(r.generatedBytes),
           static_cast<unsigned long>(r.outputCrc32), unsigned(r.workspaceBytes));
}
}  // namespace

const printer_driver_t rasterDriver = {
  "epson-l310", "EPSON L310 Series", "EPSON", "L310 Series", 0x04b8, 0x007b,
  true, false, {300, 600}, 2, papers, 1, escp2::sideMargin, escp2::sideMargin,
  escp2::topMargin, escp2::bottomMargin, nullptr,
  beginJob, beginPage, addLine, endPage, endJob, stats, nullptr, nullptr, 300
};
}  // namespace l310
#endif
