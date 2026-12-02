#pragma once

#include <stddef.h>
#include <stdint.h>

namespace l310 {
namespace vendor {

enum class DecodeStatus : uint8_t {
  Okay, InvalidHeader, TruncatedInput, InvalidCode, OutputTooSmall, ScratchTooSmall
};

struct DecodeResult {
  DecodeStatus status = DecodeStatus::InvalidHeader;
  size_t written = 0;
  size_t consumedBits = 0;
};

struct CodecWorkspace {
  uint32_t lookup[4096];
  uint32_t lengths[392];
  uint32_t frequencies[392];
  uint8_t dictionary[16384];
  uint16_t order[392];
  struct Node {
    uint16_t left;
    uint16_t right;
    uint32_t weight;
  } nodes[391];
};

DecodeResult decodeLz(const uint8_t* input, size_t inputBytes,
                      uint8_t* output, size_t outputBytes,
                      CodecWorkspace& workspace);

DecodeResult decodeResource(const uint8_t* input, size_t inputBytes,
                            uint8_t* output, size_t outputBytes,
                            uint8_t* scratch, size_t scratchBytes,
                            CodecWorkspace& workspace);

}  // namespace vendor
}  // namespace l310
