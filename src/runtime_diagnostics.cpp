#include "runtime_diagnostics.h"

#if APP_USB_DIAGNOSTIC
#include "diagnostic_core.h"
#include "cJSON.h"
#include <Arduino.h>
#include <LittleFS.h>
#include <atomic>
#include <new>
#include <stdarg.h>
#include "esp_attr.h"
#include "esp_freertos_hooks.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "soc/usb_dwc_struct.h"

namespace app {
namespace runtime_diag {
namespace {
using l310::DiagnosticPacket;
using l310::DiagnosticStage;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
DiagnosticPacket live;
DiagnosticPacket previous;
DiagnosticPacket field;
bool hasPrevious = false;
bool hasField = false;
bool recovery = false;
uint32_t generation = 0;
uint32_t savedGeneration = 0;
uint32_t sequence = 0;
uint8_t journalSlot = 1;
uint8_t fieldSlot = 1;
uint32_t epochMs = 0;
uint32_t lastSaveMs = 0;
char storageError[96] = {};
std::atomic<bool> ready{false};
std::atomic<bool> usbStartRequested{false};
std::atomic<bool> yieldEnabled{false};
std::atomic<bool> readsEnabled{false};
std::atomic<bool> reporting{false};
std::atomic<bool> retryRequested{false};
std::atomic<uint32_t> loopMs{0};
std::atomic<uint32_t> idleCalls[2];
std::atomic<uint32_t> idleMs[2];
std::atomic<uint32_t> sdkLogMs{0};
int64_t daemonStartUs = 0;
int64_t clientStartUs = 0;
uint32_t daemonStackSampleMs = 0;
uint32_t clientStackSampleMs = 0;
vprintf_like_t originalLog = nullptr;

struct Breadcrumb {
  uint32_t magic;
  uint32_t boot;
  uint32_t stage;
  uint32_t ms;
  uint32_t loopMs;
  uint32_t daemonEnteredMs;
  uint32_t daemonReturnedMs;
  uint32_t clientEnteredMs;
  uint32_t clientReturnedMs;
  uint32_t faultFlags;
  int32_t lastValue;
  int32_t lastDetail;
  char lastEvent[24];
  uint32_t checksum;
};
RTC_NOINIT_ATTR Breadcrumb retained;
Breadcrumb rtcBefore = {};
bool hasRtcBefore = false;

void updateBreadcrumbLocked(const char* tag = nullptr, int32_t value = 0, int32_t detail = 0) {
  Breadcrumb next = {};
  next.magic = 0x4c335243;
  next.boot = live.boot;
  next.stage = static_cast<uint32_t>(live.stage);
  next.ms = live.metrics.ms;
  next.loopMs = live.metrics.loopMs;
  next.daemonEnteredMs = live.metrics.daemonEnteredMs;
  next.daemonReturnedMs = live.metrics.daemonReturnedMs;
  next.clientEnteredMs = live.metrics.clientEnteredMs;
  next.clientReturnedMs = live.metrics.clientReturnedMs;
  next.faultFlags = live.metrics.faultFlags;
  next.lastValue = tag ? value : retained.magic == next.magic ? retained.lastValue : 0;
  next.lastDetail = tag ? detail : retained.magic == next.magic ? retained.lastDetail : 0;
  snprintf(next.lastEvent, sizeof(next.lastEvent), "%s",
           tag ? tag : retained.magic == next.magic ? retained.lastEvent : "");
  next.checksum = l310::probeCrc32(reinterpret_cast<const uint8_t*>(&next),
                                  offsetof(Breadcrumb, checksum));
  retained = next;
}

bool idle0() {
  idleCalls[0].fetch_add(1, std::memory_order_relaxed);
  idleMs[0].store(esp_timer_get_time() / 1000, std::memory_order_relaxed);
  return true;
}

bool idle1() {
  idleCalls[1].fetch_add(1, std::memory_order_relaxed);
  idleMs[1].store(esp_timer_get_time() / 1000, std::memory_order_relaxed);
  return true;
}

const char* resetName(uint32_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "POWERON";
    case ESP_RST_EXT: return "EXTERNAL";
    case ESP_RST_SW: return "SOFTWARE";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INTERRUPT_WATCHDOG";
    case ESP_RST_TASK_WDT: return "TASK_WATCHDOG";
    case ESP_RST_WDT: return "WATCHDOG";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "SDIO";
    default: return "UNKNOWN";
  }
}

bool criticalReset(uint32_t reason) {
  return reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT ||
      reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT || reason == ESP_RST_BROWNOUT;
}

const char* pathFor(bool archive, uint8_t slot) {
  if (archive) return slot ? "/usbdiag-field-b.bin" : "/usbdiag-field-a.bin";
  return slot ? "/usbdiag-b.bin" : "/usbdiag-a.bin";
}

bool readFile(const char* path, DiagnosticPacket& packet) {
  if (!LittleFS.exists(path)) return false;
  File file = LittleFS.open(path, FILE_READ);
  return file && file.size() == sizeof(packet) &&
      file.read(reinterpret_cast<uint8_t*>(&packet), sizeof(packet)) == sizeof(packet) &&
      l310::validDiagnosticPacket(packet);
}

bool loadLatest(bool archive, DiagnosticPacket& result, uint8_t& slot) {
  auto* candidate = new (std::nothrow) DiagnosticPacket;
  if (!candidate) return false;
  bool found = false;
  for (uint8_t index = 0; index < 2; ++index) {
    if (readFile(pathFor(archive, index), *candidate) &&
        (!found || static_cast<int32_t>(candidate->sequence - result.sequence) > 0)) {
      result = *candidate;
      slot = index;
      found = true;
    }
  }
  delete candidate;
  return found;
}

bool commitPacket(bool archive, const DiagnosticPacket& packet, uint8_t& slot) {
  const char* temporary = archive ? "/usbdiag-field.tmp" : "/usbdiag.tmp";
  File file = LittleFS.open(temporary, FILE_WRITE);
  bool okay = file && file.write(reinterpret_cast<const uint8_t*>(&packet),
                                 sizeof(packet)) == sizeof(packet);
  if (file) { file.flush(); file.close(); }
  auto* verify = new (std::nothrow) DiagnosticPacket;
  okay = okay && verify && readFile(temporary, *verify) &&
      verify->sequence == packet.sequence;
  delete verify;
  const uint8_t destination = slot ^ 1;
  if (okay) {
    // The active CRC-checked slot is never removed during a commit.
    LittleFS.remove(pathFor(archive, destination));
    okay = LittleFS.rename(temporary, pathFor(archive, destination));
  }
  if (okay) slot = destination;
  return okay;
}

bool saveCheckpoint() {
  auto* copy = new (std::nothrow) DiagnosticPacket;
  if (!copy) return false;
  uint32_t copiedGeneration;
  portENTER_CRITICAL(&mux);
  *copy = live;
  copiedGeneration = generation;
  portEXIT_CRITICAL(&mux);
  copy->sequence = sequence + 1;
  l310::sealDiagnosticPacket(*copy);
  const bool okay = commitPacket(false, *copy, journalSlot);
  bool archived = true;
  if (okay && (copy->metrics.deviceSeen || copy->metrics.faultFlags)) {
    archived = commitPacket(true, *copy, fieldSlot);
    if (archived) {
      portENTER_CRITICAL(&mux);
      field = *copy;
      hasField = true;
      portEXIT_CRITICAL(&mux);
    }
  }
  portENTER_CRITICAL(&mux);
  if (okay) {
    sequence = copy->sequence;
    live.sequence = sequence;
    savedGeneration = copiedGeneration;
  }
  snprintf(storageError, sizeof(storageError), "%s",
           !okay ? "Journal commit failed; previous slot retained" :
           !archived ? "USB run archive failed; journal retained" : "");
  portEXIT_CRITICAL(&mux);
  delete copy;
  lastSaveMs = millis();
  return okay && archived;
}

int sdkLog(const char* format, va_list arguments) {
  // Never do filesystem, State mutex, or serial work in the capture hook.
  const uint32_t now = millis();
  const uint32_t before = sdkLogMs.load(std::memory_order_relaxed);
  if (!before || now - before >= 200) {
    sdkLogMs.store(now, std::memory_order_relaxed);
    char text[128];
    va_list copy;
    va_copy(copy, arguments);
    vsnprintf(text, sizeof(text), format, copy);
    va_end(copy);
    note("sdk_error", 0, 0, text);
  }
  return originalLog ? originalLog(format, arguments) : vprintf(format, arguments);
}

void sample() {
  const uint32_t free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint32_t minimum = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint32_t dma = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  bool installed;
  portENTER_CRITICAL(&mux);
  installed = live.metrics.hostInstalled;
  portEXIT_CRITICAL(&mux);
  uint32_t interrupt = 0, port = 0, configuration = 0;
  if (installed) {
    interrupt = USB_DWC.gintsts_reg.val;
    port = USB_DWC.hprt_reg.val;
    configuration = USB_DWC.gusbcfg_reg.val;
  }
  uint32_t newFaults;
  portENTER_CRITICAL(&mux);
  auto& metrics = live.metrics;
  metrics.loopMs = loopMs.load(std::memory_order_relaxed);
  metrics.idle0Calls = idleCalls[0].load(std::memory_order_relaxed);
  metrics.idle1Calls = idleCalls[1].load(std::memory_order_relaxed);
  metrics.idle0Ms = idleMs[0].load(std::memory_order_relaxed);
  metrics.idle1Ms = idleMs[1].load(std::memory_order_relaxed);
  metrics.internalFree = free;
  metrics.internalMinimum = minimum;
  metrics.largestDmaBlock = dma;
  metrics.usbInterruptStatus = interrupt;
  metrics.usbPort = port;
  metrics.usbConfiguration = configuration;
  if (installed && (port & 1)) metrics.deviceSeen = true;
  metrics.ms = millis();
  newFaults = l310::diagnosticFaults(metrics, reporting.load()) & ~metrics.faultFlags;
  metrics.faultFlags |= newFaults;
  updateBreadcrumbLocked();
  portEXIT_CRITICAL(&mux);
  if (newFaults) note("task_stall", newFaults);
}

void changeStage(DiagnosticStage stage) {
  portENTER_CRITICAL(&mux);
  live.stage = stage;
  portEXIT_CRITICAL(&mux);
  note("stage_enter", static_cast<int32_t>(stage), 0, l310::diagnosticStageName(stage));
}

void monitorTask(void*) {
  bool startPublished = false;
  uint32_t lastHealthMs = 0;
  for (;;) {
    sample();
    const uint32_t now = millis();
    if (retryRequested.exchange(false)) {
      portENTER_CRITICAL(&mux);
      recovery = false;
      live.metrics.faultFlags = 0;
      portEXIT_CRITICAL(&mux);
      epochMs = now;
      startPublished = false;
      changeStage(DiagnosticStage::Baseline);
      note("test_rearmed");
      saveCheckpoint();
    }
    DiagnosticStage stage;
    uint32_t faults;
    portENTER_CRITICAL(&mux);
    stage = live.stage;
    faults = live.metrics.faultFlags;
    portEXIT_CRITICAL(&mux);
    if (stage == DiagnosticStage::Baseline && now - epochMs >= 30000) {
      changeStage(DiagnosticStage::UsbStarting);
      stage = DiagnosticStage::UsbStarting;
    }
    if (stage == DiagnosticStage::UsbStarting && !startPublished &&
        saveCheckpoint()) {
      startPublished = true;
      usbStartRequested.store(true);
    }
    if (stage == DiagnosticStage::EnumerateOriginal && now - epochMs >= 60000) {
      note("yield_checkpoint");
      if (saveCheckpoint()) {
        yieldEnabled.store(true);
        changeStage(DiagnosticStage::EnumerateYield);
      }
    }
    if (stage == DiagnosticStage::EnumerateYield && now - epochMs >= 90000) {
      note("class_reads_checkpoint");
      if (saveCheckpoint()) {
        readsEnabled.store(true);
        changeStage(DiagnosticStage::ClassQueries);
      }
    }
    const uint32_t interval = now - epochMs < 180000 ? 5000 : 60000;
    if (now - lastHealthMs >= interval) {
      lastHealthMs = now;
      note("health");
    }
    uint32_t changed, saved;
    portENTER_CRITICAL(&mux);
    changed = generation;
    saved = savedGeneration;
    portEXIT_CRITICAL(&mux);
    if (changed != saved && now - lastSaveMs >= (faults ? 500u : 1000u)) {
      saveCheckpoint();
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

cJSON* packetJson(const DiagnosticPacket& packet) {
  cJSON* object = cJSON_CreateObject();
  if (!object) return nullptr;
  cJSON_AddNumberToObject(object, "boot", packet.boot);
  cJSON_AddNumberToObject(object, "sequence", packet.sequence);
  cJSON_AddStringToObject(object, "stage", l310::diagnosticStageName(packet.stage));
  cJSON_AddStringToObject(object, "resetReason", resetName(packet.resetReason));
  cJSON_AddNumberToObject(object, "resetReasonCode", packet.resetReason);
  if (packet.terminationResetReason) {
    cJSON_AddStringToObject(object, "nextBootResetReason",
                           resetName(packet.terminationResetReason));
  }
  const auto& m = packet.metrics;
  cJSON* metrics = cJSON_AddObjectToObject(object, "metrics");
#define ADD_METRIC(name) cJSON_AddNumberToObject(metrics, #name, m.name)
  ADD_METRIC(ms); ADD_METRIC(loopMs);
  ADD_METRIC(daemonEnteredMs); ADD_METRIC(daemonReturnedMs);
  ADD_METRIC(daemonCalls); ADD_METRIC(daemonTimeouts); ADD_METRIC(daemonErrors);
  ADD_METRIC(daemonMaxUs); ADD_METRIC(daemonFastReturns);
  ADD_METRIC(clientEnteredMs); ADD_METRIC(clientReturnedMs);
  ADD_METRIC(clientCalls); ADD_METRIC(clientErrors); ADD_METRIC(clientMaxUs);
  ADD_METRIC(idle0Calls); ADD_METRIC(idle1Calls); ADD_METRIC(idle0Ms); ADD_METRIC(idle1Ms);
  ADD_METRIC(internalFree); ADD_METRIC(internalMinimum); ADD_METRIC(largestDmaBlock);
  ADD_METRIC(daemonStackFree); ADD_METRIC(clientStackFree);
  ADD_METRIC(wifiConnected); ADD_METRIC(wifiDisconnected); ADD_METRIC(dhcpAssigned);
  ADD_METRIC(wifiStations); ADD_METRIC(faultFlags);
#undef ADD_METRIC
  cJSON_AddBoolToObject(metrics, "hostInstalled", m.hostInstalled);
  cJSON_AddBoolToObject(metrics, "daemonInCall", m.daemonInCall);
  cJSON_AddBoolToObject(metrics, "clientInCall", m.clientInCall);
  cJSON_AddBoolToObject(metrics, "idleHooksReady", m.idleHooksReady);
  cJSON_AddBoolToObject(metrics, "apReady", m.apReady);
  cJSON_AddBoolToObject(metrics, "deviceSeen", m.deviceSeen);
  char raw[16];
  snprintf(raw, sizeof(raw), "0x%08lx", static_cast<unsigned long>(m.usbInterruptStatus));
  cJSON_AddStringToObject(metrics, "usbInterruptStatus", raw);
  snprintf(raw, sizeof(raw), "0x%08lx", static_cast<unsigned long>(m.usbPort));
  cJSON_AddStringToObject(metrics, "usbPort", raw);
  snprintf(raw, sizeof(raw), "0x%08lx", static_cast<unsigned long>(m.usbConfiguration));
  cJSON_AddStringToObject(metrics, "usbConfiguration", raw);
  cJSON_AddNullToObject(metrics, "wifiDisconnectReason");
  cJSON_AddBoolToObject(metrics, "wifiDisconnectReasonAvailable", false);
  cJSON_AddStringToObject(metrics, "wifiStateSource", "AP event callbacks");
  cJSON_AddNullToObject(metrics, "vbusVolts");
  cJSON* events = cJSON_AddArrayToObject(object, "events");
  const uint32_t first = (packet.next + l310::kDiagnosticEvents - packet.count) %
      l310::kDiagnosticEvents;
  for (uint32_t offset = 0; offset < packet.count; ++offset) {
    const auto& event = packet.events[(first + offset) % l310::kDiagnosticEvents];
    cJSON* entry = cJSON_CreateObject();
    cJSON_AddNumberToObject(entry, "ms", event.ms);
    cJSON_AddStringToObject(entry, "stage", l310::diagnosticStageName(event.stage));
    cJSON_AddStringToObject(entry, "tag", event.tag);
    cJSON_AddNumberToObject(entry, "value", event.value);
    cJSON_AddNumberToObject(entry, "detail", event.detail);
    cJSON_AddStringToObject(entry, "text", event.text);
    cJSON_AddItemToArray(events, entry);
  }
  return object;
}
}  // namespace

bool begin() {
  const uint32_t reason = esp_reset_reason();
  hasRtcBefore = reason != ESP_RST_POWERON && retained.magic == 0x4c335243 &&
      retained.stage <= static_cast<uint32_t>(DiagnosticStage::Recovery) &&
      retained.checksum == l310::probeCrc32(reinterpret_cast<const uint8_t*>(&retained),
                                           offsetof(Breadcrumb, checksum));
  if (hasRtcBefore) rtcBefore = retained;
  hasPrevious = loadLatest(false, previous, journalSlot);
  hasField = loadLatest(true, field, fieldSlot);
  sequence = hasPrevious ? previous.sequence : 0;
  if (hasField && static_cast<int32_t>(field.sequence - sequence) > 0) sequence = field.sequence;
  const bool usbBeforeReset = hasRtcBefore ?
      rtcBefore.stage != static_cast<uint32_t>(DiagnosticStage::Baseline) &&
      rtcBefore.stage != static_cast<uint32_t>(DiagnosticStage::Recovery) :
      hasPrevious && previous.stage != DiagnosticStage::Baseline &&
      previous.stage != DiagnosticStage::Recovery;
  recovery = (hasPrevious && previous.metrics.faultFlags) ||
      (criticalReset(reason) && usbBeforeReset);
  if (hasPrevious && criticalReset(reason) && usbBeforeReset) {
    previous.terminationResetReason = reason;
    if (hasRtcBefore) {
      previous.stage = static_cast<DiagnosticStage>(rtcBefore.stage);
      l310::appendDiagnosticEvent(previous, rtcBefore.ms, "rtc_before_reset",
                                  rtcBefore.faultFlags, reason, rtcBefore.lastEvent);
      l310::appendDiagnosticEvent(previous, rtcBefore.ms, "rtc_last_event",
                                  rtcBefore.lastValue, rtcBefore.lastDetail, rtcBefore.lastEvent);
    }
    previous.sequence = ++sequence;
    l310::sealDiagnosticPacket(previous);
    if (!commitPacket(true, previous, fieldSlot)) return false;
    field = previous;
    hasField = true;
  }
  live.boot = hasPrevious ? previous.boot + 1 : hasField ? field.boot + 1 : 1;
  live.resetReason = reason;
  epochMs = millis();
  live.stage = recovery ? DiagnosticStage::Recovery : DiagnosticStage::Baseline;
  const bool firstIdle = esp_register_freertos_idle_hook_for_cpu(idle0, 0) == ESP_OK;
  const bool secondIdle = esp_register_freertos_idle_hook_for_cpu(idle1, 1) == ESP_OK;
  live.metrics.idleHooksReady = firstIdle && secondIdle;
  ready.store(true);
  originalLog = esp_log_set_vprintf(sdkLog);
  note("boot", reason, recovery, resetName(reason));
  sample();
  return saveCheckpoint();
}

bool startTask() {
  return xTaskCreatePinnedToCore(monitorTask, "usb_diag", 6144, nullptr, 1,
                                 nullptr, 1) == pdPASS;
}

void note(const char* tag, int32_t value, int32_t detail, const char* text) {
  if (!ready.load(std::memory_order_relaxed)) return;
  const uint32_t now = millis();
  portENTER_CRITICAL(&mux);
  live.metrics.ms = now;
  if (strcmp(tag, "usb_new_device") == 0) live.metrics.deviceSeen = true;
  l310::appendDiagnosticEvent(live, now, tag, value, detail, text);
  ++generation;
  updateBreadcrumbLocked(tag, value, detail);
  portEXIT_CRITICAL(&mux);
}

void wifiEvent(unsigned kind, const uint8_t* mac, unsigned aid) {
  if (!ready.load()) return;
  const char* tags[] = {"wifi_ap_start", "wifi_ap_stop", "wifi_connected",
                        "wifi_disconnected", "dhcp_assigned"};
  if (kind >= sizeof(tags) / sizeof(tags[0])) return;
  portENTER_CRITICAL(&mux);
  if (kind == 0) live.metrics.apReady = true;
  if (kind == 1) { live.metrics.apReady = false; live.metrics.wifiStations = 0; }
  if (kind == 2) { ++live.metrics.wifiConnected; ++live.metrics.wifiStations; }
  if (kind == 3) {
    ++live.metrics.wifiDisconnected;
    if (live.metrics.wifiStations) --live.metrics.wifiStations;
  }
  if (kind == 4) ++live.metrics.dhcpAssigned;
  portEXIT_CRITICAL(&mux);
  char address[24] = {};
  if (mac) snprintf(address, sizeof(address), "%02X:%02X:%02X:%02X:%02X:%02X",
                    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  note(tags[kind], aid, 0, address);
}

void loopHeartbeat() { loopMs.store(millis(), std::memory_order_relaxed); }
bool takeUsbStartRequest() { return usbStartRequested.exchange(false); }
bool cooperativeUsb() { return yieldEnabled.load(std::memory_order_relaxed); }
bool classReadsEnabled() { return readsEnabled.load(std::memory_order_relaxed); }
void reportBusy(bool busy) { reporting.store(busy); }

void usbInstalled(int result) {
  portENTER_CRITICAL(&mux);
  live.metrics.hostInstalled = result == ESP_OK;
  if (result != ESP_OK) live.metrics.faultFlags |= l310::DiagnosticInstallFailed;
  portEXIT_CRITICAL(&mux);
  note("usb_install_exit", result);
  if (result == ESP_OK) changeStage(DiagnosticStage::EnumerateOriginal);
}

void daemonEnter() {
  const int64_t now = esp_timer_get_time();
  uint32_t stack = 0;
  if (now / 1000 - daemonStackSampleMs >= 1000) {
    stack = uxTaskGetStackHighWaterMark(nullptr);
    daemonStackSampleMs = now / 1000;
  }
  portENTER_CRITICAL(&mux);
  daemonStartUs = now;
  if (stack) live.metrics.daemonStackFree = stack;
  live.metrics.daemonEnteredMs = now / 1000;
  live.metrics.daemonInCall = true;
  ++live.metrics.daemonCalls;
  portEXIT_CRITICAL(&mux);
}

void daemonExit(int result) {
  const int64_t now = esp_timer_get_time();
  bool recordError = false;
  portENTER_CRITICAL(&mux);
  auto& metrics = live.metrics;
  metrics.daemonReturnedMs = now / 1000;
  metrics.daemonInCall = false;
  const uint32_t duration = static_cast<uint32_t>(now - daemonStartUs);
  if (duration > metrics.daemonMaxUs) metrics.daemonMaxUs = duration;
  if (duration < 1000) ++metrics.daemonFastReturns;
  if (result == ESP_ERR_TIMEOUT) ++metrics.daemonTimeouts;
  else if (result != ESP_OK) {
    ++metrics.daemonErrors;
    recordError = (metrics.daemonErrors & (metrics.daemonErrors - 1)) == 0;
  }
  portEXIT_CRITICAL(&mux);
  if (recordError) note("daemon_error", result);
}

void clientEnter() {
  const int64_t now = esp_timer_get_time();
  uint32_t stack = 0;
  if (now / 1000 - clientStackSampleMs >= 1000) {
    stack = uxTaskGetStackHighWaterMark(nullptr);
    clientStackSampleMs = now / 1000;
  }
  portENTER_CRITICAL(&mux);
  clientStartUs = now;
  if (stack) live.metrics.clientStackFree = stack;
  live.metrics.clientEnteredMs = now / 1000;
  live.metrics.clientInCall = true;
  ++live.metrics.clientCalls;
  portEXIT_CRITICAL(&mux);
}

void clientExit(int result) {
  const int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&mux);
  auto& metrics = live.metrics;
  metrics.clientReturnedMs = now / 1000;
  metrics.clientInCall = false;
  const uint32_t duration = static_cast<uint32_t>(now - clientStartUs);
  if (duration > metrics.clientMaxUs) metrics.clientMaxUs = duration;
  if (result != ESP_OK && result != ESP_ERR_TIMEOUT) ++metrics.clientErrors;
  portEXIT_CRITICAL(&mux);
}

bool retry() {
  portENTER_CRITICAL(&mux);
  const bool allowed = live.stage == DiagnosticStage::Recovery &&
      !live.metrics.hostInstalled;
  portEXIT_CRITICAL(&mux);
  if (allowed) retryRequested.store(true);
  return allowed;
}

cJSON* json() {
  auto* copies = new (std::nothrow) DiagnosticPacket[3];
  if (!copies) return nullptr;
  char error[sizeof(storageError)];
  bool before, archived, held;
  uint32_t changed, saved;
  portENTER_CRITICAL(&mux);
  copies[0] = live;
  copies[1] = previous;
  copies[2] = field;
  before = hasPrevious;
  archived = hasField;
  held = recovery;
  changed = generation;
  saved = savedGeneration;
  snprintf(error, sizeof(error), "%s", storageError);
  portEXIT_CRITICAL(&mux);
  cJSON* root = cJSON_CreateObject();
  if (!root) { delete[] copies; return nullptr; }
  cJSON_AddBoolToObject(root, "enabled", true);
  cJSON_AddNumberToObject(root, "traceSchema", 2);
  cJSON_AddStringToObject(root, "firmware", kFirmwareVersion);
  cJSON_AddBoolToObject(root, "recoveryUsbHeld", held);
  cJSON_AddBoolToObject(root, "cooperativeUsb", cooperativeUsb());
  cJSON_AddBoolToObject(root, "classReadsEnabled", classReadsEnabled());
  cJSON_AddNumberToObject(root, "savedGeneration", saved);
  cJSON_AddNumberToObject(root, "currentGeneration", changed);
  cJSON_AddStringToObject(root, "storageError", error);
  cJSON_AddNumberToObject(root, "usbEnableAtSeconds", 30);
  cJSON_AddNumberToObject(root, "cooperativeAtSeconds", 60);
  cJSON_AddNumberToObject(root, "classReadsAtSeconds", 90);
  cJSON_AddNumberToObject(root, "eventCapacityPerRun", l310::kDiagnosticEvents);
  cJSON_AddItemToObject(root, "currentBoot", packetJson(copies[0]));
  if (before) cJSON_AddItemToObject(root, "previousBoot", packetJson(copies[1]));
  else cJSON_AddNullToObject(root, "previousBoot");
  if (archived) cJSON_AddItemToObject(root, "lastUsbOrFaultRun", packetJson(copies[2]));
  else cJSON_AddNullToObject(root, "lastUsbOrFaultRun");
  delete[] copies;
  cJSON_AddBoolToObject(root, "rtcBreadcrumbAvailable", hasRtcBefore);
  if (hasRtcBefore) {
    cJSON* rtc = cJSON_AddObjectToObject(root, "rtcBeforeReset");
    cJSON_AddNumberToObject(rtc, "boot", rtcBefore.boot);
    cJSON_AddNumberToObject(rtc, "ms", rtcBefore.ms);
    cJSON_AddStringToObject(rtc, "stage",
                           l310::diagnosticStageName(static_cast<DiagnosticStage>(rtcBefore.stage)));
    cJSON_AddStringToObject(rtc, "lastEvent", rtcBefore.lastEvent);
    cJSON_AddNumberToObject(rtc, "lastValue", rtcBefore.lastValue);
    cJSON_AddNumberToObject(rtc, "lastDetail", rtcBefore.lastDetail);
    cJSON_AddNumberToObject(rtc, "loopMs", rtcBefore.loopMs);
    cJSON_AddNumberToObject(rtc, "daemonEnteredMs", rtcBefore.daemonEnteredMs);
    cJSON_AddNumberToObject(rtc, "daemonReturnedMs", rtcBefore.daemonReturnedMs);
    cJSON_AddNumberToObject(rtc, "clientEnteredMs", rtcBefore.clientEnteredMs);
    cJSON_AddNumberToObject(rtc, "clientReturnedMs", rtcBefore.clientReturnedMs);
    cJSON_AddNumberToObject(rtc, "faultFlags", rtcBefore.faultFlags);
  }
  return root;
}

void printReport() {
  reportBusy(true);
  cJSON* root = json();
  char* text = root ? cJSON_PrintUnformatted(root) : nullptr;
  cJSON_Delete(root);
  if (text) {
    Serial.println("\r\nBEGIN_L310_RUNTIME_JSON");
    Serial.println(text);
    Serial.println("END_L310_RUNTIME_JSON");
    cJSON_free(text);
  } else Serial.println("USB DIAG: report allocation failed");
  reportBusy(false);
  loopHeartbeat();
}
}  // namespace runtime_diag
}  // namespace app
#endif
