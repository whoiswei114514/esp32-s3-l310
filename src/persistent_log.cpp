#include "persistent_log.h"

#if APP_PRODUCTION
#include "state.h"
#include <Preferences.h>
#include <atomic>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

namespace app {
namespace persistent_log {
namespace {
struct Settings {
  uint32_t schema = 1;
  uint32_t level = unsigned(l310::LogLevel::Info);
  uint32_t enabled = 1;
};
struct Record {
  LogEntry entry;
  LogContext context;
  uint64_t uptimeMs = 0;
  bool sdk = false;
  bool contextValid = false;
  bool persist = true;
};

class Files : public l310::LogStorage {
 public:
  bool size(unsigned slot, size_t& bytes) override {
    char name[64];
    path(slot, name);
    struct stat info;
    if (::stat(name, &info) != 0) {
      bytes = 0;
      return errno == ENOENT;
    }
    if (!S_ISREG(info.st_mode) || info.st_size < 0) return false;
    bytes = static_cast<size_t>(info.st_size);
    return true;
  }
  bool read(unsigned slot, size_t offset, void* data, size_t bytes) override {
    char name[64];
    path(slot, name);
    const int fd = ::open(name, O_RDONLY);
    if (fd < 0) return false;
    bool okay = ::lseek(fd, offset, SEEK_SET) == static_cast<off_t>(offset);
    size_t received = 0;
    while (okay && received < bytes) {
      const ssize_t count = ::read(fd, static_cast<char*>(data) + received, bytes - received);
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0) okay = false;
      else received += static_cast<size_t>(count);
    }
    const bool closed = ::close(fd) == 0;
    return okay && closed;
  }
  bool create(unsigned slot, const void* data, size_t bytes) override {
    return write(slot, data, bytes, O_WRONLY | O_CREAT | O_TRUNC);
  }
  bool append(unsigned slot, const void* data, size_t bytes) override {
    return write(slot, data, bytes, O_WRONLY | O_APPEND);
  }
  bool truncate(unsigned slot, size_t bytes) override {
    char name[64];
    path(slot, name);
    const int fd = ::open(name, O_RDWR);
    if (fd < 0) return bytes == 0 && errno == ENOENT;
    const bool okay = ::ftruncate(fd, static_cast<off_t>(bytes)) == 0 && ::fsync(fd) == 0;
    const bool closed = ::close(fd) == 0;
    return okay && closed;
  }
 private:
  static void path(unsigned slot, char* name) {
    snprintf(name, 64, "/littlefs/l310-logs/segment-%u.bin", slot);
  }
  static bool write(unsigned slot, const void* data, size_t bytes, int flags) {
    char name[64];
    path(slot, name);
    const int fd = ::open(name, flags, 0600);
    if (fd < 0) return false;
    size_t written = 0;
    bool okay = true;
    while (written < bytes) {
      const ssize_t count = ::write(fd, static_cast<const char*>(data) + written, bytes - written);
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0) { okay = false; break; }
      written += static_cast<size_t>(count);
    }
    if (::fsync(fd) != 0) okay = false;
    if (::close(fd) != 0) okay = false;
    return okay;
  }
};

Files files;
l310::RollingLog store;
SemaphoreHandle_t mutex = nullptr;
QueueHandle_t normalQueue = nullptr;
QueueHandle_t criticalQueue = nullptr;
TaskHandle_t worker = nullptr;
char* writeBatch = nullptr;
std::atomic<unsigned> selectedLevel{unsigned(l310::LogLevel::Info)};
std::atomic<bool> recording{true};
std::atomic<uint32_t> settingsGeneration{0};
std::atomic<uint32_t> savedSettingsGeneration{0};
std::atomic<uint32_t> flushRequest{0};
std::atomic<uint32_t> flushDone{0};
std::atomic<uint32_t> dropped{0};
std::atomic<uint32_t> criticalDropped{0};
std::atomic<uint32_t> pendingBatch{0};
std::atomic<uint32_t> pendingRecord{0};
uint32_t bootId = 0;
uint32_t recordId = 0;
uint64_t storedRecords = 0;
char storageError[96] = {};
char settingsError[96] = {};
bool bootSaved = false;
vprintf_like_t previousPrint = nullptr;

class Lock {
 public:
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

void enqueue(Record& record) {
  if (!normalQueue || !criticalQueue) return;
  const bool critical = unsigned(l310::parseLogLevel(record.entry.level)) <= unsigned(l310::LogLevel::Warn);
  QueueHandle_t queue = critical ? criticalQueue : normalQueue;
  if (xQueueSend(queue, &record, 0) == pdPASS) return;
  if (critical) {
    Record discarded;
    if (xQueueReceive(queue, &discarded, 0) == pdPASS) {
      criticalDropped.fetch_add(1);
      dropped.fetch_add(1);
      if (xQueueSend(queue, &record, 0) == pdPASS) return;
    }
    criticalDropped.fetch_add(1);
  }
  dropped.fetch_add(1);
}

int sdkPrint(const char* format, va_list arguments) {
  va_list copy;
  va_copy(copy, arguments);
  char text[192];
  vsnprintf(text, sizeof(text), format, copy);
  va_end(copy);
  const int result = previousPrint ? previousPrint(format, arguments) : 0;
  const char* p = text;
  if (*p == '\033') {
    const char* end = strchr(p, 'm');
    if (end) p = end + 1;
  }
  const char* level = *p == 'E' ? "ERROR" : *p == 'W' ? "WARN" : *p == 'I' ? "INFO" : nullptr;
  if (level && accepts(level)) {
    Record record;
    record.sdk = true;
    record.persist = recording.load();
    record.uptimeMs = esp_timer_get_time() / 1000ULL;
    record.entry.ms = millis();
    snprintf(record.entry.level, sizeof(record.entry.level), "%s", level);
    snprintf(record.entry.text, sizeof(record.entry.text), "%s", p);
    l310::trimLogUtf8(record.entry.text);
    enqueue(record);
  }
  return result;
}

char* encode(const Record& record) {
  cJSON* root = cJSON_CreateObject();
  if (!root) return nullptr;
  cJSON_AddStringToObject(root, "type", "event");
  cJSON_AddNumberToObject(root, "boot", bootId);
  cJSON_AddNumberToObject(root, "sequence", ++recordId);
  cJSON_AddNumberToObject(root, "uptimeMs", static_cast<double>(record.uptimeMs));
  cJSON_AddStringToObject(root, "level", record.entry.level);
  cJSON_AddStringToObject(root, "source", record.sdk ? "sdk" : "app");
  cJSON_AddStringToObject(root, "message", record.entry.text);
  if (record.contextValid) {
    const auto& c = record.context;
    cJSON* context = cJSON_AddObjectToObject(root, "context");
    cJSON_AddNumberToObject(context, "job", c.jobId);
    cJSON_AddStringToObject(context, "phase", phaseName(static_cast<JobPhase>(c.phase)));
    cJSON_AddNumberToObject(context, "received", static_cast<double>(c.received));
    cJSON_AddNumberToObject(context, "forwarded", static_cast<double>(c.forwarded));
    cJSON_AddNumberToObject(context, "replied", static_cast<double>(c.replied));
    cJSON_AddNumberToObject(context, "queued", c.queued);
    cJSON_AddNumberToObject(context, "usbWaitMs", static_cast<double>(c.usbWaitMs));
    cJSON_AddNumberToObject(context, "usbMaxMs", c.usbMaxMs);
    cJSON_AddNumberToObject(context, "wifiRssi", c.rssi);
    cJSON_AddNumberToObject(context, "disconnectReason", c.disconnectReason);
    cJSON_AddBoolToObject(context, "active", c.active);
    cJSON_AddBoolToObject(context, "printerConnected", c.printerConnected);
    cJSON_AddBoolToObject(context, "printerFault", c.printerFault);
    cJSON_AddBoolToObject(context, "stationConnected", c.stationConnected);
    cJSON_AddBoolToObject(context, "recoveryRequired", c.recoveryRequired);
    cJSON_AddNumberToObject(context, "usbPortStatus", c.portStatus);
    cJSON_AddBoolToObject(context, "usbPortStatusFresh", c.portStatusFresh);
    cJSON_AddNumberToObject(context, "failures", c.failures);
  }
  const cJSON* context = cJSON_GetObjectItemCaseSensitive(root, "context");
  if (cJSON_GetArraySize(root) != (record.contextValid ? 8 : 7) ||
      (record.contextValid && cJSON_GetArraySize(context) != 18)) {
    cJSON_Delete(root);
    return nullptr;
  }
  char* text = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  return text;
}

bool saveSettings(const LogContext& context) {
  static uint32_t retryAt = 0;
  uint32_t generation;
  Settings value;
  {
    Lock lock;
    generation = settingsGeneration.load();
    value.level = selectedLevel.load();
    value.enabled = recording.load() ? 1 : 0;
  }
  if (generation == savedSettingsGeneration.load()) return true;
  if (context.active || context.storageBusy || context.networkBusy || context.configPending) return false;
  if (retryAt && !l310::deadlineReached(millis(), retryAt)) return false;
  Preferences preferences;
  const bool opened = preferences.begin("l310-log", false);
  const bool okay = opened && preferences.putBytes("settings", &value, sizeof(value)) == sizeof(value);
  if (opened) preferences.end();
  if (okay) {
    savedSettingsGeneration.store(generation);
    Lock lock;
    settingsError[0] = '\0';
    retryAt = 0;
  } else {
    Lock lock;
    snprintf(settingsError, sizeof(settingsError), "Log settings save failed; retry pending");
    retryAt = millis() + 5000;
  }
  return okay;
}

void workerTask(void*) {
  char* batch = writeBatch;
  size_t used = 0;
  uint32_t records = 0;
  uint32_t lastFlush = millis();
  uint32_t retryAt = 0;
  uint32_t reportedDrops = 0;
  uint32_t lastHealth = millis();
  Record waiting;
  bool hasWaiting = false;
  auto commit = [&]() {
    if (!used) return true;
    LogContext context;
    state.logContext(context);
    if (context.storageBusy || context.networkBusy || context.configPending) return false;
    Lock lock;
    const auto result = store.append(files, batch, used);
    if (result == l310::LogAppend::ExportPinned) return false;
    if (result == l310::LogAppend::Stored) {
      storedRecords += records;
      storageError[0] = '\0';
    } else {
      dropped.fetch_add(records);
      snprintf(storageError, sizeof(storageError), "Log write failed; errno=%d", errno);
      retryAt = millis() + 5000;
    }
    used = records = 0;
    pendingBatch.store(0);
    lastFlush = millis();
    return result == l310::LogAppend::Stored;
  };
  for (;;) {
    const uint32_t requested = flushRequest.load();
    const bool forced = requested != flushDone.load();
    bool urgent = false;
    unsigned processed = 0;
    if (!retryAt || l310::deadlineReached(millis(), retryAt)) {
      retryAt = 0;
      while (processed < 72) {
        if (!hasWaiting) {
          Record normal, critical;
          const bool hasNormal = xQueuePeek(normalQueue, &normal, 0) == pdPASS;
          const bool hasCritical = xQueuePeek(criticalQueue, &critical, 0) == pdPASS;
          if (!hasNormal && !hasCritical) break;
          const bool takeCritical = hasCritical && (!hasNormal || critical.uptimeMs <= normal.uptimeMs);
          if (xQueueReceive(takeCritical ? criticalQueue : normalQueue, &waiting, 0) != pdPASS) continue;
          hasWaiting = true;
          pendingRecord.store(1);
        }
        Record& record = waiting;
        char* text = record.persist ? encode(record) : nullptr;
        const size_t length = text ? strlen(text) : 0;
        if (length && length + 1 <= l310::kLogBatchBytes && used + length + 1 > l310::kLogBatchBytes) {
          if (!commit()) { cJSON_free(text); break; }
        }
        // SDK callbacks cannot safely acquire State's mutex; publish their RAM view here.
        if (record.sdk) state.pushLog(record.entry);
        if (record.persist) {
          if (text && length + 1 <= l310::kLogBatchBytes) {
            memcpy(batch + used, text, length);
            used += length;
            batch[used++] = '\n';
            ++records;
            pendingBatch.store(records);
            urgent |= unsigned(l310::parseLogLevel(record.entry.level)) <= unsigned(l310::LogLevel::Warn);
          } else dropped.fetch_add(1);
        }
        cJSON_free(text);
        hasWaiting = false;
        pendingRecord.store(0);
        ++processed;
      }
      if (forced || urgent || used > l310::kLogBatchBytes - 1024 ||
          l310::elapsed(millis(), lastFlush, 2000)) commit();
      LogContext context;
      state.logContext(context);
      const bool configured = saveSettings(context);
      if (forced && !used && !hasWaiting && !retryAt && configured) flushDone.store(requested);
      const uint32_t losses = dropped.load();
      if (recording.load() && losses != reportedDrops && !used && store.ready()) {
        Record warning;
        warning.uptimeMs = esp_timer_get_time() / 1000ULL;
        warning.entry.ms = millis();
        snprintf(warning.entry.level, sizeof(warning.entry.level), "WARN");
        snprintf(warning.entry.text, sizeof(warning.entry.text),
                 "Rolling log dropped=%lu criticalDropped=%lu",
                 static_cast<unsigned long>(losses), static_cast<unsigned long>(criticalDropped.load()));
        char* text = encode(warning);
        if (text && strlen(text) + 1 <= l310::kLogBatchBytes) {
          used = strlen(text);
          memcpy(batch, text, used);
          batch[used++] = '\n';
          records = 1;
          pendingBatch.store(1);
          reportedDrops = losses;
        }
        cJSON_free(text);
      }
      if (selectedLevel.load() >= unsigned(l310::LogLevel::Debug) &&
          l310::elapsed(millis(), lastHealth, 5000)) {
        lastHealth = millis();
        logf("DEBUG", "Health heap=%u psram=%u wifi=%u rssi=%ld usb=%u active=%u queued=%lu",
             unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             context.stationConnected, static_cast<long>(context.rssi), context.printerConnected,
             context.active, static_cast<unsigned long>(context.queued));
      }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
}  // namespace

bool prepare() {
  mutex = xSemaphoreCreateMutex();
  normalQueue = xQueueCreate(64, sizeof(Record));
  criticalQueue = xQueueCreate(8, sizeof(Record));
  writeBatch = static_cast<char*>(heap_caps_malloc(l310::kLogBatchBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!writeBatch) writeBatch = static_cast<char*>(heap_caps_malloc(l310::kLogBatchBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  return mutex && normalQueue && criticalQueue && writeBatch;
}

bool begin(bool filesystemReady) {
  if (!mutex || !normalQueue || !criticalQueue || !writeBatch) return false;
  Preferences preferences;
  if (preferences.begin("l310-log", false)) {
    Settings value;
    if (preferences.isKey("settings") && preferences.getBytesLength("settings") == sizeof(value)) {
      preferences.getBytes("settings", &value, sizeof(value));
      if (value.schema == 1 && l310::validLogLevel(value.level) && value.enabled <= 1) {
        selectedLevel.store(value.level);
        recording.store(value.enabled != 0);
      }
    }
    bootId = preferences.getUInt("boot", 0) + 1;
    if (!bootId) bootId = 1;
    bootSaved = preferences.putUInt("boot", bootId) == sizeof(bootId);
    preferences.end();
  }
  if (!recording.load()) {
    Record unused;
    while (xQueueReceive(normalQueue, &unused, 0) == pdPASS) {}
    while (xQueueReceive(criticalQueue, &unused, 0) == pdPASS) {}
  }
  if (!filesystemReady || (::mkdir("/littlefs/l310-logs", 0700) != 0 && errno != EEXIST) ||
      !store.recover(files)) {
    snprintf(storageError, sizeof(storageError), "Rolling log storage unavailable; RAM logging continues");
  }
  if (xTaskCreatePinnedToCore(workerTask, "rolling_log", 8192, nullptr, 1, &worker, 1) != pdPASS) {
    snprintf(storageError, sizeof(storageError), "Rolling log worker allocation failed");
    return false;
  }
  previousPrint = esp_log_set_vprintf(sdkPrint);
  const auto sdkLevel = selectedLevel.load() <= unsigned(l310::LogLevel::Warn) ?
      static_cast<esp_log_level_t>(selectedLevel.load() + 1) : ESP_LOG_INFO;
  esp_log_level_set("*", sdkLevel);
  const esp_reset_reason_t reset = esp_reset_reason();
  // A boot boundary is retained even at ERROR-only verbosity, unless recording is disabled.
  Record boundary;
  boundary.uptimeMs = esp_timer_get_time() / 1000ULL;
  boundary.entry.ms = millis();
  boundary.persist = recording.load();
  snprintf(boundary.entry.level, sizeof(boundary.entry.level), "%s",
           reset == ESP_RST_BROWNOUT || reset == ESP_RST_PANIC ||
           reset == ESP_RST_TASK_WDT || reset == ESP_RST_INT_WDT ? "WARN" : "INFO");
  snprintf(boundary.entry.text, sizeof(boundary.entry.text),
           "Boot firmware=%s resetReason=%u boot=%lu",
           kFirmwareVersion, unsigned(reset), static_cast<unsigned long>(bootId));
  state.pushLog(boundary.entry);
  if (serialLogs) xQueueSend(serialLogs, &boundary.entry, 0);
  enqueue(boundary);
  flush(1500);
  return store.ready();
}

bool accepts(const char* levelText) {
  return unsigned(l310::parseLogLevel(levelText)) <= selectedLevel.load();
}
unsigned level() { return selectedLevel.load(); }

void capture(const LogEntry& entry) {
  if (!recording.load()) return;
  Record record;
  record.entry = entry;
  l310::trimLogUtf8(record.entry.text);
  record.uptimeMs = esp_timer_get_time() / 1000ULL;
  const auto severity = l310::parseLogLevel(entry.level);
  record.contextValid = unsigned(severity) <= unsigned(l310::LogLevel::Warn) ||
      severity == l310::LogLevel::Debug;
  if (record.contextValid) state.logContext(record.context);
  enqueue(record);
}

bool configure(unsigned value, bool enabled) {
  if (!worker || !l310::validLogLevel(value)) return false;
  {
    Lock lock;
    selectedLevel.store(value);
    recording.store(enabled);
    settingsGeneration.fetch_add(1);
  }
  const auto sdkLevel = value <= unsigned(l310::LogLevel::Warn) ?
      static_cast<esp_log_level_t>(value + 1) : ESP_LOG_INFO;
  esp_log_level_set("*", sdkLevel);
  logf("WARN", "Log configuration level=%s recording=%u; persistence pending",
       l310::logLevelName(static_cast<l310::LogLevel>(value)), enabled);
  return true;
}

bool flush(uint32_t timeoutMs) {
  if (!worker) return false;
  const uint32_t request = flushRequest.fetch_add(1) + 1;
  const uint32_t start = millis();
  while (!l310::elapsed(millis(), start, timeoutMs)) {
    if (flushDone.load() == request) return true;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return false;
}

cJSON* json() {
  cJSON* root = cJSON_CreateObject();
  if (!root) return nullptr;
  cJSON_AddBoolToObject(root, "enabled", recording.load());
  cJSON_AddNumberToObject(root, "level", selectedLevel.load());
  cJSON_AddStringToObject(root, "levelName",
      l310::logLevelName(static_cast<l310::LogLevel>(selectedLevel.load())));
  cJSON_AddNumberToObject(root, "capacityBytes", l310::kLogCapacityBytes);
  cJSON_AddNumberToObject(root, "segmentBytes", l310::kLogSegmentBytes);
  cJSON_AddNumberToObject(root, "boot", bootId);
  cJSON_AddBoolToObject(root, "bootIdSaved", bootSaved);
  cJSON_AddNumberToObject(root, "dropped", dropped.load());
  cJSON_AddNumberToObject(root, "criticalDropped", criticalDropped.load());
  cJSON_AddBoolToObject(root, "settingsPending", settingsGeneration.load() != savedSettingsGeneration.load());
  cJSON_AddNumberToObject(root, "pendingRecords", pendingBatch.load() + pendingRecord.load() +
      (normalQueue ? uxQueueMessagesWaiting(normalQueue) : 0) +
      (criticalQueue ? uxQueueMessagesWaiting(criticalQueue) : 0));
  cJSON_AddStringToObject(root, "exportFormat", "ndjson");
  if (mutex) {
    Lock lock;
    cJSON_AddBoolToObject(root, "ready", worker && store.ready());
    cJSON_AddBoolToObject(root, "exporting", store.exporting());
    cJSON_AddNumberToObject(root, "usedBytes", store.usedBytes());
    cJSON_AddNumberToObject(root, "segments", store.segmentCount());
    cJSON_AddNumberToObject(root, "repairedSegments", store.repairs());
    cJSON_AddNumberToObject(root, "storedRecords", static_cast<double>(storedRecords));
    cJSON_AddNumberToObject(root, "taskStackFree", worker ? uxTaskGetStackHighWaterMark(worker) : 0);
    cJSON_AddStringToObject(root, "error", storageError[0] ? storageError :
        settingsError[0] ? settingsError : bootSaved ? "" : "Boot identifier save failed");
  } else {
    cJSON_AddBoolToObject(root, "ready", false);
    cJSON_AddStringToObject(root, "error", "Log queue unavailable");
  }
  return root;
}

bool beginExport(l310::LogExport& plan) {
  if (!mutex) return false;
  flush(500);
  Lock lock;
  return store.beginExport(plan);
}
bool readExport(const l310::LogExport& plan, size_t index, size_t offset,
                void* data, size_t bytes) {
  Lock lock;
  return store.readExport(files, plan, index, offset, data, bytes);
}
void endExport() {
  if (!mutex) return;
  Lock lock;
  store.endExport();
}
}  // namespace persistent_log
}  // namespace app
#endif
