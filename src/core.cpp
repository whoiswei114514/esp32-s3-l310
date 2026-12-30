#include "core.h"

#include <string.h>
#include <strings.h>

namespace l310 {
namespace {
size_t smaller(size_t a, size_t b) { return a < b ? a : b; }
uint16_t little16(const uint8_t* value) {
  return static_cast<uint16_t>(value[0] | (value[1] << 8));
}

bool acceptable(const PrinterInterface& candidate) {
  if (candidate.alternate != 0 || candidate.outAddress == 0 ||
      candidate.outMaxPacket == 0 || candidate.outMaxPacket > 64) {
    return false;
  }
  if (candidate.protocol == 1) {
    return candidate.inAddress == 0;
  }
  return candidate.protocol == 2 && candidate.inAddress != 0 &&
         candidate.inMaxPacket != 0 && candidate.inMaxPacket <= 64;
}

void choose(const PrinterInterface& candidate, PrinterInterface& result) {
  if (acceptable(candidate) &&
      (!result.valid || candidate.protocol > result.protocol)) {
    result = candidate;
    result.valid = true;
  }
}
}  // namespace

void ByteRing::init(uint8_t* data, size_t capacity) {
  data_ = data;
  capacity_ = data ? capacity : 0;
  clear();
}

size_t ByteRing::write(const uint8_t* source, size_t length) {
  if (!source || !capacity_) return 0;
  length = smaller(length, free());
  const size_t tail = (head_ + used_) % capacity_;
  const size_t first = smaller(length, capacity_ - tail);
  memcpy(data_ + tail, source, first);
  memcpy(data_, source + first, length - first);
  used_ += length;
  return length;
}

size_t ByteRing::peek(uint8_t* target, size_t length) const {
  if (!target || !capacity_) return 0;
  length = smaller(length, used_);
  const size_t first = smaller(length, capacity_ - head_);
  memcpy(target, data_ + head_, first);
  memcpy(target + first, data_, length - first);
  return length;
}

size_t ByteRing::consume(size_t length) {
  if (!capacity_) return 0;
  length = smaller(length, used_);
  head_ = (head_ + length) % capacity_;
  used_ -= length;
  return length;
}

size_t ByteRing::read(uint8_t* target, size_t length) {
  const size_t count = peek(target, length);
  consume(count);
  return count;
}

void ByteRing::clear() {
  head_ = 0;
  used_ = 0;
}

bool findPrinterInterface(const uint8_t* data, size_t length,
                          PrinterInterface& result) {
  result = PrinterInterface{};
  if (!data || length < 9 || data[1] != 2 || data[0] < 9 ||
      data[0] > length) return false;
  const size_t total = little16(data + 2);
  if (total < data[0] || total > length) return false;

  PrinterInterface candidate;
  bool inPrinter = false;
  for (size_t offset = data[0]; offset < total;) {
    if (offset + 2 > total) return false;
    const uint8_t size = data[offset];
    const uint8_t type = data[offset + 1];
    if (size < 2 || offset + size > total) return false;
    const uint8_t* item = data + offset;
    if (type == 4) {
      if (size < 9) return false;
      if (inPrinter) choose(candidate, result);
      candidate = PrinterInterface{};
      candidate.number = item[2];
      candidate.alternate = item[3];
      candidate.protocol = item[7];
      inPrinter = item[5] == 7 && item[6] == 1 &&
                  (item[7] == 1 || item[7] == 2);
    } else if (type == 5 && inPrinter) {
      if (size < 7) return false;
      const uint8_t address = item[2];
      const uint16_t packet = little16(item + 4) & 0x07ff;
      if ((item[3] & 3) == 2 && (address & 15) != 0) {
        if (address & 0x80) {
          candidate.inAddress = address;
          candidate.inMaxPacket = packet;
        } else {
          candidate.outAddress = address;
          candidate.outMaxPacket = packet;
        }
      }
    }
    offset += size;
  }
  if (inPrinter) choose(candidate, result);
  return result.valid;
}

PortStatus decodePortStatus(uint8_t value) {
  return {(value & 0x20) != 0, (value & 0x10) != 0, (value & 0x08) != 0};
}

size_t decodeDeviceId(const uint8_t* source, size_t actualLength,
                      char* target, size_t capacity, bool& truncated) {
  truncated = false;
  if (!target || !capacity) return 0;
  target[0] = '\0';
  if (!source || actualLength < 2) return 0;
  const size_t reported = static_cast<size_t>((source[0] << 8) | source[1]);
  if (reported < 2) return 0;
  const size_t available = smaller(actualLength, reported) - 2;
  const size_t count = smaller(available, capacity - 1);
  truncated = reported > actualLength || available > count;
  size_t written = 0;
  for (size_t i = 0; i < count && source[i + 2] != 0; ++i) {
    const uint8_t value = source[i + 2];
    target[written++] = value >= 32 && value < 127 ? static_cast<char>(value) : '?';
  }
  target[written] = '\0';
  return written;
}

bool deviceIdField(const char* source, const char* key,
                   char* target, size_t capacity) {
  if (!target || !capacity) return false;
  target[0] = '\0';
  if (!source || !key) return false;
  const size_t keyLength = strlen(key);
  for (const char* item = source; *item;) {
    const char* end = strchr(item, ';');
    if (!end) end = item + strlen(item);
    while (item < end && *item == ' ') ++item;
    const char* sep = static_cast<const char*>(memchr(item, ':', end - item));
    const char* keyEnd = sep;
    if (sep) while (keyEnd > item && keyEnd[-1] == ' ') --keyEnd;
    if (sep && size_t(keyEnd - item) == keyLength && strncasecmp(item, key, keyLength) == 0) {
      const char* value = sep + 1;
      while (value < end && *value == ' ') ++value;
      const char* last = end;
      while (last > value && last[-1] == ' ') --last;
      const size_t count = smaller(static_cast<size_t>(last - value), capacity - 1);
      memcpy(target, value, count);
      target[count] = '\0';
      if (count) return true;
    }
    item = *end ? end + 1 : end;
  }
  return false;
}

bool elapsed(uint32_t now, uint32_t then, uint32_t interval) {
  return static_cast<uint32_t>(now - then) >= interval;
}

bool deadlineReached(uint32_t now, uint32_t deadline) {
  return static_cast<int32_t>(now - deadline) >= 0;
}

bool maintenanceDue(uint64_t now, uint64_t lastActivity, uint32_t intervalHours,
                    bool enabled, bool active) {
  return enabled && !active && intervalHours >= 1 && intervalHours <= 8760 &&
         now >= lastActivity && now - lastActivity >= intervalHours * 3600000ULL;
}
}  // namespace l310
