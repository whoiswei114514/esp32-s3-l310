#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace app {
#ifndef APP_PROBE_ONLY
#define APP_PROBE_ONLY 0
#endif
#ifndef APP_USB_DIAGNOSTIC
#define APP_USB_DIAGNOSTIC 0
#endif
#ifndef APP_PHOTO_TEST
#define APP_PHOTO_TEST 0
#endif
#ifndef APP_PRODUCTION
#define APP_PRODUCTION 0
#endif
constexpr bool kProbeOnly = APP_PROBE_ONLY != 0;
constexpr bool kUsbDiagnostic = APP_USB_DIAGNOSTIC != 0;
constexpr bool kPhotoTest = APP_PHOTO_TEST != 0;
constexpr bool kProduction = APP_PRODUCTION != 0;
static_assert(!kUsbDiagnostic || kProbeOnly, "USB diagnostics must not enable printing");
static_assert(!kPhotoTest || !kProbeOnly, "Photo test requires the printing transport");
static_assert(!kProduction || (!kPhotoTest && !kProbeOnly), "Production cannot run a test environment");
constexpr const char* kFirmwareVersion = kPhotoTest ? "0.5.0-autoprint-360" :
    kUsbDiagnostic ? "0.4.2-usbdiag" :
    kProbeOnly ? "0.3.3-probe" : kProduction ? "0.10.0-l310-escp2" : "0.3.0-password";
constexpr uint16_t kRawPort = kPhotoTest ? 19100 : 9100;
constexpr uint16_t kWebPort = 18080;
constexpr uint16_t kHttpControlPort = 18081;
constexpr uint16_t kIppPort = 18631;
constexpr size_t kUsbChunk = 4096;
constexpr uint32_t kUsbClientStackBytes = 12 * 1024;
constexpr size_t kReplyChunk = 512;
constexpr size_t kPsramQueue = 128 * 1024;
constexpr size_t kInternalQueue = 32 * 1024;
constexpr size_t kReplyQueue = 8 * 1024;
constexpr size_t kDeviceIdRequest = kProbeOnly ? 1024 : 256;
constexpr uint32_t kOutWatchdogMs = 120000;
constexpr uint32_t kControlWatchdogMs = 3000;
constexpr uint32_t kTcpIdleMs = 10 * 60 * 1000;
constexpr uint64_t kRecoveryIdleMs = 15ULL * 60 * 1000;
constexpr uint32_t kStatusPeriodMs = 2000;
constexpr uint32_t kStatusFreshMs = 10000;
constexpr size_t kHistoryCount = 8;
constexpr size_t kLogCount = 20;
constexpr uint8_t kMaxStations = 4;
constexpr size_t kMaxMaintenanceFile = 1536 * 1024;
constexpr uint32_t kDefaultIdleHours = 72;
constexpr char kDefaultApPassword[] = "12345678";

inline bool validApPassword(const char* password) {
  if (!password) return false;
  const size_t length = strnlen(password, 64);
  if (length < 8 || length > 63) return false;
  for (size_t i = 0; i < length; ++i) {
    if (static_cast<unsigned char>(password[i]) < 32 ||
        static_cast<unsigned char>(password[i]) > 126) return false;
  }
  return true;
}

// Type-C 双口板的 RGB 接线存在不同版本；无灯时可改为 -1。
#ifndef APP_RGB_LED_PIN
#define APP_RGB_LED_PIN 48
#endif

struct ApSettings {
  char ssid[33] = {};
  char password[64] = "12345678";
  uint8_t channel = 1;
};

// Migrate the original open-AP record without losing its SSID/channel.
struct LegacyApSettings {
  char ssid[33] = {};
  uint8_t channel = 1;
};

struct StationSettings {
  uint32_t schema = 1;
  char ssid[33] = {};
  char password[65] = {};
  bool enabled = false;
  bool open = false;
};

enum class StationPhase : uint8_t { Disabled, Connecting, Connected, Retry };

struct StationStatus {
  StationPhase phase = StationPhase::Disabled;
  bool configured = false;
  bool enabled = false;
  bool hasPassword = false;
  bool connected = false;
  bool open = false;
  int32_t rssi = 0;
  uint32_t disconnectReason = 0;
  uint32_t retryMs = 0;
  char ssid[33] = {};
  char ip[16] = {};
  char gateway[16] = {};
  char message[128] = {};
};

inline bool validStationSettings(const StationSettings& value) {
  if (value.schema != 1) return false;
  if (!value.enabled) return true;
  const size_t length = strnlen(value.ssid, sizeof(value.ssid));
  if (!length || length > 32) return false;
  for (size_t i = 0; i < length; ++i) {
    const auto character = static_cast<unsigned char>(value.ssid[i]);
    if (character < 32 || character == 127) return false;
  }
  const size_t passwordLength = strnlen(value.password, sizeof(value.password));
  if (value.open) return passwordLength == 0;
  if (passwordLength == 64) {
    for (size_t i = 0; i < passwordLength; ++i) {
      const char c = value.password[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
        return false;
      }
    }
    return true;
  }
  return validApPassword(value.password);
}
}  // namespace app
