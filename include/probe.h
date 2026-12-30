#pragma once

#include <Arduino.h>
#include "cJSON.h"
#include "freertos/semphr.h"
#include "probe_core.h"

namespace app {
class Probe {
 public:
  bool begin();
  void tick();
  void device(const uint8_t* descriptor, const uint8_t* configuration, size_t length,
              uint8_t address, uint8_t speed, uint8_t activeConfiguration,
              const char* manufacturer, const char* product, const char* serial);
  void deviceId(const uint8_t* data, size_t length, const char* error);
  void portStatus(bool valid, uint8_t bits, const char* error);
  void disconnected();
  cJSON* json();
  void printReport();
#if APP_USB_DIAGNOSTIC
  static bool memorySelfTest();
#endif

 private:
  SemaphoreHandle_t mutex_ = nullptr;
  l310::ProbeRecord record_;
  bool hasReport_ = false;
  bool connected_ = false;
  bool seenThisBoot_ = false;
  bool storageReady_ = false;
  uint32_t generation_ = 0;
  uint32_t savedGeneration_ = 0;
  uint32_t sequence_ = 0;
  uint32_t lastChangeMs_ = 0;
  uint32_t lastAttemptMs_ = 0;
  uint8_t slot_ = 1;
  char error_[96] = {};
  void changed();
};
extern Probe probe;
}  // namespace app
