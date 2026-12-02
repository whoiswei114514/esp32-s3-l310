#include "vendor_codec.h"

#include <algorithm>
#include <cstring>

namespace l310 {
namespace vendor {
namespace {
constexpr unsigned kSymbols = 392;
constexpr unsigned kMaximumBits = 12;
constexpr unsigned kInfinity = 0x7fff;

uint32_t read32(const uint8_t* value) {
  return uint32_t(value[0]) | uint32_t(value[1]) << 8 |
      uint32_t(value[2]) << 16 | uint32_t(value[3]) << 24;
}

bool rebuild(CodecWorkspace& workspace) {
  for (unsigned index = 0; index < kSymbols; ++index) {
    workspace.order[index] = uint16_t(index);
  }
  // Match the vendor's gap sequence and strict comparison, including ties.
  for (unsigned gap = kSymbols / 2; gap; gap >>= 1) {
    for (unsigned index = gap; index < kSymbols; ++index) {
      unsigned position = index;
      while (position >= gap &&
             workspace.frequencies[position - gap] < workspace.frequencies[position]) {
        std::swap(workspace.frequencies[position - gap], workspace.frequencies[position]);
        std::swap(workspace.order[position - gap], workspace.order[position]);
        position -= gap;
      }
    }
  }
  int leaf = kSymbols - 1;
  unsigned queued = 0;
  unsigned built = 0;
  auto take = [&]() -> uint16_t {
    const unsigned leafWeight = leaf >= 0 ? workspace.frequencies[leaf] : kInfinity;
    const unsigned nodeWeight = queued < built ? workspace.nodes[queued].weight : kInfinity;
    if (leafWeight <= nodeWeight) return uint16_t(leaf--);
    return uint16_t(kSymbols + queued++);
  };
  auto weight = [&](uint16_t node) -> uint32_t {
    return node < kSymbols ? workspace.frequencies[node] : workspace.nodes[node - kSymbols].weight;
  };
  while (built < kSymbols - 1) {
    const uint16_t left = take();
    const uint16_t right = take();
    workspace.nodes[built++] = {left, right, weight(left) + weight(right)};
  }
  unsigned counts[16] = {};
  struct Frame { uint16_t node; uint8_t depth; };
  Frame stack[kSymbols];
  size_t pending = 0;
  stack[pending++] = {uint16_t(2 * kSymbols - 2), 0};
  while (pending) {
    const auto frame = stack[--pending];
    if (frame.node < kSymbols) {
      if (!frame.depth || frame.depth > 16) return false;
      ++counts[frame.depth - 1];
    } else {
      const auto& node = workspace.nodes[frame.node - kSymbols];
      stack[pending++] = {node.right, uint8_t(frame.depth + 1)};
      stack[pending++] = {node.left, uint8_t(frame.depth + 1)};
    }
  }
  for (int level = 15; level >= int(kMaximumBits); --level) {
    while (counts[level]) {
      if (counts[level] < 2) return false;
      int shorter = level - 2;
      while (shorter >= 0 && !counts[shorter]) --shorter;
      if (shorter < 0) return false;
      counts[level] -= 2;
      ++counts[level - 1];
      --counts[shorter];
      counts[shorter + 1] += 2;
    }
  }
  unsigned code = 0;
  unsigned bits = 0;
  unsigned remaining = 0;
  for (unsigned index = 0; index < kSymbols; ++index) {
    while (!remaining) {
      if (bits >= kMaximumBits) return false;
      code <<= 1;
      remaining = counts[bits++];
    }
    const unsigned symbol = workspace.order[index];
    workspace.lengths[symbol] = bits;
    const unsigned begin = code << (kMaximumBits - bits);
    const unsigned end = begin + (1u << (kMaximumBits - bits));
    if (end > 4096) return false;
    for (unsigned position = begin; position < end; ++position) workspace.lookup[position] = symbol;
    ++code;
    --remaining;
  }
  std::fill_n(workspace.frequencies, kSymbols, 1);
  return true;
}

class Bits {
 public:
  Bits(const uint8_t* bytes, size_t count) : bytes_(bytes), count_(count) {}
  uint32_t peek(unsigned bits) {
    while (buffered_ < bits) {
      buffer_ = buffer_ << 8 | (position_ < count_ ? bytes_[position_] : 0);
      ++position_;
      buffered_ += 8;
    }
    return buffer_ >> (buffered_ - bits) & ((1u << bits) - 1);
  }
  bool consume(unsigned bits) {
    if (consumed_ > count_ * 8 || bits > count_ * 8 - consumed_) return false;
    if (buffered_ < bits) peek(bits);
    buffered_ -= bits;
    consumed_ += bits;
    return true;
  }
  bool read(unsigned bits, unsigned& value) {
    value = bits ? peek(bits) : 0;
    return consume(bits);
  }
  size_t consumed() const { return consumed_; }

 private:
  const uint8_t* bytes_;
  size_t count_;
  size_t position_ = 0;
  size_t consumed_ = 0;
  uint32_t buffer_ = 0;
  unsigned buffered_ = 0;
};
}  // namespace

DecodeResult decodeLz(const uint8_t* input, size_t inputBytes,
                      uint8_t* output, size_t outputBytes,
                      CodecWorkspace& workspace) {
  DecodeResult result;
  if (!input || inputBytes < 4 || !output || inputBytes > SIZE_MAX / 8) return result;
  const size_t expected = read32(input);
  if (!expected) return result;
  if (expected > outputBytes) {
    result.status = DecodeStatus::OutputTooSmall;
    return result;
  }
  std::fill_n(workspace.dictionary, sizeof(workspace.dictionary), 0);
  std::fill_n(workspace.frequencies, kSymbols, 1);
  if (!rebuild(workspace)) {
    result.status = DecodeStatus::InvalidCode;
    return result;
  }
  Bits bits(input + 4, inputBytes - 4);
  unsigned samples = 3000;
  unsigned ring = 0;
  unsigned previousDistance = 1;
  unsigned previousLength = 1;
  while (result.written < expected) {
    const unsigned symbol = workspace.lookup[bits.peek(kMaximumBits)];
    if (symbol >= kSymbols || symbol == 256) {
      result.status = DecodeStatus::InvalidCode;
      break;
    }
    const unsigned codeBits = workspace.lengths[symbol];
    ++workspace.frequencies[symbol];
    if (++samples == 4096) {
      if (!rebuild(workspace)) {
        result.status = DecodeStatus::InvalidCode;
        break;
      }
      samples = kSymbols;
    }
    if (!bits.consume(codeBits)) {
      result.status = DecodeStatus::TruncatedInput;
      break;
    }
    if (symbol < 256) {
      output[result.written++] = uint8_t(symbol);
      workspace.dictionary[ring] = uint8_t(symbol);
      ring = (ring + 1) & 0x3fff;
      continue;
    }
    const unsigned distanceGroup = (symbol - 257) / 9;
    const unsigned lengthGroup = (symbol - 257) % 9;
    unsigned extra = 0;
    if (distanceGroup) {
      if (!bits.read(distanceGroup - 1, extra)) {
        result.status = DecodeStatus::TruncatedInput;
        break;
      }
      previousDistance = (1u << (distanceGroup - 1)) + extra;
    }
    if (lengthGroup) {
      if (!bits.read(lengthGroup - 1, extra)) {
        result.status = DecodeStatus::TruncatedInput;
        break;
      }
      previousLength = (1u << (lengthGroup - 1)) + extra;
    }
    unsigned source = (ring - previousDistance) & 0x3fff;
    const size_t count = std::min<size_t>(previousLength + 2, expected - result.written);
    for (size_t index = 0; index < count; ++index) {
      const uint8_t value = workspace.dictionary[source];
      output[result.written++] = value;
      workspace.dictionary[ring] = value;
      ring = (ring + 1) & 0x3fff;
      source = (source + 1) & 0x3fff;
    }
  }
  result.consumedBits = bits.consumed() + 32;
  if (result.written == expected) result.status = DecodeStatus::Okay;
  return result;
}

DecodeResult decodeResource(const uint8_t* input, size_t inputBytes,
                            uint8_t* output, size_t outputBytes,
                            uint8_t* scratch, size_t scratchBytes,
                            CodecWorkspace& workspace) {
  DecodeResult result;
  if (!input || !output || inputBytes > SIZE_MAX / 8) return result;
  const uint8_t magic[] = {0x7a, 0xcf, 0x86, 0x5c, 0x7d, 0x90, 0x3c};
  const bool wrapped = inputBytes >= 8 &&
      std::memcmp(input, magic, sizeof(magic)) == 0 &&
      (input[7] == 0xb9 || input[7] == 0xba);
  if (!wrapped) {
    if (inputBytes > outputBytes) {
      result.status = DecodeStatus::OutputTooSmall;
      return result;
    }
    std::memmove(output, input, inputBytes);
    result.status = DecodeStatus::Okay;
    result.written = inputBytes;
    result.consumedBits = inputBytes * 8;
    return result;
  }
  if (inputBytes < 16) return result;
  const size_t encoded = read32(input + 8);
  if (encoded != inputBytes - 12) return result;
  result = decodeLz(input + 12, encoded, output, outputBytes, workspace);
  result.consumedBits += 96;
  if (result.status != DecodeStatus::Okay || input[7] != 0xba) return result;
  auto invalid = [&]() {
    result.status = DecodeStatus::InvalidHeader;
    return result;
  };
  if (result.written < 17 || output[0] != 'E' || output[1] != 'P') return invalid();
  size_t begin = 0;
  size_t count = 0;
  unsigned channels = 0;
  if ((output[14] == '2' || output[14] == ' ') &&
      output[15] >= '1' && output[15] <= '3') {
    if (result.written < 76) return invalid();
    const unsigned first = output[72];
    const unsigned second = output[73];
    const unsigned third = output[74];
    channels = output[75];
    begin = 76u + first + second + third;
    count = size_t(first) * second * third * channels;
  } else {
    if (output[15] != '5' || output[16] != '5') return invalid();
    size_t table = SIZE_MAX;
    for (size_t position = 20; position + 8 <= result.written; position += 4) {
      if (std::memcmp(output + position, "clut", 4) == 0) {
        table = read32(output + position + 4);
        break;
      }
    }
    if (table > result.written || result.written - table < 11 ||
        std::memcmp(output + table, "clut", 4) != 0) return invalid();
    const unsigned dimensions = output[table + 4];
    if (dimensions != 3 && dimensions != 4) return invalid();
    channels = output[table + 5];
    const unsigned first = output[table + 7];
    const unsigned second = output[table + 8];
    const unsigned third = output[table + 9];
    begin = table + 10u + first + second + third + channels;
    count = size_t(channels) * first * second * third;
    if (dimensions == 4) {
      const unsigned fourth = output[table + 10];
      begin += 1u + fourth;
      if (fourth && count > SIZE_MAX / fourth) return invalid();
      count *= fourth;
    }
  }
  if (!channels || !count || begin > result.written ||
      count > result.written - begin || count % channels) return invalid();
  if (!scratch || scratchBytes < count) {
    result.status = DecodeStatus::ScratchTooSmall;
    return result;
  }
  const size_t plane = count / channels;
  // The BA envelope stores planes consecutively; the runtime expects interleaved cells.
  for (size_t cell = 0; cell < plane; ++cell) {
    for (unsigned channel = 0; channel < channels; ++channel) {
      scratch[cell * channels + channel] = output[begin + channel * plane + cell];
    }
  }
  std::memcpy(output + begin, scratch, count);
  return result;
}

}  // namespace vendor
}  // namespace l310
