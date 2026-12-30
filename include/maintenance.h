#pragma once

#include <Arduino.h>
#include <FS.h>
#include "freertos/semphr.h"
#include "config.h"
#include "maintenance_timer.h"
#include "state.h"
#include "mbedtls/sha256.h"

namespace app {
struct MaintenanceStatus {
  bool enabled = true;
  bool filesystemReady = false;
  bool templateReady = false;
  bool uploading = false;
  uint32_t idleHours = kDefaultIdleHours;
#if APP_PRODUCTION
  l310::MaintenanceTime timer;
#endif
  size_t templateBytes = 0;
  char sha256[65] = {};
  char message[128] = "未安装 L310 驱动打印模板";
};

class Maintenance {
 public:
  bool begin();
  bool startTask();
  void snapshot(MaintenanceStatus& status);
  bool configure(bool enabled, uint32_t hours);
  bool printNow(char* error, size_t capacity);
  bool beginUpload(File& file, size_t size, char* error, size_t capacity);
  void hashUpload(const uint8_t* data, size_t size);
  bool finishUpload(File& file, bool complete, char* error, size_t capacity);

 private:
  struct StoredSettings {
    uint32_t version = 1;
    uint32_t hours = kDefaultIdleHours;
    uint32_t enabled = 1;
  };
  struct TemplateMeta {
    uint32_t version = 1;
    uint32_t slot = 2;
    uint32_t size = 0;
    uint8_t digest[32] = {};
  };
  SemaphoreHandle_t mutex_ = nullptr;
  MaintenanceStatus status_;
#if APP_PRODUCTION
  l310::MaintenanceTimer timer_;
  uint64_t retryTimerWriteMs_ = 0;
  void updateTimer();
#endif
  TemplateMeta metadata_;
  uint32_t uploadSlot_ = 0;
  size_t uploadExpected_ = 0;
  size_t uploadReceived_ = 0;
  bool uploadHashOkay_ = false;
  mbedtls_sha256_context uploadHash_;
  Snapshot workerView_;
  char path_[32] = "/maintenance.prn";
  static void taskEntry(void* argument);
  void run();
  bool tryStart(bool manual, char* error, size_t capacity, uint64_t expectedActivityMs = UINT64_MAX);
};
extern Maintenance maintenance;
}  // namespace app
