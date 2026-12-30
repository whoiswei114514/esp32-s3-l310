#pragma once

#include <stddef.h>
#include <stdint.h>

namespace l310 {
constexpr size_t kLogSegments = 8;
constexpr size_t kLogSegmentBytes = 128 * 1024;
constexpr size_t kLogCapacityBytes = kLogSegments * kLogSegmentBytes;
constexpr size_t kLogHeaderBytes = 32;
constexpr size_t kLogBatchBytes = 4096;

enum class LogLevel : uint8_t { Error, Warn, Info, Debug, Trace };
bool validLogLevel(unsigned value);
LogLevel parseLogLevel(const char* text);
const char* logLevelName(LogLevel level);
void trimLogUtf8(char* text);

class LogStorage {
 public:
  virtual ~LogStorage() = default;
  virtual bool size(unsigned slot, size_t& bytes) = 0;
  virtual bool read(unsigned slot, size_t offset, void* data, size_t bytes) = 0;
  virtual bool create(unsigned slot, const void* header, size_t bytes) = 0;
  virtual bool append(unsigned slot, const void* data, size_t bytes) = 0;
  virtual bool truncate(unsigned slot, size_t bytes) = 0;
};

struct LogSegment {
  unsigned slot = 0;
  uint64_t generation = 0;
  size_t bytes = 0;
};

struct LogExport {
  LogSegment segments[kLogSegments];
  size_t count = 0;
  size_t bytes = 0;
};

enum class LogAppend { Stored, ExportPinned, Invalid, IoError };

// All calls are serialized by the platform adapter; export pins prevent rotation.
class RollingLog {
 public:
  bool recover(LogStorage& storage);
  LogAppend append(LogStorage& storage, const char* data, size_t bytes);
  bool beginExport(LogExport& plan);
  void endExport() { exporting_ = false; }
  bool readExport(LogStorage& storage, const LogExport& plan, size_t index,
                  size_t offset, void* data, size_t bytes);
  size_t usedBytes() const;
  size_t segmentCount() const;
  size_t repairs() const { return repairs_; }
  bool ready() const { return ready_; }
  bool exporting() const { return exporting_; }

 private:
  LogSegment segments_[kLogSegments];
  int current_ = -1;
  uint64_t generation_ = 0;
  size_t repairs_ = 0;
  bool ready_ = false;
  bool exporting_ = false;
};
}  // namespace l310
