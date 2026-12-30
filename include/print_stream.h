#pragma once

#include <stdint.h>
#include <stddef.h>

namespace l310 {
struct StreamHooks {
  void* context = nullptr;
  int (*read)(void*, uint8_t*, size_t) = nullptr;
  bool (*write)(void*, const uint8_t*, size_t) = nullptr;
  bool (*canceled)(void*) = nullptr;
  void (*progress)(void*, uint64_t, uint64_t) = nullptr;
  void (*yield)(void*) = nullptr;
};

struct StreamResult {
  bool success = false;
  uint64_t compressedRead = 0;
  uint64_t decoded = 0;
  uint32_t crc32 = 0;
  size_t workspaceBytes = 0;
  char error[144] = {};
};

bool inflatePrint(const StreamHooks& hooks, uint64_t compressedBytes, uint64_t rawBytes,
                  uint32_t expectedCrc32, StreamResult& result);
}  // namespace l310
