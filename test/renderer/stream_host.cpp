#include "print_stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

namespace {
struct Files { FILE* input; FILE* output; };
int readFile(void* context, uint8_t* data, size_t bytes) {
  auto* file = static_cast<Files*>(context)->input;
  const size_t read = fread(data, 1, bytes, file);
  return ferror(file) ? -1 : static_cast<int>(read);
}
bool writeFile(void* context, const uint8_t* data, size_t bytes) {
  auto* output = static_cast<Files*>(context)->output;
  return !output || fwrite(data, 1, bytes, output) == bytes;
}
}

int main(int argc, char** argv) {
  if (argc != 6) {
    fprintf(stderr, "stream_host input output|none compressedBytes rawBytes crc32hex\n");
    return 2;
  }
  Files files{fopen(argv[1], "rb"), nullptr};
  if (!files.input) return 2;
  if (strcmp(argv[2], "none") != 0) files.output = fopen(argv[2], "wb");
  if (strcmp(argv[2], "none") != 0 && !files.output) { fclose(files.input); return 2; }
  l310::StreamHooks hooks;
  hooks.context = &files;
  hooks.read = readFile;
  hooks.write = writeFile;
  l310::StreamResult result;
  const bool okay = l310::inflatePrint(hooks, strtoull(argv[3], nullptr, 10),
      strtoull(argv[4], nullptr, 10), strtoul(argv[5], nullptr, 16), result);
  fclose(files.input);
  if (files.output) fclose(files.output);
  printf("{\"success\":%s,\"compressedBytes\":%llu,\"rawBytes\":%llu,\"crc32\":\"%08x\","
         "\"workspaceBytes\":%llu}\n", okay ? "true" : "false",
         static_cast<unsigned long long>(result.compressedRead),
         static_cast<unsigned long long>(result.decoded), result.crc32,
         static_cast<unsigned long long>(result.workspaceBytes));
  if (!okay) fprintf(stderr, "%s\n", result.error);
  return okay ? 0 : 1;
}
