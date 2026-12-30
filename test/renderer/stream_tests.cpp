#include "print_stream.h"
#include <algorithm>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {
const uint8_t fixture[] = {
  120, 218, 237, 200, 49, 13, 128, 48, 16, 0, 64, 102, 44, 176, 84, 66, 73, 13, 32, 224, 109, 144, 116, 123,
  146, 190, 255, 96, 163, 195, 221, 120, 49, 238, 222, 190, 153, 149, 173, 222, 85, 199, 245, 156, 161, 148, 82, 74,
  41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82,
  74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148,
  82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165,
  148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41,
  165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74,
  41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82,
  74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148,
  82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 74, 41, 165, 148, 82, 106, 191, 250, 1, 147, 153, 245, 11,
};
struct Context {
  std::vector<uint8_t> input{fixture, fixture + sizeof(fixture)};
  std::vector<uint8_t> output;
  size_t at = 0;
  size_t readLimit = 4096;
  bool failWrite = false;
  bool cancel = false;
};
int checks = 0;
#define CHECK(test) do { ++checks; if (!(test)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); exit(1); } } while (false)
int read(void* argument, uint8_t* data, size_t bytes) {
  auto* context = static_cast<Context*>(argument);
  const size_t count = std::min({bytes, context->readLimit, context->input.size() - context->at});
  memcpy(data, context->input.data() + context->at, count);
  context->at += count;
  return count;
}
bool write(void* argument, const uint8_t* data, size_t bytes) {
  auto* context = static_cast<Context*>(argument);
  if (context->failWrite) return false;
  context->output.insert(context->output.end(), data, data + bytes);
  return true;
}
bool canceled(void* argument) {
  auto* context = static_cast<Context*>(argument);
  return context->cancel && context->output.size() >= 4096;
}
bool run(Context& context, l310::StreamResult& result, uint64_t rawBytes = 77824, uint32_t crc = 0x2674d6e3) {
  l310::StreamHooks hooks;
  hooks.context = &context;
  hooks.read = read;
  hooks.write = write;
  hooks.canceled = canceled;
  return l310::inflatePrint(hooks, context.input.size(), rawBytes, crc, result);
}
}

int main() {
  l310::StreamResult result;
  const char pattern[] = "L310 photo test\0\x1b@\n";
  for (const size_t size : {size_t{1}, size_t{7}, size_t{4096}}) {
    Context context;
    context.readLimit = size;
    CHECK(run(context, result));
    CHECK(result.workspaceBytes < 64 * 1024);
    CHECK(result.decoded == 77824);
    CHECK(context.output.size() == result.decoded);
    for (size_t i = 0; i < context.output.size(); ++i)
      CHECK(context.output[i] == static_cast<uint8_t>(pattern[i % (sizeof(pattern) - 1)]));
  }
  Context truncated;
  truncated.input.pop_back();
  CHECK(!run(truncated, result));
  Context trailing;
  trailing.input.push_back(0);
  CHECK(!run(trailing, result));
  Context damaged;
  damaged.input[30] ^= 0x80;
  CHECK(!run(damaged, result));
  Context wrongCrc;
  CHECK(!run(wrongCrc, result, 77824, 0));
  Context wrongLength;
  CHECK(!run(wrongLength, result, 10));
  CHECK(wrongLength.output.empty());
  Context stopped;
  stopped.cancel = true;
  CHECK(!run(stopped, result));
  CHECK(stopped.output.size() == 4096);
  Context failedWrite;
  failedWrite.failWrite = true;
  CHECK(!run(failedWrite, result));
  CHECK(failedWrite.output.empty());
  printf("STREAM TESTS PASSED (%d checks): small reads, dictionary rollover, bounded memory, truncation, corruption, CRC, length, cancel\n", checks);
}
