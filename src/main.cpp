#include <Arduino.h>
#include "esp32-hal-rgb-led.h"
#include "services.h"
#include "maintenance.h"
#include "state.h"
#include "probe.h"
#include "runtime_diagnostics.h"
#include "persistent_log.h"
#include "photo_test.h"
#if APP_PRODUCTION
#include "network.h"
#include "raster_print.h"
#include "quiet_hours.h"
#endif
#if !APP_PHOTO_TEST
#include <WiFi.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <atomic>
#include "esp_wifi.h"
#endif
#if APP_PHOTO_TEST
#include "photo_asset.h"
#include "photo_core.h"
#endif

namespace {
app::Snapshot loopView;
bool initialized = false;
#if !APP_PHOTO_TEST
app::ApSettings settings;
app::ApSettings queuedSettings;
std::atomic<bool> apStarted{false};
bool pendingApply = false;
uint32_t applyDeadline = 0;
#if !APP_PRODUCTION
bool apReady = false;
uint32_t lastNetworkCheck = 0;
uint32_t lastApAttempt = 0;
#endif
uint32_t buttonStartedMs = 0;
bool buttonUsed = false;
#endif
uint32_t rebootDeadline = 0;
uint32_t lastLedMs = 0;
char serialCommand[32] = {};
size_t serialCommandLength = 0;
#if APP_PHOTO_TEST
File serialPhotoFile;
bool serialPhotoActive = false;
uint8_t serialPhotoFrame[4106];
size_t serialPhotoFrameUsed = 0;
size_t serialPhotoFrameNeeded = 10;
uint32_t serialPhotoReceived = 0;
uint32_t serialPhotoLastData = 0;

void endPhotoSerial(bool complete, const char* reason) {
  char error[160] = {};
  const bool saved = app::photo_test::finishUpload(serialPhotoFile, complete, error, sizeof(error));
  Serial.printf("L310_ASSET_%s %s\r\n", saved ? "DONE" : "ERROR",
                saved ? app::photo_asset::compressedSha256 : reason ? reason : error);
  Serial.flush();
  Serial.updateBaudRate(115200);
  serialPhotoActive = false;
}

void beginPhotoSerial() {
  char error[160] = {};
  if (!app::photo_test::beginUpload(serialPhotoFile, app::photo_asset::compressedBytes,
                                  error, sizeof(error))) {
    Serial.printf("L310_ASSET_ERROR %s\r\n", error);
    return;
  }
  serialPhotoReceived = 0;
  serialPhotoFrameUsed = 0;
  serialPhotoFrameNeeded = 10;
  serialPhotoLastData = millis();
  serialPhotoActive = true;
  Serial.printf("L310_ASSET_READY %lu 4096 460800\r\n",
                static_cast<unsigned long>(app::photo_asset::compressedBytes));
  Serial.flush();
  Serial.updateBaudRate(460800);
}

void tickPhotoSerial() {
  if (l310::elapsed(millis(), serialPhotoLastData, 15000)) {
    endPhotoSerial(false, "UART upload timeout; no photo installed");
    return;
  }
  size_t available = Serial.available();
  size_t needed = serialPhotoFrameNeeded - serialPhotoFrameUsed;
  if (available > needed) available = needed;
  if (available > 512) available = 512;
  if (available) {
    const size_t count = Serial.readBytes(serialPhotoFrame + serialPhotoFrameUsed, available);
    serialPhotoFrameUsed += count;
    serialPhotoLastData = millis();
  }
  if (serialPhotoFrameUsed != serialPhotoFrameNeeded) return;
  uint32_t offset, checksum;
  uint16_t length;
  memcpy(&offset, serialPhotoFrame, 4);
  memcpy(&length, serialPhotoFrame + 4, 2);
  memcpy(&checksum, serialPhotoFrame + 6, 4);
  if (!l310::validPhotoFrame(offset, length, serialPhotoReceived, app::photo_asset::compressedBytes)) {
    endPhotoSerial(false, "Invalid UART frame bounds");
    return;
  }
  if (serialPhotoFrameNeeded == 10) {
    serialPhotoFrameNeeded += length;
    return;
  }
  const uint8_t* bytes = serialPhotoFrame + 10;
  if (l310::probeCrc32(bytes, length) != checksum ||
      serialPhotoFile.write(bytes, length) != length) {
    endPhotoSerial(false, "UART CRC or filesystem write failed");
    return;
  }
  app::photo_test::hashUpload(bytes, length);
  serialPhotoReceived += length;
  Serial.printf("L310_ASSET_ACK %lu\r\n", static_cast<unsigned long>(serialPhotoReceived));
  serialPhotoFrameUsed = 0;
  serialPhotoFrameNeeded = 10;
  if (serialPhotoReceived == app::photo_asset::compressedBytes) endPhotoSerial(true, nullptr);
}
#endif

#if !APP_PHOTO_TEST
app::ApSettings defaultSettings() {
  app::ApSettings result;
  snprintf(result.ssid, sizeof(result.ssid), "L310-v2");
  result.channel = 1;
  return result;
}

bool saveSettings(const app::ApSettings& value) {
  Preferences preferences;
  if (!preferences.begin("l310-ap", false)) return false;
  const bool saved = preferences.putBytes("settings", &value, sizeof(value)) == sizeof(value);
  preferences.end();
  return saved;
}

void loadSettings() {
  settings = defaultSettings();
  Preferences preferences;
  if (preferences.begin("l310-ap", false)) {
    const size_t storedSize = preferences.isKey("settings")
        ? preferences.getBytesLength("settings") : 0;
    if (storedSize == sizeof(settings)) {
      preferences.getBytes("settings", &settings, sizeof(settings));
      settings.ssid[32] = '\0';
      settings.password[63] = '\0';
      if (!settings.ssid[0] || settings.channel < 1 || settings.channel > 11 ||
          !app::validApPassword(settings.password)) {
        settings = defaultSettings();
      } else if (strncmp(settings.ssid, "L310-Direct-", 12) == 0) {
        snprintf(settings.ssid, sizeof(settings.ssid), "L310-v2");
        preferences.putBytes("settings", &settings, sizeof(settings));
      }
    } else if (storedSize == sizeof(app::LegacyApSettings)) {
      app::LegacyApSettings legacy;
      preferences.getBytes("settings", &legacy, sizeof(legacy));
      legacy.ssid[32] = '\0';
      if (legacy.ssid[0] && legacy.channel >= 1 && legacy.channel <= 11) {
        snprintf(settings.ssid, sizeof(settings.ssid), "%s", legacy.ssid);
        settings.channel = legacy.channel;
      }
    }
    if (storedSize != sizeof(settings)) {
      preferences.putBytes("settings", &settings, sizeof(settings));
    }
    preferences.end();
  }
}

bool startAccessPoint() {
#if APP_PRODUCTION
  return app::network::applyAccessPoint(settings);
#else
  lastApAttempt = millis();
  WiFi.mode(WIFI_OFF);
  WiFi.mode(WIFI_AP);
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  const IPAddress ip(192, 168, 4, 1);
  const IPAddress mask(255, 255, 255, 0);
  const IPAddress leaseStart(192, 168, 4, 2);
  const bool configured = WiFi.softAPConfig(ip, ip, mask, leaseStart);
  const bool started = configured &&
      WiFi.softAP(settings.ssid, settings.password, settings.channel, 0, app::kMaxStations);
  apReady = started;
  app::state.setNetwork(settings, started, 0);
  app::logf(started ? "INFO" : "ERROR", "WPA2 SoftAP SSID=%s channel=%u IP=192.168.4.1 result=%u",
            settings.ssid, settings.channel, started);
  return started;
#endif
}
#endif

void updateLed(uint32_t now) {
#if APP_RGB_LED_PIN >= 0
  if (!l310::elapsed(now, lastLedMs, 400)) return;
  lastLedMs = now;
  uint8_t red = 0, green = 0, blue = 0;
  const bool pulse = ((now / 400) & 1) != 0;
  if ((!app::kPhotoTest && !loopView.networkReady()) ||
      loopView.printer.fault || loopView.recoveryRequired) {
    red = pulse ? 16 : 2;
  } else if (!loopView.printer.ready) {
    red = 12; green = 6;
  } else if (loopView.active) {
    green = pulse ? 12 : 2; blue = pulse ? 12 : 2;
  } else if (!app::kPhotoTest && !loopView.stations && !loopView.station.connected) {
    blue = 8;
  } else {
    green = 10;
  }
  neopixelWrite(APP_RGB_LED_PIN, red, green, blue);
#else
  (void)now;
#endif
}
}  // namespace

void setup() {
  // Serial 为 UART0，GPIO43/44 通过 CH343P 接到 COM8，不使用原生 USB CDC。
  Serial.setTxBufferSize(1024);
#if APP_PHOTO_TEST
  Serial.setRxBufferSize(8192);
#endif
  Serial.begin(115200, SERIAL_8N1, 44, 43);
  pinMode(0, INPUT_PULLUP);
  Serial.printf("\r\nL310 %s / ESP32-S3 N16R8 / UART0 / %s\r\n",
                app::kProbeOnly ? "USB PROBE (NO PRINT DATA)" :
                app::kPhotoTest ? "STANDALONE USB AUTOPRINT" :
                app::kProduction ? "NETWORK PRINT" : "RAW bridge",
                app::kFirmwareVersion);
  if (!app::state.begin()) {
    Serial.println("FATAL: state buffer allocation failed");
    return;
  }
  initialized = true;
  app::logf("INFO", "Flash=%u PSRAM=%u UART=COM8 native USB reserved for Host",
            ESP.getFlashChipSize(), ESP.getPsramSize());
#if !APP_PHOTO_TEST
  loadSettings();
#endif
  // 初次 LittleFS 格式化可能耗时，放在 USB 启动前，不影响在途打印数据。
  if (!app::maintenance.begin()) {
    Serial.println("FATAL: maintenance service initialization failed");
    initialized = false;
    return;
  }
#if APP_PRODUCTION
  // Preserve interrupted-output safety across OTA and software resets.
  Preferences safety;
  bool recovery = true;
  if (safety.begin("l310-safety", true)) {
    recovery = safety.getBool("recovery", true);
    safety.end();
  }
  if (recovery) app::state.restoreRecovery();
  if (!app::quiet_hours::begin()) app::logf("ERROR", "Time service unavailable; schedule inactive");
  app::MaintenanceStatus logFilesystem;
  app::maintenance.snapshot(logFilesystem);
  if (!app::persistent_log::begin(logFilesystem.filesystemReady)) {
    app::logf("WARN", "Persistent logging unavailable; printing services remain enabled");
  }
#endif
  if (!app::probe.begin()) {
    Serial.println("FATAL: probe initialization failed");
    initialized = false;
    return;
  }
  if (!app::runtime_diag::begin()) {
    Serial.println("FATAL: diagnostic journal initialization failed; USB remains disabled");
    initialized = false;
    return;
  }
#if !APP_PHOTO_TEST
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t information) {
    if (event == ARDUINO_EVENT_WIFI_AP_START) {
      apStarted.store(true);
      app::runtime_diag::wifiEvent(0);
    } else if (event == ARDUINO_EVENT_WIFI_AP_STOP) {
      apStarted.store(false);
      app::runtime_diag::wifiEvent(1);
      app::logf("WARN", "SoftAP stopped");
    } else if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
      app::runtime_diag::wifiEvent(2, information.wifi_ap_staconnected.mac,
                                  information.wifi_ap_staconnected.aid);
      app::logf("INFO", "WiFi client associated with WPA2 SoftAP");
    } else if (event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) {
      app::runtime_diag::wifiEvent(3, information.wifi_ap_stadisconnected.mac,
                                  information.wifi_ap_stadisconnected.aid);
      app::logf("INFO", "WiFi client disconnected from SoftAP");
    } else if (event == ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED) {
      app::runtime_diag::wifiEvent(4);
      const IPAddress ip(information.wifi_ap_staipassigned.ip.addr);
      app::logf("INFO", "DHCP assigned client IP=%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    }
  });
#if APP_PRODUCTION
  if (!app::network::begin(settings)) app::logf("ERROR", "AP+STA initialization failed");
#else
  startAccessPoint();
#endif
#endif
  if (!app::kUsbDiagnostic && !app::startUsbPrinter()) {
    app::logf("ERROR", "USB service failed to start");
  }
#if APP_PHOTO_TEST
  app::logf("INFO", "Standalone test: WiFi, DHCP, RAW, WebUI and mDNS disabled");
  if (!app::photo_test::begin()) app::logf("ERROR", "Photo test service failed to start");
#else
  if (!app::kProbeOnly && !app::startRawServer()) app::logf("ERROR", "RAW task creation failed");
#if APP_PRODUCTION
  if (!app::raster_print::begin()) app::logf("ERROR", "IPP print service failed to start");
#endif
  if (!app::startWebServer()) app::logf("ERROR", "WebUI failed to start");
  if (!app::kProbeOnly && !app::maintenance.startTask()) {
    app::logf("ERROR", "Maintenance task creation failed");
  }
  if (app::kProbeOnly) {
    char hostname[32];
    snprintf(hostname, sizeof(hostname), "l310-probe-%04x",
             static_cast<unsigned>((ESP.getEfuseMac() >> 32) & 0xffff));
    if (!app::kUsbDiagnostic && MDNS.begin(hostname)) {
      MDNS.addService("http", "tcp", app::kWebPort);
      MDNS.addServiceTxt("http", "tcp", "path", "/");
    }
    app::logf("INFO", "PROBE: automatic flash capture; UART command=report; all print paths disabled");
    if (app::kUsbDiagnostic) {
      app::logf("INFO", "USB DIAG: off 0-30s, enumerate 30s, yield 60s, class reads 90s; UART=trace");
      if (!app::runtime_diag::startTask()) {
        app::logf("ERROR", "Diagnostic task failed; USB remains disabled");
      }
    } else {
      app::probe.printReport();
      app::printDiagnostics();
    }
  }
#endif
}

void loop() {
  if (!initialized) {
    vTaskDelay(1);
    return;
  }
  const uint32_t now = millis();
  app::runtime_diag::loopHeartbeat();
  if (app::runtime_diag::takeUsbStartRequest() && !app::startUsbPrinter()) {
    app::logf("ERROR", "Diagnostic USB service failed to start");
  }
  // 日志串口只在主循环输出，USB 回调不会被慢串口拖住。
  app::LogEntry entry;
#if APP_PHOTO_TEST
  if (!serialPhotoActive)
#endif
  for (unsigned i = 0; i < 2 && xQueueReceive(app::serialLogs, &entry, 0) == pdTRUE; ++i) {
    Serial.printf("[%10lu] %-5s %s\r\n", static_cast<unsigned long>(entry.ms), entry.level, entry.text);
  }
  if (app::state.tickRecovery()) {
    app::logf("INFO", "Recovery lock auto-released after 15 idle minutes; failed job was not replayed");
  }
  app::state.snapshot(loopView);
#if !APP_PHOTO_TEST
#if APP_PRODUCTION
  app::network::tick(settings);
  app::quiet_hours::tick(loopView.station.connected);
  app::raster_print::tickDiscovery();
#else
  if (l310::elapsed(now, lastNetworkCheck, 1000)) {
    lastNetworkCheck = now;
    wifi_mode_t mode;
    wifi_sta_list_t stations = {};
    const bool running = esp_wifi_get_mode(&mode) == ESP_OK && mode == WIFI_MODE_AP &&
                         esp_wifi_ap_get_sta_list(&stations) == ESP_OK &&
                         WiFi.softAPIP() == IPAddress(192, 168, 4, 1);
    if (!running && apReady) {
      apReady = false;
      app::state.abortJob("热点停止，当前任务中断");
    }
    app::state.setNetwork(settings, apReady && running, WiFi.softAPgetStationNum());
    if (!apReady && !loopView.active && !loopView.configPending &&
        l310::elapsed(now, lastApAttempt, 10000)) {
      startAccessPoint();
    }
  }
#endif
#endif
  if (app::kProbeOnly || app::kPhotoTest || app::kProduction) {
    app::probe.tick();
#if APP_PHOTO_TEST
    if (serialPhotoActive) tickPhotoSerial();
    if (!serialPhotoActive)
#endif
    while (Serial.available()
#if APP_PHOTO_TEST
           && !serialPhotoActive
#endif
    ) {
      const char character = static_cast<char>(Serial.read());
      if (character == '\r' || character == '\n') {
        serialCommand[serialCommandLength] = '\0';
#if APP_PHOTO_TEST
        if (strcmp(serialCommand, "photo") == 0) {
          app::photo_test::printReport();
        } else if (strcmp(serialCommand, "photo-dry") == 0) {
          Serial.println(app::photo_test::requestDryRun() ? "Photo dry check queued" : "Photo service busy");
        } else if (strcmp(serialCommand, "photo-upload") == 0) {
          beginPhotoSerial();
        } else if (strcmp(serialCommand, "photo-rearm") == 0) {
          char error[160] = {};
          const bool okay = app::photo_test::rearm(error, sizeof(error));
          Serial.println(okay ? "Photo rearmed for one page" : error);
        } else if (strcmp(serialCommand, "photo-pass") == 0 ||
                   strcmp(serialCommand, "photo-fail") == 0) {
          char error[160] = {};
          const bool okay = app::photo_test::confirm(strcmp(serialCommand, "photo-pass") == 0,
                                                     error, sizeof(error));
          Serial.println(okay ? "Paper result recorded" : error);
        } else
#endif
#if APP_PRODUCTION
        if (strcmp(serialCommand, "status") == 0 || strcmp(serialCommand, "report") == 0) {
          app::raster_print::printReport();
        } else if (strcmp(serialCommand, "scan") == 0) {
          if (!app::state.beginNetwork()) {
            Serial.println("SCAN_ERROR busy");
          } else {
            wifi_country_t country = {};
            esp_wifi_get_country(&country);
            int8_t txPower = 0;
            esp_wifi_get_max_tx_power(&txPower);
            const int16_t count = WiFi.scanNetworks(false, true);
            Serial.println("\r\nBEGIN_L310_WIFI_SCAN");
            Serial.printf("count=%d apReady=%u apSsid=%s apChannel=%u txPowerQuarterDbm=%d country=%c%c schan=%u nchan=%u\r\n",
                          static_cast<int>(count), static_cast<unsigned>(loopView.apReady),
                          settings.ssid, static_cast<unsigned>(settings.channel),
                          static_cast<int>(txPower),
                          country.cc[0] ? country.cc[0] : '?', country.cc[1] ? country.cc[1] : '?',
                          static_cast<unsigned>(country.schan), static_cast<unsigned>(country.nchan));
            for (int i = 0; i < count; ++i) {
              Serial.printf("[%2d] rssi=%4ld ch=%2ld auth=%u bssid=%s ssid=%s\r\n",
                            i, static_cast<long>(WiFi.RSSI(i)), static_cast<long>(WiFi.channel(i)),
                            static_cast<unsigned>(WiFi.encryptionType(i)),
                            WiFi.BSSIDstr(i).c_str(), WiFi.SSID(i).c_str());
            }
            Serial.println("END_L310_WIFI_SCAN");
            WiFi.scanDelete();
            app::state.endNetwork();
          }
        } else if (strcmp(serialCommand, "webscan") == 0) {
          Serial.println(app::network::requestScan() ? "WEBSCAN_QUEUED" : "WEBSCAN_BUSY");
        } else if (strcmp(serialCommand, "usb") == 0) {
          cJSON* usb = app::usbControllerJson(loopView.printer);
          if (usb) {
            char* text = cJSON_PrintUnformatted(usb);
            cJSON_Delete(usb);
            if (text) {
              Serial.println("\r\nBEGIN_L310_USB_JSON");
              Serial.println(text);
              Serial.println("END_L310_USB_JSON");
              cJSON_free(text);
            }
          }
        } else if (strcmp(serialCommand, "render-dry") == 0) {
          Serial.println(app::raster_print::requestDryRun() ? "Renderer dry test queued; no print data" : "Renderer busy");
        } else if (strcmp(serialCommand, "render-stress") == 0) {
          Serial.println(app::raster_print::requestDryRun(true) ? "Renderer stress test queued; no print data" : "Renderer busy");
        } else
#endif
        if (strcmp(serialCommand, "report") == 0 || strcmp(serialCommand, "probe") == 0) {
          app::probe.printReport();
        } else if (strcmp(serialCommand, "diag") == 0) {
          app::runtime_diag::reportBusy(true);
          app::printDiagnostics();
          app::runtime_diag::reportBusy(false);
        } else if (strcmp(serialCommand, "trace") == 0) {
          app::runtime_diag::printReport();
#if APP_USB_DIAGNOSTIC
        } else if (strcmp(serialCommand, "ramtest") == 0) {
          app::runtime_diag::reportBusy(true);
          app::runtime_diag::note("ram_selftest_begin", 0, 0, "RAM only; no USB or flash report");
          const bool passed = app::Probe::memorySelfTest();
          app::runtime_diag::note("ram_selftest_done", passed);
          Serial.printf("\r\nBEGIN_L310_RAMTEST_JSON\r\n"
                        "{\"passed\":%s,\"scope\":\"RAM only; no USB or saved report\","
                        "\"usbClientStackBytes\":%lu,\"stackFreeAfterTest\":%u}\r\n"
                        "END_L310_RAMTEST_JSON\r\n",
                        passed ? "true" : "false",
                        static_cast<unsigned long>(app::kUsbClientStackBytes),
                        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
          app::runtime_diag::reportBusy(false);
          app::runtime_diag::loopHeartbeat();
#endif
        } else if (strcmp(serialCommand, "retry") == 0) {
          Serial.println(app::runtime_diag::retry() ? "USB DIAG rearmed" : "USB DIAG retry rejected");
        } else if (strcmp(serialCommand, "burst") == 0) {
          app::printBrowserBurst();
        }
        serialCommandLength = 0;
      } else if (serialCommandLength + 1 < sizeof(serialCommand)) {
        serialCommand[serialCommandLength++] = character;
      } else {
        serialCommandLength = 0;
      }
    }
  }
#if !APP_PHOTO_TEST
  if (!pendingApply && app::state.takeSettings(queuedSettings)) {
    pendingApply = true;
    applyDeadline = now + 1000;  // 给 HTTP 响应留出发送时间，不阻塞等待。
  }
  if (pendingApply && l310::deadlineReached(now, applyDeadline)) {
    if (saveSettings(queuedSettings)) {
      settings = queuedSettings;
#if APP_PRODUCTION
      WiFi.softAPdisconnect(false);
#else
      WiFi.softAPdisconnect(true);
#endif
      startAccessPoint();
      app::logf("INFO", "AP settings saved");
    } else {
      app::logf("ERROR", "AP settings NVS save failed; old settings retained");
    }
    pendingApply = false;
    app::state.settingsApplied();
  }
#endif
  if (loopView.rebootPending) {
    if (!rebootDeadline) rebootDeadline = now + 1000;
    if (l310::deadlineReached(now, rebootDeadline)) {
#if APP_PRODUCTION
      Preferences safety;
      if (!safety.begin("l310-safety", false) ||
          !safety.putBool("recovery", loopView.recoveryRequired)) {
        app::logf("ERROR", "Cannot persist printer recovery lock; reboot postponed");
        rebootDeadline = now + 5000;
        vTaskDelay(1);
        return;
      }
      safety.end();
#endif
      app::persistent_log::flush(1500);
      ESP.restart();
    }
  }
#if !APP_PHOTO_TEST
  // 运行中长按 BOOT 三秒恢复默认热点，不擦除维护模板。
  if (digitalRead(0) == LOW) {
    if (!buttonStartedMs) buttonStartedMs = now;
    if (!buttonUsed && l310::elapsed(now, buttonStartedMs, 3000)) {
      buttonUsed = app::state.scheduleSettings(defaultSettings());
    }
  } else {
    buttonStartedMs = 0;
    buttonUsed = false;
  }
#endif
  updateLed(now);
  // 一个 RTOS tick 让出 CPU，不做数秒 delay 或 USB 完成等待。
  vTaskDelay(1);
}
