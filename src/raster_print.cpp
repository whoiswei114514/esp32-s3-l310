#include "raster_print.h"

#if APP_PRODUCTION
#include "maintenance.h"
#include "photo_core.h"
#include "photo_renderer.h"
#include "raster_driver.h"
#include <Preferences.h>
#include "raster_test_core.h"
#include "l310_escp2.h"
#include "state.h"
#include <LittleFS.h>
#include <ESPmDNS.h>
#include <atomic>
#include <new>
#include <string.h>
#include "airprint.h"
#include "cJSON.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include <miniz.h>

namespace app {
namespace raster_print {
namespace {
SemaphoreHandle_t mutex = nullptr;
std::atomic<bool> ready{false};
char serviceError[160] = "Initializing L310 renderer";
std::atomic<uint32_t> printJobId{0};
size_t bytesSinceYield = 0;
uint8_t replyBytes[kReplyChunk];
char printerUuid[37] = {};
char ippPeer[24] = "IPP print";
airprint_config_t configuration = {};
std::atomic<bool> discoveryReady{false};
uint32_t lastDiscoveryAttempt = 0;
std::atomic<bool> dryRunning{false};
bool dryPassed = false;
bool dryStress = false;
uint64_t dryBytes = 0;
uint32_t dryCrc = 0;
uint32_t dryStackFree = 0;
uint32_t dryStartedMs = 0;
uint32_t dryElapsedMs = 0;
std::atomic<uint32_t> dryRow{0};
char dryError[160] = {};

void drainReplies(uint32_t id) {
  const size_t count = state.peekReply(replyBytes, sizeof(replyBytes));
  if (count) state.consumeReply(id, count);
}

bool send(uint32_t id, const uint8_t* bytes, size_t length) {
  size_t sent = 0;
  while (sent < length) {
    if (!state.jobActive(id)) return false;
    drainReplies(id);
    size_t available = state.inputSpace();
    if (available > length - sent) available = length - sent;
    if (available && !state.appendInput(id, bytes + sent, available)) return false;
    sent += available;
    bytesSinceYield += available;
    if (!available || bytesSinceYield >= kUsbChunk) {
      bytesSinceYield = 0;
      vTaskDelay(1);
    }
  }
  return true;
}

void currentStatus(void*, airprint_status_t* result) {
  auto* view = new (std::nothrow) Snapshot;
  if (!view) {
    result->connected = false;
    snprintf(result->message, sizeof(result->message), "Insufficient memory");
    return;
  }
  state.snapshot(*view);
  result->connected = ready && view->printer.ready && !view->printer.fault &&
      l310::isPhotoTestL310(view->printer.vid, view->printer.pid, view->printer.model,
                           view->printer.interface);
  result->busy = view->active || !view->tcpClosed || view->storageBusy ||
      view->networkBusy || view->configPending || view->rebootPending || view->recoveryRequired;
  if (view->recoveryRequired) result->reasons[result->nreasons++] = "paused";
  const bool fresh = view->printer.statusValid &&
      !l310::elapsed(millis(), view->printer.statusMs, kStatusFreshMs);
  const auto port = l310::decodePortStatus(view->printer.portBits);
  if (fresh && port.paperEmpty) result->reasons[result->nreasons++] = "media-empty-error";
  if (fresh && !port.noError) result->reasons[result->nreasons++] = "other";
  xSemaphoreTake(mutex, portMAX_DELAY);
  snprintf(result->message, sizeof(result->message), "%.*s", int(sizeof(result->message) - 1),
           view->printer.error[0] ? view->printer.error :
           view->recoveryRequired ? "Resolve the interrupted printer job before resuming" :
           ready ? "USB received data is not physical paper confirmation" : serviceError);
  xSemaphoreGive(mutex);
  delete view;
}

void jobInfo(void*, const char*, const char* user) {
  snprintf(ippPeer, sizeof(ippPeer), "%s", user && user[0] ? user : "IPP print");
}

int openJob(void*) {
  auto* view = new (std::nothrow) Snapshot;
  if (!view) return -1;
  state.snapshot(*view);
  const bool matching = l310::isPhotoTestL310(view->printer.vid, view->printer.pid,
      view->printer.model, view->printer.interface);
  delete view;
  uint32_t id = 0;
  if (!ready || !matching || !state.startJob(ippPeer, id, JobSource::Ipp)) return -1;
  printJobId = id;
  bytesSinceYield = 0;
  return 0;
}

int writeJob(void*, const uint8_t* bytes, size_t length) {
  return send(printJobId, bytes, length) ? 0 : -1;
}

void cancelJob(void*) {
  const uint32_t id = printJobId;
  if (id) state.abortJob(id, "IPP job canceled; already sent data cannot be recalled", true);
}

int waitJob(void*) {
  const uint32_t id = printJobId;
  if (!id || !state.jobActive(id)) return -1;
  return state.jobPhase(id) == JobPhase::Held ? 1 : 0;
}

int closeJob(void*, bool okay) {
  const uint32_t id = printJobId;
  if (!id) return -1;
  if (okay) state.inputEof(id);
  else state.abortJob(id, "IPP conversion or data transfer failed; no automatic replay");
  JobPhase phase = state.jobPhase(id);
  while (phase == JobPhase::Receiving || phase == JobPhase::Draining || phase == JobPhase::Held) {
    drainReplies(id);
    vTaskDelay(1);
    phase = state.jobPhase(id);
  }
  printJobId = 0;
  return okay && phase == JobPhase::Forwarded ? 0 : -1;
}

bool extraHttp(void*, airprint_http_t* request, const char* method, const char* path) {
  if ((strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0) && strcmp(path, "/") == 0) {
    char target[128];
    const char* host = airprint_http_host(request);
    char hostname[96];
    snprintf(hostname, sizeof(hostname), "%s", host && host[0] ? host : "192.168.4.1");
    if (char* colon = strchr(hostname, ':')) *colon = '\0';
    snprintf(target, sizeof(target), "Location: http://%s:%u/\r\n", hostname, kWebPort);
    airprint_http_send_ex(request, "303 See Other", "text/plain", target, "", 0);
    return true;
  }
  return false;
}

void initialize(void*) {
  Preferences inkPrefs;
  if (inkPrefs.begin("l310-color", true)) {
    uint8_t ink[3];
    if (inkPrefs.getBytesLength("cmy") == 3 && inkPrefs.getBytes("cmy", ink, 3) == 3)
      l310::setInk(ink[0], ink[1], ink[2]);
    inkPrefs.end();
  }
  bool okay = prepareMaintenanceTemplate();
  if (okay) {
    snprintf(printerUuid, sizeof(printerUuid), "f12ac7b0-0000-4000-8000-%012llx",
             static_cast<unsigned long long>(ESP.getEfuseMac() & 0xffffffffffffULL));
    configuration.name = "EPSON L310";
    configuration.make_model = "EPSON L310 Series";
    configuration.uuid = printerUuid;
    configuration.device_id = "MFG:EPSON;MDL:L310 Series;CMD:PWGRaster,URF;CLS:PRINTER;";
    configuration.port = kIppPort;
    configuration.web_port = 0;
    configuration.driver = &l310::rasterDriver;
    configuration.get_status = currentStatus;
    configuration.job_open = openJob;
    configuration.job_info = jobInfo;
    configuration.job_write = writeJob;
    configuration.job_close = closeJob;
    configuration.job_cancel = cancelJob;
    configuration.job_wait = waitJob;
    configuration.http_handler = extraHttp;
    okay = airprint_start(&configuration) == 0;
  }
  xSemaphoreTake(mutex, portMAX_DELAY);
  ready = okay;
  snprintf(serviceError, sizeof(serviceError), "%s",
           okay ? "" : "L310 maintenance asset or IPP startup failed");
  xSemaphoreGive(mutex);
  logf(okay ? "INFO" : "ERROR", "IPP service=%u TCP=%u; fixed auto-photo disabled", okay, kIppPort);
  vTaskDelete(nullptr);
}

struct TemplateSink {
  File file;
  size_t bytes = 0;
};
bool writeTemplate(void* argument, const uint8_t* bytes, size_t length) {
  auto* sink = static_cast<TemplateSink*>(argument);
  if (sink->bytes + length > kMaxMaintenanceFile || sink->file.write(bytes, length) != length) return false;
  sink->bytes += length;
  return true;
}
void yieldTemplate(void*) { vTaskDelay(1); }

void dryTask(void* argument) {
  const bool stress = reinterpret_cast<uintptr_t>(argument) != 0;
  l310::RasterImage image;
  image.context = argument;
  image.width = 2404;
  image.height = 3265;
  image.widthMm = l310::escp2::width * 25.4 / l310::escp2::dpi;
  image.heightMm = l310::escp2::height * 25.4 / l310::escp2::dpi;
  image.readRow = [](void* context, uint8_t* bytes, size_t length, uint32_t row) {
    if (length != 2404 * 3 || row >= 3265) return false;
    for (uint32_t x = 0; x < 2404; ++x)
      l310::rasterTestPixel(x, row, reinterpret_cast<uintptr_t>(context) != 0, bytes + x * 3);
    return true;
  };
  l310::RendererHooks hooks;
  hooks.write = [](void*, const uint8_t*, size_t) { return true; };
  hooks.yield = yieldTemplate;
  hooks.progress = [](void*, uint32_t row, uint32_t) { dryRow.store(row); };
  l310::PhotoRenderResult result;
  const bool okay = l310::renderRaster(image, false, hooks, result);
  xSemaphoreTake(mutex, portMAX_DELAY);
  dryPassed = okay;
  dryStress = stress;
  dryBytes = result.generatedBytes;
  dryCrc = result.outputCrc32;
  dryStackFree = uxTaskGetStackHighWaterMark(nullptr);
  dryElapsedMs = millis() - dryStartedMs;
  snprintf(dryError, sizeof(dryError), "%.*s", int(sizeof(dryError) - 1), result.error);
  xSemaphoreGive(mutex);
  state.endStorage();
  dryRunning.store(false);
  logf(okay ? "INFO" : "ERROR", "Renderer dry stress=%u okay=%u bytes=%llu CRC=%08lx stack=%lu; no USB data",
       stress, okay, static_cast<unsigned long long>(result.generatedBytes),
       static_cast<unsigned long>(result.outputCrc32), static_cast<unsigned long>(dryStackFree));
  vTaskDelete(nullptr);
}
}  // namespace

bool prepareMaintenanceTemplate() {
  MaintenanceStatus current;
  maintenance.snapshot(current);
  if (current.templateReady) return true;
  if (!current.filesystemReady || !state.beginStorage()) return false;
  constexpr const char* temporary = "/l310-built-in-maint.tmp";
  LittleFS.remove(temporary);
  TemplateSink sink;
  sink.file = LittleFS.open(temporary, FILE_WRITE);
  l310::RasterImage image;
  image.width = image.height = 96;
  image.widthMm = image.heightMm = 10;
  image.readRow = [](void*, uint8_t* bytes, size_t length, uint32_t row) {
    if (length != 96 * 3 || row >= 96) return false;
    const uint8_t colors[4][3] = {{0,255,255},{255,0,255},{255,255,0},{0,0,0}};
    for (size_t x = 0; x < 96; ++x) memcpy(bytes + x * 3, colors[(row >= 48 ? 2 : 0) + (x >= 48)], 3);
    return true;
  };
  l310::RendererHooks hooks;
  hooks.context = &sink;
  hooks.write = writeTemplate;
  hooks.yield = yieldTemplate;
  l310::PhotoRenderResult rendered;
  bool okay = sink.file && l310::renderRaster(image, false, hooks, rendered);
  sink.file.flush();
  sink.file.close();
  state.endStorage();
  if (!okay) {
    LittleFS.remove(temporary);
    return false;
  }
  File source = LittleFS.open(temporary, FILE_READ);
  File destination;
  char error[160] = {};
  okay = maintenance.beginUpload(destination, sink.bytes, error, sizeof(error));
  if (okay) {
    uint8_t bytes[1024];
    while (okay && source.available()) {
      const size_t count = source.read(bytes, sizeof(bytes));
      okay = count && destination.write(bytes, count) == count;
      if (okay) maintenance.hashUpload(bytes, count);
      vTaskDelay(1);
    }
    okay = maintenance.finishUpload(destination, okay, error, sizeof(error));
  }
  source.close();
  LittleFS.remove(temporary);
  logf(okay ? "INFO" : "ERROR", "Built-in CMYK maintenance file=%u bytes=%u; no print data sent",
       okay, static_cast<unsigned>(sink.bytes));
  return okay;
}

bool begin() {
  mutex = xSemaphoreCreateMutex();
  if (!mutex) return false;
  return xTaskCreatePinnedToCore(initialize, "l310_init", 32768, nullptr, 1, nullptr, 1) == pdPASS;
}

void tickDiscovery() {
  static bool publishingIpp = false;
  if (!l310::elapsed(millis(), lastDiscoveryAttempt, 5000)) return;
  lastDiscoveryAttempt = millis();
  auto* view = new (std::nothrow) Snapshot;
  if (!view) return;
  state.snapshot(*view);
  const auto& p = view->printer;
  const bool ipp = ready.load() && p.connected &&
      l310::isPhotoTestL310(p.vid, p.pid, p.model, p.interface);
  delete view;
  if (discoveryReady && publishingIpp == ipp) return;
  if (discoveryReady) {
    MDNS.end();
    discoveryReady = false;
  }
  char hostname[32];
  snprintf(hostname, sizeof(hostname), "l310-%04x",
           static_cast<unsigned>((ESP.getEfuseMac() >> 32) & 0xffff));
  if (!MDNS.begin(hostname)) return;
  MDNS.setInstanceName("EPSON L310");
  const bool okay = (!ipp || MDNS.addService("ipp", "tcp", kIppPort)) &&
      (!ipp || MDNS.addService("pdl-datastream", "tcp", kRawPort)) &&
      MDNS.addService("http", "tcp", kWebPort);
  if (!okay) {
    MDNS.end();
    return;
  }
  if (ipp) {
  MDNS.addServiceTxt("ipp", "tcp", "txtvers", "1");
  MDNS.addServiceTxt("ipp", "tcp", "qtotal", "1");
  MDNS.addServiceTxt("ipp", "tcp", "rp", "ipp/print");
  MDNS.addServiceTxt("ipp", "tcp", "ty", "EPSON L310 Series");
  MDNS.addServiceTxt("ipp", "tcp", "pdl",
                    "application/octet-stream,image/urf,image/pwg-raster,application/vnd.cups-raw");
  MDNS.addServiceTxt("ipp", "tcp", "URF", "V1.4,CP1,W8,SRGB24,RS300-600,MT1,PQ3-4-5");
  MDNS.addServiceTxt("ipp", "tcp", "Color", "T");
  MDNS.addServiceTxt("ipp", "tcp", "Duplex", "F");
  MDNS.addServiceTxt("ipp", "tcp", "UUID", static_cast<const char*>(printerUuid));
  }
  MDNS.addServiceTxt("http", "tcp", "path", "/");
  publishingIpp = ipp;
  discoveryReady = true;
  logf("INFO", "DNS-SD RAW/WebUI IPP=%u hostname=%s.local", ipp, hostname);
}

bool requestDryRun(bool stress) {
  if (!ready.load() || dryRunning.exchange(true)) return false;
  if (!state.beginStorage()) {
    dryRunning.store(false);
    return false;
  }
  xSemaphoreTake(mutex, portMAX_DELAY);
  dryStress = stress;
  dryPassed = false;
  dryStartedMs = millis();
  dryElapsedMs = 0;
  dryRow.store(0);
  xSemaphoreGive(mutex);
  if (xTaskCreatePinnedToCore(dryTask, "l310_dry", 32768,
                            reinterpret_cast<void*>(uintptr_t(stress)), 1, nullptr, 1) != pdPASS) {
    state.endStorage();
    dryRunning.store(false);
    return false;
  }
  return true;
}

cJSON* json() {
  auto* view = new (std::nothrow) Snapshot;
  cJSON* body = cJSON_CreateObject();
  if (!view || !body) {
    delete view;
    cJSON_Delete(body);
    return nullptr;
  }
  state.snapshot(*view);
  xSemaphoreTake(mutex, portMAX_DELAY);
  cJSON_AddBoolToObject(body, "ready", ready);
  const auto& p = view->printer;
  cJSON_AddBoolToObject(body, "unsupportedPrinter", p.connected &&
      !l310::isPhotoTestL310(p.vid, p.pid, p.model, p.interface));
  uint8_t ink[3];
  l310::readInk(ink);
  cJSON* levels = cJSON_AddArrayToObject(body, "ink");
  for (auto level : ink) cJSON_AddItemToArray(levels, cJSON_CreateNumber(level));
  cJSON_AddStringToObject(body, "error", serviceError);
  cJSON* dry = cJSON_AddObjectToObject(body, "dryRun");
  cJSON_AddBoolToObject(dry, "running", dryRunning.load());
  cJSON_AddBoolToObject(dry, "passed", dryPassed);
  cJSON_AddBoolToObject(dry, "stress", dryStress);
  cJSON_AddNumberToObject(dry, "bytes", static_cast<double>(dryBytes));
  cJSON_AddNumberToObject(dry, "crc32", dryCrc);
  cJSON_AddNumberToObject(dry, "stackFree", dryStackFree);
  cJSON_AddStringToObject(dry, "error", dryError);
  cJSON_AddNumberToObject(dry, "elapsedMs", dryRunning.load() ? millis() - dryStartedMs : dryElapsedMs);
  cJSON_AddNumberToObject(dry, "row", dryRow.load());
  cJSON_AddNumberToObject(dry, "rows", 3265);
  xSemaphoreGive(mutex);
  cJSON_AddStringToObject(body, "firmware", kFirmwareVersion);
  cJSON_AddNumberToObject(body, "uptimeMs", millis());
  cJSON_AddNumberToObject(body, "resetReason", esp_reset_reason());
  cJSON_AddNumberToObject(body, "ippPort", kIppPort);
  cJSON_AddNumberToObject(body, "rawPort", kRawPort);
  cJSON_AddNumberToObject(body, "webPort", kWebPort);
  cJSON_AddStringToObject(body, "apSsid", view->settings.ssid);
  cJSON_AddStringToObject(body, "apIp", view->apIp);
  cJSON_AddBoolToObject(body, "apReady", view->apReady);
  cJSON_AddBoolToObject(body, "stationConnected", view->station.connected);
  cJSON_AddStringToObject(body, "stationIp", view->station.ip);
  cJSON_AddBoolToObject(body, "printerConnected", view->printer.connected);
  cJSON_AddBoolToObject(body, "printerReady", view->printer.ready);
  cJSON_AddBoolToObject(body, "active", view->active);
  cJSON_AddBoolToObject(body, "networkBusy", view->networkBusy);
  cJSON_AddNumberToObject(body, "totalJobs", view->totalJobs);
  MaintenanceStatus maint;
  maintenance.snapshot(maint);
  cJSON_AddBoolToObject(body, "maintenanceReady", maint.templateReady);
  cJSON_AddNumberToObject(body, "maintenanceBytes", maint.templateBytes);
  cJSON_AddStringToObject(body, "maintenanceSha256", maint.sha256);
  cJSON_AddBoolToObject(body, "autoPhoto", false);
  cJSON_AddBoolToObject(body, "discovery", discoveryReady);
  cJSON_AddNumberToObject(body, "outputDpi", 360);
  cJSON_AddNumberToObject(body, "defaultInputDpi", 300);
  cJSON_AddStringToObject(body, "renderer", "L310 ESC/P2 360 dpi, Bayer 8x8; native RAW bypass");
  cJSON_AddStringToObject(body, "formats", "image/urf,image/pwg-raster,application/vnd.cups-raw");
  cJSON_AddStringToObject(body, "colourCalibration", "K-only neutrals; CMY gains; paper calibration pending");
  cJSON_AddNumberToObject(body, "freeHeap", ESP.getFreeHeap());
  cJSON_AddNumberToObject(body, "freePsram", ESP.getFreePsram());
  cJSON_AddNumberToObject(body, "largestFreePsram", heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  cJSON_AddNumberToObject(body, "largestFreeInternal", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  cJSON_AddNumberToObject(body, "minimumFreePsram", heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
  cJSON_AddNumberToObject(body, "taskStackFree", uxTaskGetStackHighWaterMark(nullptr));
  delete view;
  return body;
}

void printReport() {
  cJSON* report = json();
  char* text = report ? cJSON_PrintUnformatted(report) : nullptr;
  Serial.println("\r\nBEGIN_L310_PRODUCTION_JSON");
  Serial.println(text ? text : "{}");
  Serial.println("END_L310_PRODUCTION_JSON\r\n");
  cJSON_free(text);
  cJSON_Delete(report);
}
}  // namespace raster_print
}  // namespace app
#endif
