#include "rolling_log_core.h"
#include "probe_core.h"
#include <string.h>

namespace l310 {
namespace {
uint32_t load32(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void store32(uint8_t* p, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (i * 8));
}
void header(uint8_t* data, uint64_t generation) {
  memset(data, 0, kLogHeaderBytes);
  store32(data, 0x4c334c47);
  store32(data + 4, 1);
  store32(data + 8, static_cast<uint32_t>(generation));
  store32(data + 12, static_cast<uint32_t>(generation >> 32));
  store32(data + 28, probeCrc32(data, 28));
}
bool decode(const uint8_t* data, uint64_t& generation) {
  generation = uint64_t(load32(data + 8)) | uint64_t(load32(data + 12)) << 32;
  return load32(data) == 0x4c334c47 && load32(data + 4) == 1 && generation &&
         load32(data + 28) == probeCrc32(data, 28);
}
}  // namespace

bool validLogLevel(unsigned value) { return value <= unsigned(LogLevel::Trace); }
LogLevel parseLogLevel(const char* text) {
  if (text && strcmp(text, "ERROR") == 0) return LogLevel::Error;
  if (text && strcmp(text, "WARN") == 0) return LogLevel::Warn;
  if (text && strcmp(text, "DEBUG") == 0) return LogLevel::Debug;
  if (text && (strcmp(text, "TRACE") == 0 || strcmp(text, "VERBOSE") == 0)) return LogLevel::Trace;
  return LogLevel::Info;
}
const char* logLevelName(LogLevel level) {
  switch (level) {
    case LogLevel::Error: return "ERROR";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Trace: return "TRACE";
    default: return "INFO";
  }
}
void trimLogUtf8(char* text) {
  if (!text) return;
  auto* p = reinterpret_cast<unsigned char*>(text);
  while (*p) {
    const unsigned count = *p < 0x80 ? 1 : *p >= 0xc2 && *p <= 0xdf ? 2 :
        *p >= 0xe0 && *p <= 0xef ? 3 : *p >= 0xf0 && *p <= 0xf4 ? 4 : 0;
    if (!count) { *p++ = '?'; continue; }
    for (unsigned i = 1; i < count; ++i) {
      if (!p[i]) { *p = 0; return; }
      if ((p[i] & 0xc0) != 0x80) { *p = '?'; p += 1; goto next; }
    }
    if ((count == 3 && ((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] >= 0xa0))) ||
        (count == 4 && ((*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] >= 0x90)))) {
      *p++ = '?';
    } else p += count;
    next: ;
  }
}

bool RollingLog::recover(LogStorage& storage) {
  ready_ = exporting_ = false;
  current_ = -1;
  generation_ = repairs_ = 0;
  for (unsigned slot = 0; slot < kLogSegments; ++slot) {
    segments_[slot] = LogSegment{};
    segments_[slot].slot = slot;
    size_t bytes = 0;
    if (!storage.size(slot, bytes)) return false;
    if (!bytes) continue;
    uint8_t data[kLogHeaderBytes];
    uint64_t generation = 0;
    if (bytes < kLogHeaderBytes || bytes > kLogSegmentBytes ||
        !storage.read(slot, 0, data, sizeof(data)) || !decode(data, generation)) {
      if (!storage.truncate(slot, 0)) return false;
      ++repairs_;
      continue;
    }
    if (bytes > kLogHeaderBytes) {
      char tail[256];
      size_t end = bytes;
      size_t searched = 0;
      size_t repaired = kLogHeaderBytes;
      while (end > kLogHeaderBytes && searched < kLogBatchBytes) {
        const size_t length = end - kLogHeaderBytes < sizeof(tail) ?
            end - kLogHeaderBytes : sizeof(tail);
        if (!storage.read(slot, end - length, tail, length)) return false;
        size_t complete = length;
        while (complete && tail[complete - 1] != '\n') --complete;
        if (complete) { repaired = end - length + complete; break; }
        end -= length;
        searched += length;
      }
      if (repaired != bytes) {
        if (!storage.truncate(slot, repaired)) return false;
        bytes = repaired;
        ++repairs_;
      }
    }
    segments_[slot].generation = generation;
    segments_[slot].bytes = bytes;
    if (generation > generation_) {
      generation_ = generation;
      current_ = static_cast<int>(slot);
    }
  }
  ready_ = true;
  return true;
}

LogAppend RollingLog::append(LogStorage& storage, const char* data, size_t bytes) {
  if (!ready_) return LogAppend::IoError;
  if (!data || !bytes || bytes > kLogBatchBytes || data[bytes - 1] != '\n' ||
      memchr(data, '\0', bytes)) return LogAppend::Invalid;
  if (current_ < 0 || segments_[current_].bytes + bytes > kLogSegmentBytes) {
    if (exporting_) return LogAppend::ExportPinned;
    if (generation_ == UINT64_MAX) return LogAppend::IoError;
    const unsigned slot = current_ < 0 ? 0 : (unsigned(current_) + 1) % kLogSegments;
    uint8_t dataHeader[kLogHeaderBytes];
    header(dataHeader, generation_ + 1);
    if (!storage.create(slot, dataHeader, sizeof(dataHeader))) {
      // A torn replacement must not remain eligible for export in this session.
      segments_[slot].bytes = 0;
      segments_[slot].generation = 0;
      return LogAppend::IoError;
    }
    current_ = static_cast<int>(slot);
    segments_[slot].slot = slot;
    segments_[slot].generation = ++generation_;
    segments_[slot].bytes = kLogHeaderBytes;
  }
  auto& segment = segments_[current_];
  if (!storage.append(segment.slot, data, bytes)) {
    if (!storage.truncate(segment.slot, segment.bytes)) ready_ = false;
    return LogAppend::IoError;
  }
  segment.bytes += bytes;
  return LogAppend::Stored;
}

bool RollingLog::beginExport(LogExport& plan) {
  if (!ready_ || exporting_) return false;
  plan = LogExport{};
  for (const auto& segment : segments_) {
    if (!segment.generation || segment.bytes <= kLogHeaderBytes) continue;
    size_t at = plan.count;
    while (at && plan.segments[at - 1].generation > segment.generation) {
      plan.segments[at] = plan.segments[at - 1];
      --at;
    }
    plan.segments[at] = segment;
    ++plan.count;
    plan.bytes += segment.bytes - kLogHeaderBytes;
  }
  exporting_ = true;
  return true;
}

bool RollingLog::readExport(LogStorage& storage, const LogExport& plan, size_t index,
                           size_t offset, void* data, size_t bytes) {
  if (!exporting_ || index >= plan.count || !data) return false;
  const auto& segment = plan.segments[index];
  if (segment.slot >= kLogSegments || segments_[segment.slot].generation != segment.generation ||
      offset > segment.bytes - kLogHeaderBytes ||
      bytes > segment.bytes - kLogHeaderBytes - offset) return false;
  return storage.read(segment.slot, kLogHeaderBytes + offset, data, bytes);
}

size_t RollingLog::usedBytes() const {
  size_t bytes = 0;
  for (const auto& segment : segments_) bytes += segment.bytes;
  return bytes;
}
size_t RollingLog::segmentCount() const {
  size_t count = 0;
  for (const auto& segment : segments_) if (segment.generation) ++count;
  return count;
}
}  // namespace l310
