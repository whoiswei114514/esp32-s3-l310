#include "config.h"

#if APP_PHOTO_TEST || APP_PRODUCTION || defined(APP_NATIVE_STREAM)
#include "print_stream.h"
#include <stdlib.h>
#include <stdio.h>
#include <miniz.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

namespace l310 {
namespace {
struct Buffers {
  uint8_t input[4096];
  uint8_t output[4096];
};

void* allocate(void* argument, size_t count, size_t bytes) {
  auto* result = static_cast<StreamResult*>(argument);
  if (count && bytes > SIZE_MAX / count) return nullptr;
#ifdef ESP_PLATFORM
  void* memory = heap_caps_calloc(count, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  void* memory = calloc(count, bytes);
#endif
  if (memory) result->workspaceBytes += count * bytes;
  return memory;
}

void release(void*, void* memory) {
#ifdef ESP_PLATFORM
  heap_caps_free(memory);
#else
  free(memory);
#endif
}
}  // namespace

bool inflatePrint(const StreamHooks& hooks, uint64_t compressedBytes, uint64_t rawBytes,
                  uint32_t expectedCrc32, StreamResult& result) {
  result = StreamResult{};
  if (!hooks.read || !compressedBytes || !rawBytes) {
    snprintf(result.error, sizeof(result.error), "Invalid compressed stream");
    return false;
  }
  auto* buffers = static_cast<Buffers*>(allocate(&result, 1, sizeof(Buffers)));
  if (!buffers) {
    snprintf(result.error, sizeof(result.error), "Inflater buffers could not be allocated");
    return false;
  }
  mz_stream stream = {};
  stream.opaque = &result;
  stream.zalloc = allocate;
  stream.zfree = release;
  const int initialized = mz_inflateInit(&stream);
  if (initialized != MZ_OK) {
    release(nullptr, buffers);
    snprintf(result.error, sizeof(result.error), "Inflater initialization failed");
    return false;
  }
  for (;;) {
    if (hooks.canceled && hooks.canceled(hooks.context)) {
      snprintf(result.error, sizeof(result.error), "Print stream canceled");
      break;
    }
    if (!stream.avail_in && result.compressedRead < compressedBytes) {
      const uint64_t remaining = compressedBytes - result.compressedRead;
      const size_t needed = remaining < sizeof(buffers->input) ? remaining : sizeof(buffers->input);
      const int received = hooks.read(hooks.context, buffers->input, needed);
      if (received <= 0 || static_cast<size_t>(received) > needed) {
        snprintf(result.error, sizeof(result.error), "Compressed stream ended prematurely");
        break;
      }
      stream.next_in = buffers->input;
      stream.avail_in = received;
      result.compressedRead += received;
    }
    const unsigned inputBefore = stream.avail_in;
    stream.next_out = buffers->output;
    stream.avail_out = sizeof(buffers->output);
    const int decoded = mz_inflate(&stream, MZ_NO_FLUSH);
    const size_t produced = sizeof(buffers->output) - stream.avail_out;
    if (result.decoded > rawBytes || produced > rawBytes - result.decoded) {
      snprintf(result.error, sizeof(result.error), "Decompressed page exceeds its declared length");
      break;
    }
    if (produced) {
      result.crc32 = mz_crc32(result.crc32, buffers->output, produced);
      result.decoded += produced;
      if (hooks.write && !hooks.write(hooks.context, buffers->output, produced)) {
        snprintf(result.error, sizeof(result.error), "Print output stopped");
        break;
      }
    }
    if (hooks.progress) hooks.progress(hooks.context, result.compressedRead, result.decoded);
    if (hooks.yield) hooks.yield(hooks.context);
    if (decoded == MZ_STREAM_END) {
      result.success = result.compressedRead == compressedBytes && !stream.avail_in &&
          result.decoded == rawBytes && result.crc32 == expectedCrc32;
      if (!result.success) snprintf(result.error, sizeof(result.error), "Page length or CRC mismatch");
      break;
    }
    if (decoded < MZ_OK || (!produced && inputBefore == stream.avail_in)) {
      snprintf(result.error, sizeof(result.error), "Compressed page is invalid (%d)", decoded);
      break;
    }
  }
  mz_inflateEnd(&stream);
  release(nullptr, buffers);
  return result.success;
}
}  // namespace l310
#endif
