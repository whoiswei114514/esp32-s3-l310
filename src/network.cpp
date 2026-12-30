#include "network.h"

#if APP_PRODUCTION
#include "network_core.h"
#include "state.h"
#include <Preferences.h>
#include <WiFi.h>
#include <atomic>
#include "esp_wifi.h"

namespace app {
namespace network {
namespace {
struct ScanEntry {
  char ssid[33] = {};
  int32_t rssi = 0;
  uint8_t channel = 0;
  bool secure = true;
};
SemaphoreHandle_t mutex = nullptr;
StationSettings saved;
StationSettings queued;
StationStatus status;
ScanEntry entries[20];
unsigned entryCount = 0;
unsigned failures = 0;
uint32_t lastTick = 0;
uint32_t connectStarted = 0;
uint32_t scanStarted = 0;
uint32_t scanStartAt = 0;
uint32_t nextConnect = 0;
uint32_t applyAt = 0;
uint32_t apAddress = 0xc0a80401;
uint32_t lastApAttempt = 0;
bool pending = false;
bool connecting = false;
bool scanPending = false;
bool scanRunning = false;
char scanError[64] = {};
std::atomic<bool> scanRequested{false};
std::atomic<bool> scanDone{false};
std::atomic<uint32_t> scanDoneStatus{0};
std::atomic<uint32_t> disconnectReason{0};

class Lock {
 public:
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

uint32_t ipv4(const IPAddress& ip) {
  return (uint32_t(ip[0]) << 24) | (uint32_t(ip[1]) << 16) |
         (uint32_t(ip[2]) << 8) | uint32_t(ip[3]);
}

IPAddress ipAddress(uint32_t value) {
  return IPAddress(value >> 24, value >> 16, value >> 8, value);
}

void connectStation(uint32_t now) {
  WiFi.disconnect(false, false);
  WiFi.setMinSecurity(saved.open ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK);
  disconnectReason.store(0);
  WiFi.begin(saved.ssid, saved.open ? nullptr : saved.password);
  connecting = true;
  connectStarted = now;
  logf("INFO", "Wi-Fi station connection started");
}

bool saveStation(const StationSettings& settings) {
  Preferences preferences;
  if (!preferences.begin("l310-sta", false)) return false;
  const bool okay = preferences.putBytes("settings", &settings, sizeof(settings)) == sizeof(settings);
  preferences.end();
  return okay;
}

void publishStatus(uint32_t now, bool connected) {
  const bool newlyConnected = connected && !status.connected;
  status.configured = saved.ssid[0] != '\0';
  status.enabled = saved.enabled;
  status.open = saved.open;
  status.hasPassword = saved.password[0] != '\0';
  status.connected = connected;
  status.disconnectReason = disconnectReason.load();
  snprintf(status.ssid, sizeof(status.ssid), "%s", saved.ssid);
  status.ip[0] = status.gateway[0] = '\0';
  status.rssi = 0;
  status.retryMs = 0;
  if (!saved.enabled) {
    status.phase = StationPhase::Disabled;
    snprintf(status.message, sizeof(status.message), "Wi-Fi station disabled");
  } else if (connected) {
    status.phase = StationPhase::Connected;
    status.rssi = WiFi.RSSI();
    snprintf(status.ip, sizeof(status.ip), "%s", WiFi.localIP().toString().c_str());
    snprintf(status.gateway, sizeof(status.gateway), "%s", WiFi.gatewayIP().toString().c_str());
    snprintf(status.message, sizeof(status.message), "Connected");
  } else if (connecting) {
    status.phase = StationPhase::Connecting;
    snprintf(status.message, sizeof(status.message), "Connecting");
  } else {
    status.phase = StationPhase::Retry;
    if (!l310::deadlineReached(now, nextConnect)) status.retryMs = nextConnect - now;
    snprintf(status.message, sizeof(status.message), "Connection failed; retry pending (reason %lu)",
             static_cast<unsigned long>(status.disconnectReason));
  }
  state.setStation(status);
  if (newlyConnected) logf("INFO", "Wi-Fi station connected IP=%s RSSI=%ld",
                          status.ip, static_cast<long>(status.rssi));
}

void updateScan(uint32_t now) {
  if (!scanRunning) return;
  const bool doneEvent = scanDone.exchange(false);
  const bool timedOut = !doneEvent && l310::elapsed(now, scanStarted, 15000);
  if (!doneEvent && !timedOut) return;
  if (timedOut) esp_wifi_scan_stop();
  const int count = doneEvent ? WiFi.scanComplete() : WIFI_SCAN_FAILED;
  unsigned shown = 0;
  {
    Lock lock;
    entryCount = 0;
    snprintf(scanError, sizeof(scanError), "%s",
             timedOut ? "Wi-Fi 扫描超时" : count < 0 ? "Wi-Fi 扫描失败" : "");
    for (int i = 0; i < count && entryCount < 20; ++i) {
      const String name = WiFi.SSID(i);
      if (!name.length()) continue;
      auto& entry = entries[entryCount++];
      snprintf(entry.ssid, sizeof(entry.ssid), "%s", name.c_str());
      entry.rssi = WiFi.RSSI(i);
      entry.channel = WiFi.channel(i);
      entry.secure = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    }
    shown = entryCount;
    scanRunning = false;
  }
  WiFi.scanDelete();
  logf(count >= 0 ? "INFO" : "WARN", "Wi-Fi scan done: count=%d shown=%u status=%lu",
       count, shown, static_cast<unsigned long>(scanDoneStatus.load()));
  state.endNetwork();
}
}  // namespace

bool applyAccessPoint(const ApSettings& settings) {
  lastApAttempt = millis();
  const IPAddress address = ipAddress(apAddress);
  const bool configured = WiFi.softAPConfig(address, address, IPAddress(255,255,255,0),
                                            ipAddress(apAddress + 1));
  const bool started = configured &&
      WiFi.softAP(settings.ssid, settings.password, settings.channel, 0, kMaxStations);
  state.setAccessPointIp(address.toString().c_str());
  state.setNetwork(settings, started, WiFi.softAPgetStationNum());
  logf(started ? "INFO" : "ERROR", "Provisioning WPA2 AP SSID=%s IP=%s result=%u",
       settings.ssid, address.toString().c_str(), started);
  return started;
}

bool begin(const ApSettings& settings) {
  mutex = xSemaphoreCreateMutex();
  if (!mutex) return false;
  Preferences preferences;
  if (preferences.begin("l310-sta", true)) {
    if (preferences.getBytesLength("settings") == sizeof(saved)) {
      preferences.getBytes("settings", &saved, sizeof(saved));
      saved.ssid[32] = saved.password[64] = '\0';
      if (!validStationSettings(saved)) saved = StationSettings{};
    }
    preferences.end();
  }
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t information) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
      disconnectReason.store(information.wifi_sta_disconnected.reason);
      logf("WARN", "Wi-Fi station disconnected reason=%u",
           information.wifi_sta_disconnected.reason);
    } else if (event == ARDUINO_EVENT_WIFI_SCAN_DONE) {
      scanDoneStatus.store(information.wifi_scan_done.status);
      scanDone.store(true);
    }
  });
  WiFi.mode(WIFI_AP_STA);
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, false);
  WiFi.setSleep(false);
  const bool started = applyAccessPoint(settings);
  nextConnect = millis() + 1000;
  publishStatus(millis(), false);
  return started;
}

bool configure(const char* ssid, const char* password, bool enabled, bool open,
               char* error, size_t capacity) {
  StationSettings candidate;
  {
    Lock lock;
    candidate = saved;
  }
  candidate.enabled = enabled;
  if (enabled) {
    candidate.open = open;
    if (!ssid || strnlen(ssid, 33) > 32) {
      snprintf(error, capacity, "SSID must contain 1-32 bytes");
      return false;
    }
    const bool sameNetwork = strcmp(candidate.ssid, ssid) == 0;
    snprintf(candidate.ssid, sizeof(candidate.ssid), "%s", ssid);
    if (open) candidate.password[0] = '\0';
    else if (password && password[0]) snprintf(candidate.password, sizeof(candidate.password), "%s", password);
    else if (!sameNetwork) candidate.password[0] = '\0';
  }
  if ((password && strnlen(password, 65) > 64) || !validStationSettings(candidate)) {
    snprintf(error, capacity, "Wi-Fi password requires 8-63 ASCII characters or a 64-digit hex PSK");
    return false;
  }
  if (!state.scheduleStationSettings(candidate)) {
    snprintf(error, capacity, "Printing or configuration is busy");
    return false;
  }
  return true;
}

void tick(const ApSettings& settings) {
  const uint32_t now = millis();
  if (!pending && state.takeStationSettings(queued)) {
    pending = true;
    applyAt = now + 1000;
  }
  if (pending && l310::deadlineReached(now, applyAt)) {
    if (saveStation(queued)) {
      {
        Lock lock;
        saved = queued;
      }
      WiFi.disconnect(false, false);
      connecting = false;
      failures = 0;
      nextConnect = now + 1000;
      logf("INFO", "Wi-Fi station settings saved");
    } else logf("ERROR", "Wi-Fi station settings save failed; previous settings retained");
    queued.password[0] = '\0';
    pending = false;
    state.settingsApplied();
  }
  updateScan(now);
  if (scanRequested.exchange(false)) {
    {
      Lock lock;
      entryCount = 0;
      scanError[0] = '\0';
    }
    scanPending = true;
    scanStartAt = now + 400;
  }
  if (scanPending && l310::deadlineReached(now, scanStartAt)) {
    scanPending = false;
    scanDone.store(false);
    WiFi.scanDelete();
    if (!connecting && WiFi.status() != WL_CONNECTED) esp_wifi_disconnect();
    wifi_scan_config_t config = {};
    config.show_hidden = false;
    config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    config.scan_time.active.min = 50;
    config.scan_time.active.max = 120;
    const esp_err_t err = esp_wifi_scan_start(&config, false);
    {
      Lock lock;
      scanStarted = now;
      scanRunning = (err == ESP_OK);
      if (err != ESP_OK) {
        snprintf(scanError, sizeof(scanError), "Wi-Fi 扫描启动失败 (%s)", esp_err_to_name(err));
      }
    }
    if (err != ESP_OK) {
      logf("WARN", "esp_wifi_scan_start failed: %s", esp_err_to_name(err));
      state.endNetwork();
    }
  }
  if (!l310::elapsed(now, lastTick, 500)) return;
  lastTick = now;
  const bool connected = saved.enabled && WiFi.status() == WL_CONNECTED &&
      ipv4(WiFi.localIP()) != 0;
  if (connected) {
    if (connecting) {
      connecting = false;
      state.endNetwork();
    }
    failures = 0;
    const uint32_t desired = l310::provisioningApAddress(ipv4(WiFi.localIP()), ipv4(WiFi.subnetMask()));
    if (desired && desired != apAddress && state.beginNetwork()) {
      apAddress = desired;
      WiFi.softAPdisconnect(false);
      applyAccessPoint(settings);
      state.endNetwork();
    }
  } else if (saved.enabled && connecting && l310::elapsed(now, connectStarted, 20000)) {
    WiFi.disconnect(false, false);
    connecting = false;
    nextConnect = now + l310::stationRetryDelay(failures++);
    state.endNetwork();
  } else if (saved.enabled && !connecting && !scanRunning &&
             l310::deadlineReached(now, nextConnect) && state.beginNetwork()) {
    connectStation(now);
  }
  wifi_mode_t mode = WIFI_MODE_NULL;
  wifi_sta_list_t stations = {};
  const bool apRunning = esp_wifi_get_mode(&mode) == ESP_OK &&
      (static_cast<unsigned>(mode) & static_cast<unsigned>(WIFI_MODE_AP)) != 0 &&
      esp_wifi_ap_get_sta_list(&stations) == ESP_OK && ipv4(WiFi.softAPIP()) == apAddress;
  state.setNetwork(settings, apRunning, stations.num);
  if (!apRunning && l310::elapsed(now, lastApAttempt, 10000) && state.beginNetwork()) {
    applyAccessPoint(settings);
    state.endNetwork();
  }
  publishStatus(now, connected);
}

bool requestScan() {
  if (!state.beginNetwork()) return false;
  scanRequested.store(true);
  return true;
}

cJSON* scanJson() {
  cJSON* root = cJSON_CreateObject();
  if (!root) return nullptr;
  Lock lock;
  cJSON_AddBoolToObject(root, "scanning", scanRunning || scanPending || scanRequested.load());
  cJSON_AddStringToObject(root, "error", scanError);
  cJSON* list = cJSON_AddArrayToObject(root, "networks");
  for (unsigned i = 0; i < entryCount; ++i) {
    cJSON* entry = cJSON_CreateObject();
    cJSON_AddStringToObject(entry, "ssid", entries[i].ssid);
    cJSON_AddNumberToObject(entry, "rssi", entries[i].rssi);
    cJSON_AddNumberToObject(entry, "channel", entries[i].channel);
    cJSON_AddBoolToObject(entry, "secure", entries[i].secure);
    cJSON_AddItemToArray(list, entry);
  }
  return root;
}

cJSON* stationJson(const StationStatus& value) {
  cJSON* root = cJSON_CreateObject();
  if (!root) return nullptr;
  const char* phases[] = {"disabled", "connecting", "connected", "retry"};
  cJSON_AddStringToObject(root, "phase", phases[static_cast<unsigned>(value.phase)]);
  cJSON_AddBoolToObject(root, "configured", value.configured);
  cJSON_AddBoolToObject(root, "enabled", value.enabled);
  cJSON_AddBoolToObject(root, "connected", value.connected);
  cJSON_AddBoolToObject(root, "hasPassword", value.hasPassword);
  cJSON_AddBoolToObject(root, "open", value.open);
  cJSON_AddStringToObject(root, "ssid", value.ssid);
  cJSON_AddStringToObject(root, "ip", value.ip);
  cJSON_AddStringToObject(root, "gateway", value.gateway);
  cJSON_AddNumberToObject(root, "rssi", value.rssi);
  cJSON_AddNumberToObject(root, "disconnectReason", value.disconnectReason);
  cJSON_AddNumberToObject(root, "retryMs", value.retryMs);
  cJSON_AddStringToObject(root, "message", value.message);
  return root;
}
}  // namespace network
}  // namespace app
#endif
