#include "maintenance.h"
#include "quiet_hours.h"
#include "photo_core.h"

#include <LittleFS.h>
#include <Preferences.h>
#include <new>
#include <string.h>
#include "esp_timer.h"

namespace app {
Maintenance maintenance;
namespace {
#if APP_PRODUCTION
constexpr char kActivityKey[] = "activity-utc";
#endif

const char* slotPath(uint32_t slot) {
  return slot == 0 ? "/maint-a.prn" : slot == 1 ? "/maint-b.prn" : "/maintenance.prn";
}

class Lock {
 public:
  explicit Lock(SemaphoreHandle_t mutex) : mutex_(mutex) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
  }
  ~Lock() { xSemaphoreGive(mutex_); }
 private:
  SemaphoreHandle_t mutex_;
};

void hexDigest(const uint8_t* digest, char* text) {
  for (size_t i = 0; i < 32; ++i) snprintf(text + 2 * i, 3, "%02x", digest[i]);
}

bool validRawFile(File& file) {
  if (!file || !file.size() || file.size() > kMaxMaintenanceFile) return false;
  uint8_t header[512] = {};
  const size_t count = file.read(header, sizeof(header));
  file.seek(0);
  // 只做格式防错，不宣称能从任意文件反推出完整的 Epson 私有协议。
  if (count >= 5 && memcmp(header, "%PDF-", 5) == 0) return false;
  if (count >= 4 && memcmp(header, "\x89PNG", 4) == 0) return false;
  if (count >= 2 && header[0] == 0xff && header[1] == 0xd8) return false;
  return memchr(header, 0x1b, count) != nullptr;
}

bool hashFile(File& file, uint8_t* digest) {
  mbedtls_sha256_context hash;
  mbedtls_sha256_init(&hash);
  bool okay = mbedtls_sha256_starts_ret(&hash, 0) == 0;
  uint8_t buffer[1024];
  file.seek(0);
  while (okay && file.available()) {
    const size_t count = file.read(buffer, sizeof(buffer));
    if (!count || mbedtls_sha256_update_ret(&hash, buffer, count) != 0) okay = false;
  }
  if (okay) okay = mbedtls_sha256_finish_ret(&hash, digest) == 0;
  mbedtls_sha256_free(&hash);
  file.seek(0);
  return okay;
}
}  // namespace

bool Maintenance::begin() {
  mutex_ = xSemaphoreCreateMutex();
  if (!mutex_) return false;
  Preferences preferences;
  if (!preferences.begin("l310-maint", false)) return false;
  StoredSettings settings;
  if (preferences.isKey("settings") && preferences.getBytesLength("settings") == sizeof(settings)) {
    preferences.getBytes("settings", &settings, sizeof(settings));
  }
  if (settings.version == 1 && settings.hours >= 1 && settings.hours <= 8760 &&
      settings.enabled <= 1) {
    status_.idleHours = settings.hours;
    status_.enabled = settings.enabled != 0;
  }
#if APP_PRODUCTION
  if (preferences.isKey(kActivityKey)) timer_.restore(preferences.getULong64(kActivityKey));
#endif
  const bool initialized = preferences.getBool("fs-ready", false);
  status_.filesystemReady = LittleFS.begin(false, "/littlefs", 5, "storage");
  // 只为第一次使用的空白分区格式化，不在已有文件系统损坏时自动清空模板。
  if (!status_.filesystemReady && !initialized && !kPhotoTest) {
    if (LittleFS.format()) {
      status_.filesystemReady = LittleFS.begin(false, "/littlefs", 5, "storage");
    }
  }
  if (status_.filesystemReady) preferences.putBool("fs-ready", true);
  if (preferences.isKey("template") && preferences.getBytesLength("template") == sizeof(metadata_)) {
    preferences.getBytes("template", &metadata_, sizeof(metadata_));
  }
  preferences.end();
  if (kPhotoTest) {
    status_.enabled = false;
    snprintf(status_.message, sizeof(status_.message), "Photo test firmware; maintenance disabled");
    return true;
  }
  if (kProbeOnly) {
    status_.enabled = false;
    snprintf(status_.message, sizeof(status_.message), "USB 探针模式，打印已关闭");
    return true;
  }
  if (!status_.filesystemReady) {
    snprintf(status_.message, sizeof(status_.message), "LittleFS 无法挂载，维护打印不可用");
    return true;  // 不影响普通 RAW 打印服务。
  }
  if (metadata_.version != 1 || metadata_.slot > 2) metadata_ = TemplateMeta{};
  snprintf(path_, sizeof(path_), "%s", slotPath(metadata_.slot));
  File file = LittleFS.open(path_, FILE_READ);
  uint8_t digest[32] = {};
  if (validRawFile(file) && hashFile(file, digest) &&
      (!metadata_.size || (metadata_.size == file.size() &&
                           memcmp(metadata_.digest, digest, sizeof(digest)) == 0))) {
    status_.templateReady = true;
    status_.templateBytes = file.size();
    hexDigest(digest, status_.sha256);
    snprintf(status_.message, sizeof(status_.message), "维护模板就绪");
  } else if (file) {
    snprintf(status_.message, sizeof(status_.message), "维护模板校验失败，请重新上传");
  }
  file.close();
  return true;
}

void Maintenance::snapshot(MaintenanceStatus& status) {
  Lock lock(mutex_);
  status = status_;
}

bool Maintenance::configure(bool enabled, uint32_t hours) {
  if (kPhotoTest) return false;
  if (hours < 1 || hours > 8760 || !state.beginStorage()) return false;
  StoredSettings settings;
  settings.hours = hours;
  settings.enabled = enabled ? 1 : 0;
  Preferences preferences;
  const bool opened = preferences.begin("l310-maint", false);
  const bool saved = opened &&
      preferences.putBytes("settings", &settings, sizeof(settings)) == sizeof(settings);
  if (opened) preferences.end();
  if (saved) {
    Lock lock(mutex_);
    status_.enabled = enabled;
    status_.idleHours = hours;
  }
  state.endStorage();
  logf(saved ? "INFO" : "ERROR", "Maintenance enabled=%u idleHours=%lu saved=%u",
       enabled, static_cast<unsigned long>(hours), saved);
  return saved;
}

bool Maintenance::tryStart(bool manual, char* error, size_t capacity, uint64_t expectedActivityMs) {
  if (kPhotoTest) {
    snprintf(error, capacity, "Photo test firmware; maintenance disabled");
    return false;
  }
  MaintenanceStatus current;
  snapshot(current);
  if (!current.templateReady || !current.filesystemReady || current.uploading) {
    snprintf(error, capacity, "%s", current.message);
    return false;
  }
  // 本文件在维护任务上下文之外也会被 Web 请求调用，不能共享 workerView_。
  auto* view = new (std::nothrow) Snapshot;
  if (!view) {
    snprintf(error, capacity, "内存不足");
    return false;
  }
  state.snapshot(*view);
  bool okay = true;
  const bool knownL310 = l310::isPhotoTestL310(view->printer.vid, view->printer.pid,
      view->printer.model, view->printer.interface);
  if (!view->printer.ready || view->printer.fault) {
    snprintf(error, capacity, "等待 USB 打印机恢复");
    okay = false;
  } else if (!knownL310) {
    snprintf(error, capacity, "尚未确认 USB 设备为 L310，维护打印等待设备 ID");
    okay = false;
  } else if (view->active || !view->tcpClosed || view->recoveryRequired ||
             view->configPending || view->rebootPending || view->storageBusy || view->networkBusy) {
    snprintf(error, capacity, "任务忙或需要先解除转发暂停");
    okay = false;
  } else {
    const bool fresh = view->printer.statusValid &&
        l310::elapsed(millis(), view->printer.statusMs, kStatusFreshMs) == false;
    const auto port = l310::decodePortStatus(view->printer.portBits);
    if (fresh && (port.paperEmpty || !port.noError || !port.selected)) {
      snprintf(error, capacity, "打印机缺纸、未就绪或报告错误");
      okay = false;
    } else if (!manual && !fresh) {
      snprintf(error, capacity, "自动维护等待有效的 USB 打印机状态");
      okay = false;
    }
  }
  delete view;
  if (!okay) return false;
  uint32_t id = 0;
  if (!state.startJob(manual ? "手动维护" : "闲置维护", id, JobSource::Maintenance,
                      expectedActivityMs)) {
    snprintf(error, capacity, "另一个任务已占用打印机");
    return false;
  }
  {
    Lock lock(mutex_);
    snprintf(status_.message, sizeof(status_.message), "四色维护任务 #%lu",
             static_cast<unsigned long>(id));
  }
  logf("INFO", "Maintenance job #%lu started (%s); 10x10mm CMYK pattern",
       static_cast<unsigned long>(id), manual ? "manual" : "idle timer");
  return true;
}

bool Maintenance::printNow(char* error, size_t capacity) {
  return tryStart(true, error, capacity);
}

bool Maintenance::beginUpload(File& file, size_t size, char* error, size_t capacity) {
  if (kPhotoTest) {
    snprintf(error, capacity, "Photo test firmware; maintenance disabled");
    return false;
  }
  MaintenanceStatus current;
  snapshot(current);
  if (!current.filesystemReady || current.uploading || !size ||
      size > kMaxMaintenanceFile || !state.beginStorage()) {
    snprintf(error, capacity, "模板上传不可用、任务忙或文件超过 2 MiB");
    return false;
  }
  {
    Lock lock(mutex_);
    status_.uploading = true;
    uploadSlot_ = metadata_.slot == 0 ? 1 : 0;
    uploadExpected_ = size;
    uploadReceived_ = 0;
  }
  LittleFS.remove("/maintenance.tmp");
  file = LittleFS.open("/maintenance.tmp", FILE_WRITE);
  if (!file) {
    {
      Lock lock(mutex_);
      status_.uploading = false;
    }
    state.endStorage();
    snprintf(error, capacity, "无法创建维护模板文件");
    return false;
  }
  mbedtls_sha256_init(&uploadHash_);
  uploadHashOkay_ = mbedtls_sha256_starts_ret(&uploadHash_, 0) == 0;
  return true;
}

void Maintenance::hashUpload(const uint8_t* data, size_t size) {
  uploadReceived_ += size;
  if (mbedtls_sha256_update_ret(&uploadHash_, data, size) != 0) uploadHashOkay_ = false;
}

bool Maintenance::finishUpload(File& file, bool complete, char* error, size_t capacity) {
  file.flush();
  file.close();
  uint8_t digest[32] = {};
  bool okay = complete && uploadHashOkay_ && uploadReceived_ == uploadExpected_ &&
              mbedtls_sha256_finish_ret(&uploadHash_, digest) == 0;
  mbedtls_sha256_free(&uploadHash_);
  File check = LittleFS.open("/maintenance.tmp", FILE_READ);
  okay = okay && validRawFile(check) && check.size() == uploadExpected_;
  check.close();
  TemplateMeta newMetadata;
  newMetadata.slot = uploadSlot_;
  newMetadata.size = uploadExpected_;
  memcpy(newMetadata.digest, digest, sizeof(digest));
  if (okay) {
    // 双槽切换：旧活动文件保留；只有新文件落盘后才原子更新 NVS 指针。
    LittleFS.remove(slotPath(uploadSlot_));
    okay = LittleFS.rename("/maintenance.tmp", slotPath(uploadSlot_));
    Preferences preferences;
    const bool opened = okay && preferences.begin("l310-maint", false);
    okay = opened &&
        preferences.putBytes("template", &newMetadata, sizeof(newMetadata)) == sizeof(newMetadata);
    if (opened) preferences.end();
  }
  {
    Lock lock(mutex_);
    status_.uploading = false;
    if (okay) {
      metadata_ = newMetadata;
      snprintf(path_, sizeof(path_), "%s", slotPath(metadata_.slot));
      status_.templateReady = true;
      status_.templateBytes = uploadExpected_;
      hexDigest(digest, status_.sha256);
      snprintf(status_.message, sizeof(status_.message), "维护模板就绪");
    }
  }
  if (!okay) {
    LittleFS.remove("/maintenance.tmp");
    snprintf(error, capacity, "模板保存失败；只接受 L310 驱动生成的 RAW .prn 文件");
  }
  state.endStorage();
  logf(okay ? "INFO" : "ERROR", "Maintenance template upload bytes=%u result=%u",
       static_cast<unsigned>(uploadExpected_), okay);
  return okay;
}

void Maintenance::taskEntry(void* argument) {
  static_cast<Maintenance*>(argument)->run();
}

#if APP_PRODUCTION
void Maintenance::updateTimer() {
  uint64_t uptime = 0;
  uint64_t utc = quiet_hours::trustedUtcMs(uptime);
  if (!workerView_.active && uptime >= retryTimerWriteMs_ &&
      timer_.pendingRecord(utc, uptime, workerView_.lastActivityMs) && state.beginStorage()) {
    // A job may have completed before we acquired storage. Sample again while
    // new jobs are excluded so the stored timestamp reflects its last activity.
    state.snapshot(workerView_);
    utc = quiet_hours::trustedUtcMs(uptime);
    const uint64_t activity = workerView_.lastActivityMs;
    const uint64_t record = timer_.pendingRecord(utc, uptime, activity);
    if (record) {
      Preferences preferences;
      const bool opened = preferences.begin("l310-maint", false);
      const bool saved = opened && preferences.putULong64(kActivityKey, record) == sizeof(record);
      if (opened) preferences.end();
      if (saved) {
        timer_.committed(record, activity);
        retryTimerWriteMs_ = 0;
      } else {
        retryTimerWriteMs_ = uptime + 30000;
        logf("WARN", "Could not save maintenance timer; will retry");
      }
    }
    state.endStorage();
  }
  const auto timing = timer_.view(utc, workerView_.lastActivityMs, workerView_.active);
  Lock lock(mutex_);
  status_.timer = timing;
}
#endif

bool Maintenance::startTask() {
  return xTaskCreatePinnedToCore(taskEntry, "maintenance", 8192, this, 1,
                                nullptr, 1) == pdPASS;
}

void Maintenance::run() {
  File file;
  uint32_t fileJobId = 0;
  uint32_t trackedJobId = 0;
  uint32_t lastCheck = millis() - 1000;
  uint64_t observedIdleActivityMs = 0;
  uint8_t buffer[kUsbChunk];
  for (;;) {
    state.snapshot(workerView_);
    if (workerView_.active && workerView_.job.source == JobSource::Maintenance) {
      trackedJobId = workerView_.job.id;
      if (workerView_.abortRequested) {
        file.close();
        fileJobId = 0;
      } else if (!workerView_.inputClosed) {
        if (fileJobId != workerView_.job.id) {
          file.close();
          char filename[sizeof(path_)];
          {
            Lock lock(mutex_);
            snprintf(filename, sizeof(filename), "%s", path_);
          }
          file = LittleFS.open(filename, FILE_READ);
          fileJobId = workerView_.job.id;
          if (!file || !file.size()) {
            state.abortJob("维护模板无法打开");
            Lock lock(mutex_);
            status_.templateReady = false;
            snprintf(status_.message, sizeof(status_.message), "维护模板打不开，请重新上传");
          }
        }
        if (file) {
          size_t size = state.inputSpace();
          if (size > sizeof(buffer)) size = sizeof(buffer);
          if (size) {
            const size_t count = file.read(buffer, size);
            if (count) {
              if (!state.appendInput(fileJobId, buffer, count)) {
                state.abortJob("维护数据缓冲区状态变化");
              }
            } else if (file.position() == file.size()) {
              state.inputEof(fileJobId);
              file.close();
            } else {
              state.abortJob("维护模板读取失败");
              file.close();
              Lock lock(mutex_);
              status_.templateReady = false;
              snprintf(status_.message, sizeof(status_.message), "维护模板读取失败，请重新上传");
            }
          }
        }
      }
    } else {
      file.close();
      fileJobId = 0;
      const Job* completed = nullptr;
      if (trackedJobId && workerView_.job.id == trackedJobId && !workerView_.active) {
        completed = &workerView_.job;
      } else if (trackedJobId) {
        for (size_t i = 0; i < workerView_.historyCount; ++i) {
          if (workerView_.history[i].id == trackedJobId) completed = &workerView_.history[i];
        }
      }
      if (completed) {
        Lock lock(mutex_);
        if (status_.templateReady) {
          snprintf(status_.message, sizeof(status_.message), "%s",
                   completed->phase == JobPhase::Forwarded
                       ? "上次维护数据已送达；纸面完成未知"
                       : completed->reason);
        }
        trackedJobId = 0;
      }
      if (l310::elapsed(millis(), lastCheck, 1000) ||
          (!workerView_.active && workerView_.lastActivityMs != observedIdleActivityMs)) {
        lastCheck = millis();
#if APP_PRODUCTION
        updateTimer();
#endif
        if (!workerView_.active) observedIdleActivityMs = workerView_.lastActivityMs;
        MaintenanceStatus current;
        snapshot(current);
#if APP_PRODUCTION
        const bool due = current.timer.clock == l310::MaintenanceClock::Ready &&
            l310::maintenanceDue(current.timer.idleMs, 0, current.idleHours,
                                 current.enabled, workerView_.active);
#else
        const bool due = l310::maintenanceDue(esp_timer_get_time() / 1000ULL,
            workerView_.lastActivityMs, current.idleHours, current.enabled, workerView_.active);
#endif
        if (due) {
          char error[128] = {};
          if (!tryStart(false, error, sizeof(error), observedIdleActivityMs)) {
            Lock lock(mutex_);
            snprintf(status_.message, sizeof(status_.message), "%s", error);
          }
        }
      }
    }
    vTaskDelay(1);
  }
}
}  // namespace app
