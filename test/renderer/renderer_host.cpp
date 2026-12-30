#include "photo_renderer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
bool writeFile(void* context, const uint8_t* data, size_t bytes) {
  return fwrite(data, 1, bytes, static_cast<FILE*>(context)) == bytes;
}
void resultJson(const l310::PhotoRenderResult& r) {
  printf("{\"success\":%s,\"imageWidth\":%u,\"imageHeight\":%u,"
         "\"imageCrc32\":\"%08x\",\"dpiX\":%u,\"dpiY\":%u,"
         "\"resolution\":\"%s\",\"media\":\"%s\",\"generatedBytes\":%llu,"
         "\"outputCrc32\":\"%08x\",\"paperWidthMm\":%.6f,\"paperHeightMm\":%.6f,"
         "\"imageWidthMm\":%.6f,\"imageHeightMm\":%.6f,\"leftMm\":%.6f,\"topMm\":%.6f,"
         "\"sourceRowsRead\":%u,\"workspaceBytes\":%zu}\n",
         r.success ? "true" : "false", r.imageWidth, r.imageHeight, r.imageCrc32,
         r.dpiX, r.dpiY, r.resolution, r.media,
         static_cast<unsigned long long>(r.generatedBytes), r.outputCrc32,
         r.paperWidthMm, r.paperHeightMm, r.imageWidthMm, r.imageHeightMm,
         r.leftMm, r.topMm, r.sourceRowsRead, r.workspaceBytes);
}
}

int main(int argc, char** argv) {
  if (argc < 3) {
    fprintf(stderr, "renderer_host inspect|decode|render input [output] [photo] [--resolution mode]\n");
    return 2;
  }
  bool photoPaper = false;
  const char* resolution = nullptr;
  const int optionStart = strcmp(argv[1], "render") == 0 || strcmp(argv[1], "decode") == 0 ? 4 : 3;
  for (int i = optionStart; i < argc; ++i) {
    if (strcmp(argv[i], "photo") == 0) photoPaper = true;
    else if (strcmp(argv[i], "--resolution") == 0 && i + 1 < argc) resolution = argv[++i];
    else { fprintf(stderr, "Unknown renderer option: %s\n", argv[i]); return 2; }
  }
  if (strcmp(argv[1], "decode") == 0) {
    l310::RgbPhoto photo;
    char error[192] = {};
    if (!l310::decodePhoto(argv[2], photo, error, sizeof(error))) {
      fprintf(stderr, "%s\n", error); return 1;
    }
    if (argc > 3) {
      FILE* file = fopen(argv[3], "wb");
      if (!file || fwrite(photo.pixels, 3, size_t(photo.width) * photo.height, file) != size_t(photo.width) * photo.height) {
        if (file) fclose(file); l310::releasePhoto(photo); return 1;
      }
      fclose(file);
    }
    printf("{\"width\":%u,\"height\":%u,\"crc32\":\"%08x\"}\n", photo.width, photo.height, photo.crc32);
    l310::releasePhoto(photo);
    return 0;
  }
  if (strcmp(argv[1], "inspect") == 0) {
    l310::RgbPhoto photo;
    char error[192] = {};
    if (!l310::decodePhoto(argv[2], photo, error, sizeof(error))) {
      fprintf(stderr, "%s\n", error); return 1;
    }
    l310::PhotoRenderResult result;
    const bool okay = l310::describePhotoProfile(photo.width, photo.height, photoPaper, result, resolution);
    l310::releasePhoto(photo);
    if (!okay) { fprintf(stderr, "%s\n", result.error); return 1; }
    result.success = true;
    resultJson(result);
    return 0;
  }
  if (strcmp(argv[1], "render") != 0 || argc < 4) return 2;
  FILE* file = fopen(argv[3], "wb");
  if (!file) return 1;
  l310::RendererHooks hooks;
  hooks.context = file;
  hooks.write = writeFile;
  l310::PhotoRenderResult result;
  const bool okay = l310::renderPhoto(argv[2], photoPaper, hooks, result, resolution);
  fclose(file);
  resultJson(result);
  if (!okay) fprintf(stderr, "%s\n", result.error);
  return okay ? 0 : 1;
}
