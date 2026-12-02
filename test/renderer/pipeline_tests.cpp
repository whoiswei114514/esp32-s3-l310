#include "ipp.h"
#include "raster.h"
#include "raster_driver.h"
#include "photo_renderer.h"
#include "raster_test_core.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <miniz.h>

extern "C" {
extern void* (*stp_malloc_func)(size_t);
extern void* (*stpi_realloc_func)(void*, size_t);
extern void (*stpi_free_func)(void*);
}

namespace {
int checks = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { \
  std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

std::mutex memoryMutex;
std::unordered_map<void*, size_t> allocations;
size_t currentBytes = 0, peakBytes = 0;
void remember(void* memory, size_t bytes) {
  if (!memory) return;
  allocations[memory] = bytes;
  currentBytes += bytes;
  peakBytes = std::max(peakBytes, currentBytes);
}
void forget(void* memory) {
  const auto found = allocations.find(memory);
  if (found == allocations.end()) return;
  currentBytes -= found->second;
  allocations.erase(found);
}
void* trackedMalloc(size_t bytes) {
  std::lock_guard<std::mutex> lock(memoryMutex);
  void* memory = std::malloc(bytes);
  remember(memory, bytes);
  return memory;
}
void* trackedRealloc(void* memory, size_t bytes) {
  std::lock_guard<std::mutex> lock(memoryMutex);
  const auto found = allocations.find(memory);
  const size_t oldBytes = found == allocations.end() ? 0 : found->second;
  forget(memory);
  void* resized = std::realloc(memory, bytes);
  remember(resized ? resized : memory, resized ? bytes : oldBytes);
  return resized;
}
void trackedFree(void* memory) {
  std::lock_guard<std::mutex> lock(memoryMutex);
  forget(memory);
  std::free(memory);
}

enum class Pattern { White, Bands, Gray, Noise };
void pixel(Pattern pattern, uint32_t x, uint32_t y, uint8_t* rgb) {
  if (pattern == Pattern::White) std::memset(rgb, 255, 3);
  else if (pattern == Pattern::Gray) std::memset(rgb, (x * 3 + y * 7) & 255, 3);
  else l310::rasterTestPixel(x, y, pattern == Pattern::Noise, rgb);
}
void encodeRow(std::vector<uint8_t>& encoded, const std::vector<uint8_t>& row, int bpp) {
  const size_t pixels = row.size() / bpp;
  for (size_t x = 0; x < pixels;) {
    const auto same = [&](size_t a, size_t b) {
      return !std::memcmp(row.data() + a * bpp, row.data() + b * bpp, bpp);
    };
    size_t count = 1;
    while (count < 128 && x + count < pixels && same(x, x + count)) ++count;
    if (count == 1) {
      while (count < 128 && x + count < pixels &&
             (x + count + 1 == pixels || !same(x + count, x + count + 1))) ++count;
    }
    const bool run = count == 1 || same(x, x + 1);
    encoded.push_back(run ? count - 1 : 257 - count);
    encoded.insert(encoded.end(), row.data() + x * bpp,
                   row.data() + (x + (run ? 1 : count)) * bpp);
    x += count;
  }
}

struct Input {
  std::vector<uint8_t> bytes;
  size_t offset = 0;
  size_t piece = 4096;
};
int readBytes(void* argument, uint8_t* bytes, size_t length) {
  auto* input = static_cast<Input*>(argument);
  length = std::min({length, input->piece, input->bytes.size() - input->offset});
  std::memcpy(bytes, input->bytes.data() + input->offset, length);
  input->offset += length;
  return int(length);
}
void be32(std::vector<uint8_t>& bytes, size_t at, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) bytes[at + i] = value >> (24 - 8 * i);
}
Input raster(bool pwg, bool gray, int dpi, int width, int height, Pattern pattern = Pattern::White) {
  Input input;
  input.bytes.resize(pwg ? 1800 : 44, 0);
  if (pwg) {
    std::memcpy(input.bytes.data(), "RaS2", 4);
    be32(input.bytes, 4 + 276, dpi);
    be32(input.bytes, 4 + 280, dpi);
    be32(input.bytes, 4 + 372, width);
    be32(input.bytes, 4 + 376, height);
    be32(input.bytes, 4 + 384, 8);
    be32(input.bytes, 4 + 388, gray ? 8 : 24);
    be32(input.bytes, 4 + 392, width * (gray ? 1 : 3));
    be32(input.bytes, 4 + 400, gray ? 18 : 19);
  } else {
    std::memcpy(input.bytes.data(), "UNIRAST", 7);
    be32(input.bytes, 8, 1);
    input.bytes[12] = gray ? 8 : 24;
    input.bytes[13] = gray ? 0 : 1;
    input.bytes[14] = 1;
    input.bytes[15] = 4;
    be32(input.bytes, 24, width);
    be32(input.bytes, 28, height);
    be32(input.bytes, 32, dpi);
  }
  std::vector<uint8_t> line(width * (gray ? 1 : 3));
  for (int row = 0; row < height;) {
    const int repeat = pattern == Pattern::White ? std::min(256, height - row) :
        pattern == Pattern::Bands ? std::min({256, height - row, 868 - row % 868}) : 1;
    input.bytes.push_back(repeat - 1);
    if (pattern == Pattern::White) input.bytes.push_back(128);
    else {
      for (int x = 0; x < width; ++x) {
        uint8_t rgb[3];
        pixel(pattern, x, row, rgb);
        std::memcpy(line.data() + x * (gray ? 1 : 3), rgb, gray ? 1 : 3);
      }
      encodeRow(input.bytes, line, gray ? 1 : 3);
    }
    row += repeat;
  }
  return input;
}

struct Page {
  int rows = 0;
  int width = 0;
};
int beginCheck(void* argument, const raster_page_t* page) {
  auto* check = static_cast<Page*>(argument);
  check->width = page->width;
  return 0;
}
int rowCheck(void* argument, int row, const uint8_t* bytes) {
  auto* check = static_cast<Page*>(argument);
  CHECK(row == check->rows++);
  CHECK(!bytes);
  return 0;
}
void codecTests() {
  raster_cb_t empty{};
  ipp_out_t output;
  ipp_out_init(&output);
  ipp_out_header(&output, 2, 0, IPP_OP_GET_PRINTER_ATTRIBUTES, 17);
  ipp_out_group(&output, IPP_TAG_OPERATION);
  ipp_out_str(&output, IPP_TAG_CHARSET, "attributes-charset", "utf-8");
  ipp_out_str(&output, IPP_TAG_URI, "printer-uri", "ipp://127.0.0.1:18631/ipp/print");
  ipp_out_end(&output);
  Input request;
  request.bytes.assign(output.buf, output.buf + output.len);
  request.piece = 1;
  ipp_request_t parsed;
  CHECK(ipp_request_read(&parsed, readBytes, &request) == 0);
  CHECK(parsed.request_id == 17);
  CHECK(ipp_attr_is(ipp_find(&parsed, 0, "attributes-charset"), "utf-8"));
  ipp_request_free(&parsed);
  ipp_out_free(&output);
  for (bool pwg : {false, true}) {
    auto input = raster(pwg, false, 300, 5, 259);
    input.piece = 1;
    Page page;
    raster_cb_t callbacks{beginCheck, rowCheck, nullptr};
    CHECK(raster_decode(readBytes, &input, &callbacks, &page) == 1);
    CHECK(page.rows == 259);
    input.offset = 0;
    input.bytes.pop_back();
    CHECK(raster_decode(readBytes, &input, &empty, nullptr) == RASTER_ERR_IO);
  }
  auto wrongColor = raster(false, false, 300, 5, 3);
  wrongColor.bytes[13] = 2;
  CHECK(raster_decode(readBytes, &wrongColor, &empty, nullptr) == RASTER_ERR_UNSUPPORTED);
  auto overrun = raster(false, false, 300, 5, 3);
  overrun.bytes[44] = 4;
  CHECK(raster_decode(readBytes, &overrun, &empty, nullptr) == RASTER_ERR_FORMAT);
  auto wrongPwg = raster(true, false, 300, 5, 3);
  be32(wrongPwg.bytes, 4 + 392, 12);
  CHECK(raster_decode(readBytes, &wrongPwg, &empty, nullptr) == RASTER_ERR_UNSUPPORTED);
}

struct Printed {
  std::vector<uint8_t> bytes;
  void* job = nullptr;
  int failAfter = -1;
};
int outputBytes(void* argument, const uint8_t* bytes, size_t length) {
  auto* printed = static_cast<Printed*>(argument);
  if (printed->failAfter >= 0 && int(printed->bytes.size()) >= printed->failAfter) return -1;
  printed->bytes.insert(printed->bytes.end(), bytes, bytes + length);
  return 0;
}
int pageBegin(void* argument, const raster_page_t* page) {
  auto* printed = static_cast<Printed*>(argument);
  return l310::rasterDriver.page_begin(printed->job, page->width, page->height, page->bytes_pp);
}
int pageLine(void* argument, int row, const uint8_t* bytes) {
  auto* printed = static_cast<Printed*>(argument);
  return l310::rasterDriver.page_line(printed->job, row, bytes);
}
int pageEnd(void* argument, const raster_page_t*) {
  return l310::rasterDriver.page_end(static_cast<Printed*>(argument)->job);
}
std::vector<uint8_t> print(bool pwg, bool gray, int dpi, Pattern pattern = Pattern::White) {
  auto input = raster(pwg, gray, dpi, (21000 * dpi + 1270) / 2540, (29700 * dpi + 1270) / 2540, pattern);
  if (pattern != Pattern::White) input.piece = 37;
  peakBytes = currentBytes;
  Printed printed;
  printer_io_t io{outputBytes, nullptr, nullptr, &printed};
  printed.job = l310::rasterDriver.job_begin(&l310::rasterDriver, &io, dpi, 0);
  CHECK(printed.job);
  raster_cb_t callbacks{pageBegin, pageLine, pageEnd};
  CHECK(raster_decode(readBytes, &input, &callbacks, &printed) == 1);
  CHECK(l310::rasterDriver.job_end(printed.job) == 0);
  CHECK(!printed.bytes.empty());
  std::printf("RASTER pattern=%d pwg=%d gray=%d dpi=%d bytes=%zu CRC=%08x GP_peak=%zu\n",
              int(pattern), pwg, gray, dpi, printed.bytes.size(),
              uint32_t(mz_crc32(0, printed.bytes.data(), printed.bytes.size())), peakBytes);
  CHECK(peakBytes < 7 * 1024 * 1024);
  return printed.bytes;
}
void failedPipeline(Input input, int failAfter, bool decodingError) {
  Printed printed;
  printed.failAfter = failAfter;
  printer_io_t io{outputBytes, nullptr, nullptr, &printed};
  printed.job = l310::rasterDriver.job_begin(&l310::rasterDriver, &io, 300, 0);
  CHECK(printed.job);
  raster_cb_t callbacks{pageBegin, pageLine, pageEnd};
  const int result = raster_decode(readBytes, &input, &callbacks, &printed);
  CHECK(result != 1);
  if (decodingError) CHECK(result == RASTER_ERR_IO);
  CHECK(l310::rasterDriver.job_end(printed.job) != 0);
}
void pipelineTests() {
  const auto urf = print(false, false, 300);
  CHECK(urf == print(true, false, 300));
  CHECK(urf == print(false, true, 300));
  CHECK(!print(true, true, 600).empty());
  const auto bands = print(false, false, 300, Pattern::Bands);
  CHECK(bands == print(true, false, 300, Pattern::Bands));
  CHECK(bands.size() > 4096);
  const auto gray = print(false, true, 300, Pattern::Gray);
  CHECK(gray == print(true, true, 300, Pattern::Gray));
  CHECK(gray == print(false, false, 300, Pattern::Gray));
  CHECK(print(false, false, 300, Pattern::Noise).size() > bands.size());
  auto input = raster(false, false, 300, 2480, 3508, Pattern::Bands);
  failedPipeline(input, 0, false);
  failedPipeline(input, 4096, false);
  input.bytes.resize(input.bytes.size() / 2);
  failedPipeline(input, -1, true);
  Printed printed;
  printer_io_t io{outputBytes, nullptr, nullptr, &printed};
  CHECK(!l310::rasterDriver.job_begin(&l310::rasterDriver, &io, 1200, 0));
  printed.job = l310::rasterDriver.job_begin(&l310::rasterDriver, &io, 300, 0);
  CHECK(l310::rasterDriver.page_begin(printed.job, 10, 10, 3) != 0);
  CHECK(l310::rasterDriver.job_end(printed.job) == 0);
  printed.job = l310::rasterDriver.job_begin(&l310::rasterDriver, &io, 300, 0);
  CHECK(l310::rasterDriver.page_begin(printed.job, 2480, 3508, 3) == 0);
  CHECK(l310::rasterDriver.page_line(printed.job, 0, nullptr) == 0);
  CHECK(l310::rasterDriver.job_end(printed.job) != 0);
  std::printf("PIPELINE TESTS PASSED (%d checks): fragmented IPP, URF/PWG bounds, "
              "identical RGB/gray output, 300/600 input, cancellation, bounded row queue\n", checks);
}

void dryReference(bool stress) {
  l310::RasterImage image;
  image.context = reinterpret_cast<void*>(uintptr_t(stress));
  image.width = 2404;
  image.height = 3470;
  image.widthMm = image.width * 25.4 / 300;
  image.heightMm = image.height * 25.4 / 300;
  image.readRow = [](void* context, uint8_t* bytes, size_t length, uint32_t row) {
    if (length != 2404 * 3 || row >= 3470) return false;
    for (uint32_t x = 0; x < 2404; ++x)
      l310::rasterTestPixel(x, row, reinterpret_cast<uintptr_t>(context) != 0, bytes + x * 3);
    return true;
  };
  l310::PhotoRenderResult result;
  peakBytes = currentBytes;
  CHECK(l310::renderRaster(image, false, {}, result, "360sw"));
  std::printf("DRY_REFERENCE stress=%d bytes=%llu CRC=%08x GP_peak=%zu\n", stress,
              static_cast<unsigned long long>(result.generatedBytes), result.outputCrc32, peakBytes);
  CHECK(peakBytes < 7 * 1024 * 1024);
}
}  // namespace

int main() {
  stp_malloc_func = trackedMalloc;
  stpi_realloc_func = trackedRealloc;
  stpi_free_func = trackedFree;
  codecTests();
  pipelineTests();
  dryReference(false);
  dryReference(true);
}
