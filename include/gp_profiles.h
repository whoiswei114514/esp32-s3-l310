#pragma once

#include <stddef.h>
#include <stdint.h>

namespace app {
namespace gp_profiles {
struct Asset {
  const char* path;
  const uint8_t* compressed;
  uint32_t compressedBytes;
  uint32_t rawBytes;
  uint32_t crc32;
  const char* sha256;
};
extern const Asset assets[];
extern const size_t assetCount;
bool install();
}  // namespace gp_profiles
}  // namespace app
