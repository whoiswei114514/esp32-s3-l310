#include "state.h"
#include "photo_core.h"
#include "persistent_log.h"
#include "quiet_hours_core.h"

#include <stdarg.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"

namespace app {
State state;
QueueHandle_t serialLogs = nullptr;

namespace {
class Lock {
 public:
  explicit Lock(SemaphoreHandle_t mutex) : mutex_(mutex) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
  }
  ~Lock() { xSemaphoreGive(mutex_); }
 private:
  SemaphoreHandle_t mutex_;
};

void copyText(char* target, size_t capacity, const char* source) {
  snprintf(target, capacity, "%s", source ? source : "");
}
}  // namespace

const char* phaseName(JobPhase phase) {
  switch (phase) {
    case JobPhase::Receiving: return "receiving";
    case JobPhase::Draining: return "draining";
    case JobPhase::Forwarded: return "forwarded";
    case JobPhase::Failed: return "failed";
    case JobPhase::Canceled: return "canceled";
    case JobPhase::Held: return "held";
    default: return "idle";
  }
}

bool State::begin() {
  mutex_ = xSemaphoreCreateMutex();
  serialLogs = xQueueCreate(16, sizeof(LogEntry));
  size_t capacity = kPsramQueue;
  outputMemory_ = static_cast<uint8_t*>(
      heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!outputMemory_) {
    capacity = kInternalQueue;
    outputMemory_ = static_cast<uint8_t*>(
        heap_caps_malloc(capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  replyMemory_ = static_cast<uint8_t*>(
      heap_caps_malloc(kReplyQueue, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (!mutex_ || !serialLogs || !outputMemory_ || !replyMemory_) return false;
  output_.init(outputMemory_, capacity);
  replies_.init(replyMemory_, kReplyQueue);
  persistent_log::prepare();
  return true;
}

void State::snapshot(Snapshot& result) {
  Lock lock(mutex_);
  result = value_;
  result.queued = output_.size();
  result.capacity = output_.capacity();
  result.replyQueued = replies_.size();
  result.recoveryCounting = value_.recoveryRequired && !recoveryBusyLocked();
  const uint64_t idleMs = esp_timer_get_time() / 1000ULL - recoveryIdleSinceMs_;
  result.recoveryRemainingMs = !value_.recoveryRequired ? 0 : !result.recoveryCounting
      ? kRecoveryIdleMs : idleMs >= kRecoveryIdleMs ? 0 : kRecoveryIdleMs - idleMs;
}

void State::transportSnapshot(TransportSnapshot& result) {
  Lock lock(mutex_);
  result.job = value_.job;
  result.queued = output_.size();
  result.capacity = output_.capacity();
  result.active = value_.active;
  result.inputClosed = value_.inputClosed;
  result.outBusy = value_.outBusy;
  result.abortRequested = value_.abortRequested;
  result.storageBusy = value_.storageBusy;
  result.outStartedMs = value_.outStartedMs;
}

void State::logContext(LogContext& result) {
  Lock lock(mutex_);
  result.jobId = value_.job.id;
  result.received = value_.job.received;
  result.forwarded = value_.job.forwarded;
  result.replied = value_.job.replied;
  result.usbWaitMs = value_.job.usbOutWaitMs;
  result.usbMaxMs = value_.job.usbOutMaxMs;
  result.queued = static_cast<uint32_t>(output_.size());
  result.failures = value_.totalFailures;
  result.rssi = value_.station.rssi;
  result.disconnectReason = value_.station.disconnectReason;
  result.phase = static_cast<uint8_t>(value_.job.phase);
  result.portStatus = value_.printer.portBits;
  result.active = value_.active;
  result.printerConnected = value_.printer.connected;
  result.printerFault = value_.printer.fault;
  result.portStatusFresh = value_.printer.connected && value_.printer.statusValid &&
      !l310::elapsed(millis(), value_.printer.statusMs, kStatusFreshMs);
  result.stationConnected = value_.station.connected;
  result.recoveryRequired = value_.recoveryRequired;
  result.storageBusy = value_.storageBusy;
  result.networkBusy = value_.networkBusy;
  result.configPending = value_.configPending;
}

void State::setNetwork(const ApSettings& settings, bool ready, uint8_t stations) {
  Lock lock(mutex_);
  value_.settings = settings;
  value_.apReady = ready;
  value_.stations = stations;
}

void State::setStation(const StationStatus& status) {
  Lock lock(mutex_);
  value_.station = status;
}

void State::setAccessPointIp(const char* ip) {
  Lock lock(mutex_);
  copyText(value_.apIp, sizeof(value_.apIp), ip);
}

void State::setPrinter(const Printer& printer) {
  Lock lock(mutex_);
  value_.printer = printer;
  if (kProduction && printer.connected &&
      !l310::isPhotoTestL310(printer.vid, printer.pid, printer.model, printer.interface)) {
    value_.printer.ready = false;
    copyText(value_.printer.error, sizeof(value_.printer.error), "仅支持 EPSON L310，请检查 USB 设备");
  }
  if (value_.active && (!printer.connected || printer.fault || !value_.printer.ready)) {
    abortLocked(value_.printer.error[0] ? value_.printer.error : "USB printer disconnected", false);
  }
}

bool State::startJob(const char* peer, uint32_t& id, JobSource source,
                     uint64_t expectedActivityMs) {
  if (kProbeOnly) return false;
  if (kProduction && source == JobSource::PhotoTest) return false;
  Lock lock(mutex_);
  if (expectedActivityMs != UINT64_MAX && value_.lastActivityMs != expectedActivityMs) return false;
  const bool standalonePhoto = kPhotoTest && source == JobSource::PhotoTest;
  if (value_.active || !value_.tcpClosed || value_.outBusy || value_.inBusy ||
      !value_.printer.connected || !value_.printer.ready || value_.printer.fault ||
      (!standalonePhoto && !value_.networkReady()) ||
      value_.recoveryRequired || value_.configPending || value_.rebootPending ||
      value_.storageBusy || value_.networkBusy) {
    return false;
  }
  output_.clear();
  replies_.clear();
  value_.job = Job{};
  value_.job.id = ++value_.totalJobs;
  value_.job.startedMs = millis();
  value_.job.phase = JobPhase::Receiving;
  if (kProduction && (printPolicyCheck_ ? printPolicyCheck_() : quiet_)) {
    value_.job.phase = JobPhase::Held;
    copyText(value_.job.reason, sizeof(value_.job.reason),
             "等待浏览器确认或限制时段结束");
  }
  confirmationNonce_ = 0;
  confirmationDeadlineMs_ = 0;
  heldStartedMs_ = esp_timer_get_time() / 1000ULL;
  value_.job.source = source;
  copyText(value_.job.peer, sizeof(value_.job.peer), peer);
  value_.active = true;
  value_.inputClosed = false;
  value_.tcpClosed = source != JobSource::Tcp;
  value_.abortRequested = false;
  canceled_ = false;
  id = value_.job.id;
  return true;
}

void State::setPrintPolicyCheck(bool (*check)()) {
  Lock lock(mutex_);
  printPolicyCheck_ = check;
}

void State::setPrintPolicy(bool trusted, bool quiet) {
  Lock lock(mutex_);
  quiet_ = trusted && quiet;
  if (!value_.active || value_.abortRequested || value_.job.phase != JobPhase::Held) return;
  const uint64_t now = esp_timer_get_time() / 1000ULL;
  if (now - heldStartedMs_ >= l310::kHeldLimitMs) {
    abortLocked("等待放行超过 24 小时；发送端须重新提交", true);
  } else if (!(printPolicyCheck_ ? printPolicyCheck_() : quiet_)) {
    value_.job.phase = value_.inputClosed ? JobPhase::Draining : JobPhase::Receiving;
    copyText(value_.job.reason, sizeof(value_.job.reason), "时间策略已自动放行");
    confirmationNonce_ = 0;
  }
}

bool State::heldChallenge(uint32_t id, uint64_t nonce) {
  Lock lock(mutex_);
  if (!nonce || !value_.active || value_.abortRequested ||
      value_.job.id != id || value_.job.phase != JobPhase::Held) return false;
  confirmationNonce_ = nonce;
  confirmationDeadlineMs_ = esp_timer_get_time() / 1000ULL + l310::kConfirmationMs;
  return true;
}

bool State::confirmHeld(uint32_t id, uint64_t nonce) {
  Lock lock(mutex_);
  if (!nonce || nonce != confirmationNonce_ || !value_.active ||
      value_.abortRequested || value_.job.id != id || value_.job.phase != JobPhase::Held ||
      esp_timer_get_time() / 1000ULL >= confirmationDeadlineMs_) return false;
  confirmationNonce_ = 0;
  value_.job.quietConfirmed = true;
  value_.job.phase = value_.inputClosed ? JobPhase::Draining : JobPhase::Receiving;
  copyText(value_.job.reason, sizeof(value_.job.reason), "浏览器已确认当前任务立即打印");
  return true;
}

void State::restoreRecovery() {
  Lock lock(mutex_);
  value_.recoveryRequired = true;
  recoveryIdleSinceMs_ = esp_timer_get_time() / 1000ULL;
}

size_t State::inputSpace() {
  Lock lock(mutex_);
  return value_.active && !value_.abortRequested && value_.job.phase != JobPhase::Held
      ? output_.free() : 0;
}

bool State::jobActive(uint32_t id) {
  Lock lock(mutex_);
  return value_.active && value_.job.id == id && !value_.abortRequested;
}

JobPhase State::jobPhase(uint32_t id) {
  Lock lock(mutex_);
  if (!id) return JobPhase::Idle;
  if (value_.job.id == id) return value_.job.phase;
  for (size_t i = 0; i < value_.historyCount; ++i) {
    if (value_.history[i].id == id) return value_.history[i].phase;
  }
  return JobPhase::Idle;
}

bool State::appendInput(uint32_t id, const uint8_t* data, size_t length) {
  Lock lock(mutex_);
  if (!value_.active || value_.job.id != id || value_.abortRequested ||
      value_.inputClosed || value_.job.phase == JobPhase::Held || output_.free() < length) return false;
  const size_t written = output_.write(data, length);
  value_.job.received += written;
  if (written) value_.lastActivityMs = esp_timer_get_time() / 1000ULL;
  return written == length;
}

void State::inputEof(uint32_t id) {
  Lock lock(mutex_);
  if (!value_.active || value_.job.id != id) return;
  value_.inputClosed = true;
  if (!value_.abortRequested && value_.job.phase != JobPhase::Held) value_.job.phase = JobPhase::Draining;
}

void State::tcpClosed(uint32_t id) {
  Lock lock(mutex_);
  if (value_.job.id == id) value_.tcpClosed = true;
}

void State::abortLocked(const char* reason, bool canceled) {
  if (!value_.active || value_.abortRequested) return;
  value_.abortRequested = true;
  value_.inputClosed = true;
  canceled_ = canceled;
  copyText(value_.job.reason, sizeof(value_.job.reason), reason);
  // 已送出的数据无法撤回；待传输结束后连续空闲 15 分钟自动解锁。
  if (value_.job.received || value_.job.forwarded) {
    value_.recoveryRequired = true;
    recoveryIdleSinceMs_ = esp_timer_get_time() / 1000ULL;
  }
}

void State::abortJob(const char* reason, bool canceled) {
  Lock lock(mutex_);
  abortLocked(reason, canceled);
}

void State::abortJob(uint32_t id, const char* reason, bool canceled) {
  Lock lock(mutex_);
  if (value_.job.id == id) abortLocked(reason, canceled);
}

size_t State::prepareOutput(uint8_t* target, size_t capacity, uint32_t& id) {
  Lock lock(mutex_);
  if (!value_.active || value_.abortRequested || value_.outBusy ||
      value_.job.phase == JobPhase::Held ||
      !value_.printer.ready || value_.printer.fault) return 0;
  const size_t count = output_.peek(target, capacity);
  if (count) {
    value_.outBusy = true;
    value_.outStartedMs = millis();
    id = value_.job.id;
  }
  return count;
}

void State::completeOutput(uint32_t id, bool completed, size_t actual,
                           size_t requested, const char* error) {
  Lock lock(mutex_);
  value_.outBusy = false;
  if (!value_.active || value_.job.id != id) return;
  const uint32_t waited = uint32_t(millis() - value_.outStartedMs);
  value_.job.usbOutWaitMs += waited;
  if (waited > value_.job.usbOutMaxMs) value_.job.usbOutMaxMs = waited;
  ++value_.job.usbOutTransfers;
  if (completed && actual > 0 && actual <= requested && actual <= output_.size()) {
    output_.consume(actual);
    value_.job.forwarded += actual;
    value_.lastActivityMs = esp_timer_get_time() / 1000ULL;
  } else if (!value_.abortRequested) {
    // 错误 URB 可能已经部分发出，绝不能整块重试而造成重复打印。
    abortLocked(error ? error : "USB OUT transfer failed", false);
  }
}

bool State::prepareInput() {
  Lock lock(mutex_);
  if (!value_.active || value_.abortRequested || value_.inBusy ||
      value_.job.phase == JobPhase::Held ||
      (value_.job.source != JobSource::Tcp && value_.job.source != JobSource::PhotoTest &&
       value_.job.source != JobSource::Ipp) ||
      (value_.inputClosed && !output_.size() && !value_.outBusy) ||
      replies_.free() < kReplyChunk) return false;
  value_.inBusy = true;
  return true;
}

void State::completeInput(const uint8_t* data, size_t length, bool completed,
                          bool intentionalCancel, const char* error) {
  Lock lock(mutex_);
  value_.inBusy = false;
  if (!value_.active || value_.abortRequested || intentionalCancel) return;
  if (completed && length <= replies_.free()) {
    replies_.write(data, length);
    value_.job.usbReplyBytes += length;
    ++value_.job.usbInTransfers;
  } else {
    abortLocked(error ? error : "USB IN reply overflow", false);
  }
}

size_t State::peekReply(uint8_t* data, size_t capacity) {
  Lock lock(mutex_);
  return replies_.peek(data, capacity);
}

void State::consumeReply(uint32_t id, size_t length) {
  Lock lock(mutex_);
  if (value_.job.id == id) value_.job.replied += replies_.consume(length);
}

void State::discardReplies() {
  Lock lock(mutex_);
  replies_.clear();
}

void State::archiveLocked() {
  for (size_t i = kHistoryCount - 1; i > 0; --i) value_.history[i] = value_.history[i - 1];
  value_.history[0] = value_.job;
  if (value_.historyCount < kHistoryCount) ++value_.historyCount;
}

void State::finishIfPossible() {
  Lock lock(mutex_);
  if (!value_.active || value_.outBusy || value_.inBusy) return;
  if (!value_.abortRequested && value_.job.phase == JobPhase::Held) return;
  if (value_.abortRequested) {
    if (!value_.tcpClosed) return;
    output_.clear();
    replies_.clear();
    value_.job.phase = canceled_ ? JobPhase::Canceled : JobPhase::Failed;
    ++value_.totalFailures;
  } else {
    if (!value_.inputClosed || output_.size()) return;
    value_.job.phase = JobPhase::Forwarded;
    copyText(value_.job.reason, sizeof(value_.job.reason),
             value_.job.received ? "USB 已确认接收；纸面完成状态未知" : "空 TCP 连接");
  }
  value_.job.endedMs = millis();
  if (value_.job.received) value_.lastActivityMs = esp_timer_get_time() / 1000ULL;
  value_.active = false;
  if (value_.recoveryRequired) recoveryIdleSinceMs_ = esp_timer_get_time() / 1000ULL;
  archiveLocked();
}

bool State::recoveryBusyLocked() const {
  return value_.active || !value_.tcpClosed || value_.outBusy || value_.inBusy ||
      output_.size() || replies_.size() || value_.storageBusy || value_.networkBusy ||
      value_.configPending || value_.rebootPending;
}

void State::noteUserActivity() {
  Lock lock(mutex_);
  if (value_.recoveryRequired) recoveryIdleSinceMs_ = esp_timer_get_time() / 1000ULL;
}

bool State::tickRecovery() {
  Lock lock(mutex_);
  if (!value_.recoveryRequired) return false;
  const uint64_t now = esp_timer_get_time() / 1000ULL;
  if (recoveryBusyLocked()) {
    recoveryIdleSinceMs_ = now;
    return false;
  }
  if (now - recoveryIdleSinceMs_ < kRecoveryIdleMs) return false;
  // Only release the bridge lock. Admission still checks USB ready/fault and
  // quiet hours; never replay the failed stream or change its history result.
  value_.recoveryRequired = false;
  ++value_.recoveryAutoReleases;
  return true;
}

bool State::clearRecovery() {
  Lock lock(mutex_);
  if (value_.active || !value_.tcpClosed || value_.outBusy || value_.inBusy ||
      value_.printer.fault || !value_.printer.ready) return false;
  value_.recoveryRequired = false;
  return true;
}

bool State::scheduleSettings(const ApSettings& settings) {
  if (!validApPassword(settings.password)) return false;
  Lock lock(mutex_);
  if (value_.active || !value_.tcpClosed || value_.configPending ||
      value_.rebootPending || value_.storageBusy || value_.networkBusy || value_.logExporting) return false;
  pendingSettings_ = settings;
  stationSettingsPending_ = false;
  settingsTaken_ = false;
  value_.configPending = true;
  return true;
}

bool State::takeSettings(ApSettings& settings) {
  Lock lock(mutex_);
  if (!value_.configPending || settingsTaken_ || stationSettingsPending_) return false;
  settings = pendingSettings_;
  settingsTaken_ = true;
  return true;
}

bool State::scheduleStationSettings(const StationSettings& settings) {
  if (!validStationSettings(settings)) return false;
  Lock lock(mutex_);
  if (value_.active || !value_.tcpClosed || value_.configPending ||
      value_.rebootPending || value_.storageBusy || value_.networkBusy || value_.logExporting) return false;
  pendingStation_ = settings;
  stationSettingsPending_ = true;
  settingsTaken_ = false;
  value_.configPending = true;
  return true;
}

bool State::takeStationSettings(StationSettings& settings) {
  Lock lock(mutex_);
  if (!value_.configPending || settingsTaken_ || !stationSettingsPending_) return false;
  settings = pendingStation_;
  settingsTaken_ = true;
  return true;
}

void State::settingsApplied() {
  Lock lock(mutex_);
  value_.configPending = false;
  stationSettingsPending_ = false;
}

bool State::scheduleReboot() {
  Lock lock(mutex_);
  if (value_.active || !value_.tcpClosed || value_.configPending ||
      value_.rebootPending || value_.storageBusy || value_.networkBusy || value_.logExporting) return false;
  value_.rebootPending = true;
  return true;
}

bool State::beginStorage() {
  Lock lock(mutex_);
  if (value_.active || !value_.tcpClosed || value_.configPending ||
      value_.rebootPending || value_.storageBusy || value_.networkBusy || value_.outBusy ||
      value_.inBusy || value_.logExporting) return false;
  value_.storageBusy = true;
  return true;
}

void State::endStorage() {
  Lock lock(mutex_);
  value_.storageBusy = false;
}

bool State::finishStorageForReboot() {
  Lock lock(mutex_);
  if (!value_.storageBusy || value_.active || !value_.tcpClosed ||
      value_.outBusy || value_.inBusy || value_.configPending || value_.networkBusy) return false;
  value_.storageBusy = false;
  value_.rebootPending = true;
  return true;
}

bool State::beginNetwork() {
  Lock lock(mutex_);
  if (value_.active || !value_.tcpClosed || value_.configPending ||
      value_.rebootPending || value_.storageBusy || value_.networkBusy ||
      value_.outBusy || value_.inBusy || value_.logExporting) return false;
  value_.networkBusy = true;
  return true;
}

void State::endNetwork() {
  Lock lock(mutex_);
  value_.networkBusy = false;
}

bool State::beginLogExport() {
  Lock lock(mutex_);
  if (value_.logExporting || value_.storageBusy || value_.configPending ||
      value_.networkBusy || value_.rebootPending) return false;
  value_.logExporting = true;
  return true;
}

void State::endLogExport() {
  Lock lock(mutex_);
  value_.logExporting = false;
}

void State::pushLog(const LogEntry& entry) {
  Lock lock(mutex_);
  for (size_t i = kLogCount - 1; i > 0; --i) value_.logs[i] = value_.logs[i - 1];
  value_.logs[0] = entry;
  if (value_.logCount < kLogCount) ++value_.logCount;
}

void logf(const char* level, const char* format, ...) {
  if (!persistent_log::accepts(level)) return;
  LogEntry entry;
  entry.ms = millis();
  copyText(entry.level, sizeof(entry.level), level);
  va_list args;
  va_start(args, format);
  vsnprintf(entry.text, sizeof(entry.text), format, args);
  va_end(args);
  state.pushLog(entry);
  // 日志队列满时丢日志，不阻塞 USB 和 TCP 数据通路。
  if (serialLogs) xQueueSend(serialLogs, &entry, 0);
  persistent_log::capture(entry);
}
}  // namespace app
