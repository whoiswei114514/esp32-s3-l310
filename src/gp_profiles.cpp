#include "config.h"

#if APP_PRODUCTION
#include "gp_profiles.h"
#include "print_stream.h"
#include "state.h"
#include <LittleFS.h>
#include <stdlib.h>
#include <string.h>
#include "mbedtls/sha256.h"

namespace app {
namespace gp_profiles {
namespace {
struct Unpack {
  const Asset* asset;
  size_t offset = 0;
  File file;
};

int readAsset(void* argument, uint8_t* bytes, size_t length) {
  auto* unpack = static_cast<Unpack*>(argument);
  const size_t remaining = unpack->asset->compressedBytes - unpack->offset;
  if (length > remaining) length = remaining;
  memcpy(bytes, unpack->asset->compressed + unpack->offset, length);
  unpack->offset += length;
  return length;
}

bool writeAsset(void* argument, const uint8_t* bytes, size_t length) {
  return static_cast<Unpack*>(argument)->file.write(bytes, length) == length;
}

void yieldAsset(void*) { vTaskDelay(1); }

bool verify(const Asset& asset) {
  File file = LittleFS.open(asset.path, FILE_READ);
  if (!file || file.size() != asset.rawBytes) return false;
  mbedtls_sha256_context hash;
  mbedtls_sha256_init(&hash);
  bool okay = mbedtls_sha256_starts_ret(&hash, 0) == 0;
  uint8_t bytes[1024];
  while (okay && file.available()) {
    const size_t count = file.read(bytes, sizeof(bytes));
    okay = count && mbedtls_sha256_update_ret(&hash, bytes, count) == 0;
    vTaskDelay(1);
  }
  uint8_t digest[32] = {};
  char hex[65] = {};
  okay = okay && mbedtls_sha256_finish_ret(&hash, digest) == 0;
  mbedtls_sha256_free(&hash);
  for (size_t i = 0; i < sizeof(digest); ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
  return okay && strcmp(hex, asset.sha256) == 0;
}
}  // namespace

bool install() {
  if (!LittleFS.totalBytes()) return false;
  for (size_t i = 0; i < assetCount; ++i) {
    const Asset& asset = assets[i];
    if (verify(asset)) continue;
    if (LittleFS.exists(asset.path)) {
      logf("ERROR", "Gutenprint profile mismatch; existing file retained: %s", asset.path);
      return false;
    }
    char path[128];
    snprintf(path, sizeof(path), "%s", asset.path);
    for (char* slash = path + 1; (slash = strchr(slash, '/')) != nullptr; ++slash) {
      *slash = '\0';
      const bool made = LittleFS.exists(path) || LittleFS.mkdir(path);
      *slash = '/';
      if (!made) return false;
    }
    char temporary[144];
    snprintf(temporary, sizeof(temporary), "%s.tmp", asset.path);
    LittleFS.remove(temporary);
    Unpack unpack;
    unpack.asset = &asset;
    unpack.file = LittleFS.open(temporary, FILE_WRITE);
    if (!unpack.file) return false;
    l310::StreamHooks hooks;
    hooks.context = &unpack;
    hooks.read = readAsset;
    hooks.write = writeAsset;
    hooks.yield = yieldAsset;
    l310::StreamResult result;
    bool okay = l310::inflatePrint(hooks, asset.compressedBytes, asset.rawBytes, asset.crc32, result);
    unpack.file.flush();
    unpack.file.close();
    okay = okay && LittleFS.rename(temporary, asset.path) && verify(asset);
    if (!okay) {
      LittleFS.remove(temporary);
      logf("ERROR", "Gutenprint profile install failed: %s", asset.path);
      return false;
    }
  }
  setenv("STP_DATA_PATH", "/littlefs/gp", 1);
  logf("INFO", "Gutenprint L310 profiles verified; existing files preserved");
  return true;
}
}  // namespace gp_profiles
}  // namespace app
#endif
