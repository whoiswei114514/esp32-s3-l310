#include "rolling_log_core.h"
#include "probe_core.h"
#include "state.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#include <cstring>

uint64_t testClockMs = 0;

namespace {
size_t checks = 0;
void check(bool okay, const char* expression, int line) {
  ++checks;
  if (!okay) {
    std::cerr << "Line " << line << ": " << expression << '\n';
    std::exit(1);
  }
}
#define CHECK(x) check(bool(x), #x, __LINE__)

struct MemoryFiles : l310::LogStorage {
  std::array<std::vector<char>, l310::kLogSegments> files;
  bool tornAppend = false;
  bool tornCreate = false;
  bool failTruncate = false;
  bool size(unsigned slot, size_t& bytes) override {
    bytes = files.at(slot).size();
    return true;
  }
  bool read(unsigned slot, size_t offset, void* target, size_t bytes) override {
    const auto& file = files.at(slot);
    if (offset > file.size() || bytes > file.size() - offset) return false;
    std::memcpy(target, file.data() + offset, bytes);
    return true;
  }
  bool create(unsigned slot, const void* data, size_t bytes) override {
    const auto* p = static_cast<const char*>(data);
    files.at(slot).assign(p, p + (tornCreate ? bytes / 2 : bytes));
    return !tornCreate;
  }
  bool append(unsigned slot, const void* data, size_t bytes) override {
    const auto* p = static_cast<const char*>(data);
    auto& file = files.at(slot);
    file.insert(file.end(), p, p + (tornAppend ? bytes / 2 : bytes));
    return !tornAppend;
  }
  bool truncate(unsigned slot, size_t bytes) override {
    if (failTruncate) return false;
    files.at(slot).resize(bytes);
    return true;
  }
};

std::string record(unsigned id, size_t size = 512) {
  const std::string first = "{\"record\":" + std::to_string(id) + ",\"padding\":\"";
  const std::string last = "\"}\n";
  return first + std::string(size - first.size() - last.size(), 'x') + last;
}
std::string exported(l310::RollingLog& log, MemoryFiles& files) {
  l310::LogExport plan;
  CHECK(log.beginExport(plan));
  std::string result;
  for (size_t index = 0; index < plan.count; ++index) {
    if (index) CHECK(plan.segments[index - 1].generation <= plan.segments[index].generation);
    const size_t bytes = plan.segments[index].bytes - l310::kLogHeaderBytes;
    std::string data(bytes, '\0');
    CHECK(log.readExport(files, plan, index, 0, &data[0], bytes));
    result += data;
    CHECK(!log.readExport(files, plan, index, bytes, &data[0], 1));
  }
  CHECK(result.size() == plan.bytes);
  log.endExport();
  return result;
}

void levelsAndUtf8() {
  const char* names[] = {"ERROR", "WARN", "INFO", "DEBUG", "TRACE"};
  for (unsigned i = 0; i < 5; ++i) {
    CHECK(l310::validLogLevel(i));
    CHECK(unsigned(l310::parseLogLevel(names[i])) == i);
    CHECK(std::strcmp(l310::logLevelName(static_cast<l310::LogLevel>(i)), names[i]) == 0);
  }
  CHECK(!l310::validLogLevel(5));
  CHECK(!l310::validLogLevel(UINT32_MAX));
  char good[] = "a\xe4\xb8\xad\xf0\x9f\x98\x80";
  l310::trimLogUtf8(good);
  CHECK(std::string(good) == "a\xe4\xb8\xad\xf0\x9f\x98\x80");
  char torn[] = "a\xe4\xb8\xad\xe6\x96";
  l310::trimLogUtf8(torn);
  CHECK(std::string(torn) == "a\xe4\xb8\xad");
  char invalid[] = "a\xc0\x80z";
  l310::trimLogUtf8(invalid);
  CHECK(std::string(invalid) == "a??z");
}

void rollingAndRecovery() {
  MemoryFiles files;
  l310::RollingLog log;
  CHECK(log.recover(files));
  CHECK(log.usedBytes() == 0);
  CHECK(exported(log, files).empty());
  const unsigned total = 3500;
  for (unsigned i = 0; i < total; ++i) {
    const auto line = record(i);
    CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::Stored);
    CHECK(log.usedBytes() <= l310::kLogCapacityBytes);
    for (const auto& file : files.files) CHECK(file.size() <= l310::kLogSegmentBytes);
  }
  CHECK(log.segmentCount() == l310::kLogSegments);
  const unsigned perSegment = (l310::kLogSegmentBytes - l310::kLogHeaderBytes) / 512;
  const unsigned generation = (total - 1) / perSegment + 1;
  const unsigned first = (generation - unsigned(l310::kLogSegments)) * perSegment;
  std::string expected;
  for (unsigned i = first; i < total; ++i) expected += record(i);
  CHECK(exported(log, files) == expected);
  l310::RollingLog restored;
  CHECK(restored.recover(files));
  CHECK(exported(restored, files) == expected);
  l310::LogExport plan;
  CHECK(restored.beginExport(plan));
  const auto newest = plan.segments[plan.count - 1].slot;
  restored.endExport();
  const std::string partial = "{\"unfinished\":";
  files.files[newest].insert(files.files[newest].end(), partial.begin(), partial.end());
  CHECK(restored.recover(files));
  CHECK(restored.repairs() == 1);
  CHECK(exported(restored, files) == expected);
  const auto added = record(total);
  CHECK(restored.append(files, added.data(), added.size()) == l310::LogAppend::Stored);
  CHECK(exported(restored, files) == expected + added);
}

void pinnedAndFailures() {
  MemoryFiles files;
  l310::RollingLog log;
  CHECK(log.recover(files));
  l310::LogExport plan;
  CHECK(log.beginExport(plan));
  auto line = record(1);
  CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::ExportPinned);
  log.endExport();
  CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::Stored);
  CHECK(log.beginExport(plan));
  const auto next = record(2);
  CHECK(log.append(files, next.data(), next.size()) == l310::LogAppend::Stored);
  std::string snapshot(line.size(), '\0');
  CHECK(log.readExport(files, plan, 0, 0, &snapshot[0], snapshot.size()));
  CHECK(snapshot == line);
  CHECK(!log.readExport(files, plan, 0, line.size(), &snapshot[0], 1));
  CHECK(!log.beginExport(plan));
  log.endExport();
  CHECK(exported(log, files) == line + next);
  files.tornAppend = true;
  CHECK(log.append(files, next.data(), next.size()) == l310::LogAppend::IoError);
  files.tornAppend = false;
  CHECK(exported(log, files) == line + next);
  files.files[0][0] ^= 1;
  CHECK(log.recover(files));
  CHECK(log.repairs() == 1);
  CHECK(log.usedBytes() == 0);
  files.tornCreate = true;
  CHECK(log.append(files, next.data(), next.size()) == l310::LogAppend::IoError);
  files.tornCreate = false;
  CHECK(log.recover(files));
  CHECK(log.repairs() == 1);
  CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::Stored);
  const auto before = exported(log, files);
  CHECK(log.append(files, "x", 1) == l310::LogAppend::Invalid);
  CHECK(log.append(files, nullptr, 10) == l310::LogAppend::Invalid);
  CHECK(log.append(files, "x\0\n", 3) == l310::LogAppend::Invalid);
  const auto huge = record(3, l310::kLogBatchBytes + 1);
  CHECK(log.append(files, huge.data(), huge.size()) == l310::LogAppend::Invalid);
  CHECK(exported(log, files) == before);
  while (log.usedBytes() + line.size() <= l310::kLogSegmentBytes) {
    CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::Stored);
  }
  CHECK(log.beginExport(plan));
  CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::ExportPinned);
  log.endExport();
  CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::Stored);
  files.tornAppend = files.failTruncate = true;
  CHECK(log.append(files, line.data(), line.size()) == l310::LogAppend::IoError);
  CHECK(!log.ready());
  files.tornAppend = files.failTruncate = false;
  CHECK(log.recover(files));
  CHECK(log.ready());
}

void transportGates() {
  app::State state;
  CHECK(state.begin());
  state.setPrintPolicy(true, false);
  app::ApSettings settings;
  std::strcpy(settings.ssid, "test");
  std::strcpy(settings.password, "fixture-pass");
  state.setNetwork(settings, true, 0);
  app::Printer printer;
  printer.connected = printer.ready = true;
  state.setPrinter(printer);
  CHECK(state.beginLogExport());
  CHECK(!state.beginLogExport());
  CHECK(!state.beginStorage());
  CHECK(!state.beginNetwork());
  CHECK(!state.scheduleSettings(settings));
  CHECK(!state.scheduleReboot());
  uint32_t id = 0;
  CHECK(state.startJob("test", id));
  const uint8_t data[] = {27,64,0,1,2,3};
  CHECK(state.appendInput(id, data, sizeof(data)));
  uint8_t out[16];
  uint32_t outId = 0;
  CHECK(state.prepareOutput(out, sizeof(out), outId) == sizeof(data));
  CHECK(std::memcmp(data, out, sizeof(data)) == 0);
  state.completeOutput(id, true, sizeof(data), sizeof(data), "");
  state.inputEof(id);
  state.tcpClosed(id);
  state.finishIfPossible();
  CHECK(state.jobPhase(id) == app::JobPhase::Forwarded);
  app::LogContext context;
  state.logContext(context);
  CHECK(context.received == sizeof(data) && context.forwarded == sizeof(data));
  state.endLogExport();
  CHECK(state.beginStorage());
  CHECK(!state.beginLogExport());
  state.endStorage();
  CHECK(state.beginLogExport());
  state.endLogExport();
}
}

int main() {
  levelsAndUtf8();
  rollingAndRecovery();
  pinnedAndFailures();
  transportGates();
  std::cout << checks << " rolling-log checks passed\n";
}
