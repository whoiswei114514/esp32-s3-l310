#include "services.h"
#include "state.h"
#include "maintenance.h"
#include "probe.h"
#include "runtime_diagnostics.h"
#include "network.h"
#include "photo_test.h"
#if APP_PRODUCTION
#include "firmware_ota.h"
#include "ota_image_core.h"
#include "raster_print.h"
#include "raster_driver.h"
#include <Preferences.h>
#include "persistent_log.h"
#include "quiet_hours.h"
#include "quiet_hours_core.h"
#include <WiFi.h>
#endif

#include <new>
#include <ctype.h>
#include <string.h>
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_arduino_version.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/tcp.h"

namespace app {
namespace {
extern const uint8_t htmlStart[] asm("_binary_web_index_html_start");
extern const uint8_t htmlEnd[] asm("_binary_web_index_html_end");
extern const uint8_t cssStart[] asm("_binary_web_app_css_start");
extern const uint8_t cssEnd[] asm("_binary_web_app_css_end");
extern const uint8_t jsStart[] asm("_binary_web_app_js_start");
extern const uint8_t jsEnd[] asm("_binary_web_app_js_end");
extern const uint8_t iconsStart[] asm("_binary_web_icons_js_start");
extern const uint8_t iconsEnd[] asm("_binary_web_icons_js_end");
extern const uint8_t patternStart[] asm("_binary_web_pattern_png_start");
extern const uint8_t patternEnd[] asm("_binary_web_pattern_png_end");
extern const uint8_t printStart[] asm("_binary_web_print_js_start");
extern const uint8_t printEnd[] asm("_binary_web_print_js_end");
extern const uint8_t urfStart[] asm("_binary_web_urf_js_start");
extern const uint8_t urfEnd[] asm("_binary_web_urf_js_end");
#if APP_PHOTO_TEST
extern const uint8_t photoStart[] asm("_binary_web_photo_test_png_start");
extern const uint8_t photoEnd[] asm("_binary_web_photo_test_png_end");
#endif
char csrfToken[17] = {};

void peerAddress(int descriptor, char* address, size_t capacity) {
  sockaddr_storage peer = {};
  socklen_t length = sizeof(peer);
  snprintf(address, capacity, "?");
  if (getpeername(descriptor, reinterpret_cast<sockaddr*>(&peer), &length) != 0) return;
  if (peer.ss_family == AF_INET) {
    const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(&peer);
    inet_ntop(AF_INET, &ipv4->sin_addr, address, capacity);
  } else if (peer.ss_family == AF_INET6) {
    const auto* ipv6 = reinterpret_cast<const sockaddr_in6*>(&peer);
    inet_ntop(AF_INET6, &ipv6->sin6_addr, address, capacity);
  }
}

esp_err_t socketOpened(httpd_handle_t, int descriptor) {
  const int enabled = 1;
  setsockopt(descriptor, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled));
  if (kProbeOnly) {
    char address[INET6_ADDRSTRLEN];
    peerAddress(descriptor, address, sizeof(address));
    logf("INFO", "HTTP TCP accepted peer=%s fd=%d", address, descriptor);
  }
  return ESP_OK;
}

esp_err_t finishResponse(httpd_req_t* request, esp_err_t sent) {
  if (sent == ESP_OK) {
    const esp_err_t closed = httpd_sess_trigger_close(request->handle, httpd_req_to_sockfd(request));
    if (closed != ESP_OK) logf("WARN", "HTTP close scheduling: %s", esp_err_to_name(closed));
  }
  return sent;
}

esp_err_t responseJson(httpd_req_t* request, cJSON* object) {
  if (!object) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON allocation failed");
  char* text = cJSON_PrintUnformatted(object);
  cJSON_Delete(object);
  if (!text) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON encoding failed");
  httpd_resp_set_type(request, "application/json; charset=utf-8");
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
  httpd_resp_set_hdr(request, "Connection", "close");
  const esp_err_t result = httpd_resp_send(request, text, HTTPD_RESP_USE_STRLEN);
  cJSON_free(text);
  return finishResponse(request, result);
}

esp_err_t message(httpd_req_t* request, const char* status, const char* text) {
  httpd_resp_set_status(request, status);
  cJSON* body = cJSON_CreateObject();
  cJSON_AddStringToObject(body, "message", text);
  return responseJson(request, body);
}

bool allowedAction(httpd_req_t* request) {
  char token[32] = {};
  return httpd_req_get_hdr_value_str(request, "X-L310-Token", token, sizeof(token)) == ESP_OK &&
         strlen(token) == strlen(csrfToken) && strcmp(token, csrfToken) == 0;
}

cJSON* readJson(httpd_req_t* request) {
  char type[80] = {};
  if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
      strncmp(type, "application/json", 16) != 0 ||
      request->content_len <= 0 || request->content_len > 512) return nullptr;
  char body[513];
  size_t received = 0;
  while (received < request->content_len) {
    const int count = httpd_req_recv(request, body + received, request->content_len - received);
    if (count <= 0) return nullptr;
    received += count;
  }
  body[received] = '\0';
  return cJSON_ParseWithLength(body, received + 1);
}

cJSON* jobJson(const Job& job) {
  cJSON* object = cJSON_CreateObject();
  cJSON_AddNumberToObject(object, "id", job.id);
  cJSON_AddStringToObject(object, "phase", phaseName(job.phase));
  cJSON_AddStringToObject(object, "source", job.source == JobSource::Maintenance ? "maintenance" :
                          job.source == JobSource::PhotoTest ? "photo" :
                          job.source == JobSource::Ipp ? "ipp" : "tcp");
  cJSON_AddStringToObject(object, "peer", job.peer);
  cJSON_AddStringToObject(object, "reason", job.reason);
  cJSON_AddNumberToObject(object, "received", static_cast<double>(job.received));
  cJSON_AddNumberToObject(object, "forwarded", static_cast<double>(job.forwarded));
  cJSON_AddNumberToObject(object, "replied", static_cast<double>(job.replied));
  cJSON_AddNumberToObject(object, "startedMs", job.startedMs);
  cJSON_AddNumberToObject(object, "endedMs", job.endedMs);
  cJSON_AddNumberToObject(object, "usbOutWaitMs", static_cast<double>(job.usbOutWaitMs));
  cJSON_AddNumberToObject(object, "usbOutMaxMs", job.usbOutMaxMs);
  cJSON_AddNumberToObject(object, "usbOutTransfers", job.usbOutTransfers);
  cJSON_AddNumberToObject(object, "usbReplyBytes", static_cast<double>(job.usbReplyBytes));
  cJSON_AddNumberToObject(object, "usbInTransfers", job.usbInTransfers);
  cJSON_AddBoolToObject(object, "quietConfirmed", job.quietConfirmed);
  return object;
}

esp_err_t statusHandler(httpd_req_t* request) {
  // Snapshot 较大，不能放进 HTTP 服务的有限栈空间。
  auto* view = new (std::nothrow) Snapshot;
  if (!view) return message(request, "503 Service Unavailable", "内存不足");
  state.snapshot(*view);
  MaintenanceStatus maint;
  maintenance.snapshot(maint);
  cJSON* body = cJSON_CreateObject();
  if (!body) {
    delete view;
    return message(request, "503 Service Unavailable", "内存不足");
  }
  cJSON_AddStringToObject(body, "token", csrfToken);
  cJSON* network = cJSON_AddObjectToObject(body, "network");
  cJSON_AddStringToObject(network, "ssid", view->settings.ssid);
  cJSON_AddStringToObject(network, "ip", view->apIp);
  cJSON_AddNumberToObject(network, "channel", view->settings.channel);
  if (kProbeOnly) cJSON_AddNullToObject(network, "rawPort");
  else cJSON_AddNumberToObject(network, "rawPort", kRawPort);
  cJSON_AddNumberToObject(network, "webPort", kWebPort);
#if APP_PRODUCTION
  cJSON_AddNumberToObject(network, "ippPort", kIppPort);
#endif
  cJSON_AddNumberToObject(network, "stations", view->stations);
  cJSON_AddBoolToObject(network, "ready", view->networkReady());
  cJSON_AddBoolToObject(network, "apReady", view->apReady);
#if APP_PRODUCTION
  cJSON_AddItemToObject(network, "sta", app::network::stationJson(view->station));
  cJSON_AddItemToObject(body, "printing", raster_print::json());
  cJSON_AddItemToObject(body, "ota", firmware_ota::json());
  cJSON_AddItemToObject(body, "logging", persistent_log::json());
  cJSON_AddItemToObject(body, "quietHours", quiet_hours::json());
#endif
  cJSON_AddBoolToObject(network, "open", false);
  cJSON_AddStringToObject(network, "security", "WPA2-PSK");
  cJSON* printer = cJSON_AddObjectToObject(body, "printer");
  cJSON_AddBoolToObject(printer, "hostReady", view->printer.hostReady);
  cJSON_AddBoolToObject(printer, "connected", view->printer.connected);
  cJSON_AddBoolToObject(printer, "ready", view->printer.ready);
  cJSON_AddBoolToObject(printer, "fault", view->printer.fault);
  cJSON_AddBoolToObject(printer, "idTruncated", view->printer.idTruncated);
  cJSON_AddStringToObject(printer, "model", view->printer.model);
  cJSON_AddStringToObject(printer, "commands", view->printer.commands);
  cJSON_AddStringToObject(printer, "deviceId", view->printer.deviceId);
  cJSON_AddStringToObject(printer, "error", view->printer.error);
  cJSON_AddItemToObject(printer, "controller", usbControllerJson(view->printer));
  char hex[16];
  snprintf(hex, sizeof(hex), "%04X", view->printer.vid);
  cJSON_AddStringToObject(printer, "vid", hex);
  snprintf(hex, sizeof(hex), "%04X", view->printer.pid);
  cJSON_AddStringToObject(printer, "pid", hex);
  cJSON_AddNumberToObject(printer, "interface", view->printer.interface.number);
  cJSON_AddNumberToObject(printer, "protocol", view->printer.interface.protocol);
  cJSON_AddNumberToObject(printer, "maxPacket", view->printer.interface.outMaxPacket);
  snprintf(hex, sizeof(hex), "0x%02X", view->printer.interface.outAddress);
  cJSON_AddStringToObject(printer, "outEndpoint", hex);
  snprintf(hex, sizeof(hex), "0x%02X", view->printer.interface.inAddress);
  cJSON_AddStringToObject(printer, "inEndpoint", hex);
  cJSON* port = cJSON_AddObjectToObject(printer, "status");
  const auto bits = l310::decodePortStatus(view->printer.portBits);
  const bool fresh = view->printer.connected && view->printer.statusValid &&
                     !l310::elapsed(millis(), view->printer.statusMs, kStatusFreshMs);
  cJSON_AddBoolToObject(port, "fresh", fresh);
  cJSON_AddBoolToObject(port, "unsupported", view->printer.statusUnsupported);
  cJSON_AddBoolToObject(port, "paperEmpty", bits.paperEmpty);
  cJSON_AddBoolToObject(port, "selected", bits.selected);
  cJSON_AddBoolToObject(port, "noError", bits.noError);
  snprintf(hex, sizeof(hex), "0x%02X", view->printer.portBits);
  cJSON_AddStringToObject(port, "raw", hex);
  cJSON_AddNullToObject(port, "inkLevels");
  cJSON_AddNullToObject(port, "paperJam");
  cJSON* job = jobJson(view->job);
  cJSON_AddItemToObject(body, "job", job);
  cJSON_AddBoolToObject(job, "active", view->active);
  cJSON_AddBoolToObject(job, "recoveryRequired", view->recoveryRequired);
  cJSON_AddNumberToObject(job, "recoveryTimeoutMs", kRecoveryIdleMs);
  cJSON_AddNumberToObject(job, "recoveryRemainingMs", view->recoveryRemainingMs);
  cJSON_AddBoolToObject(job, "recoveryCounting", view->recoveryCounting);
  cJSON_AddNumberToObject(job, "recoveryAutoReleases", view->recoveryAutoReleases);
  cJSON_AddBoolToObject(job, "outBusy", view->outBusy);
  cJSON_AddNumberToObject(job, "queued", view->queued);
  cJSON_AddNumberToObject(job, "capacity", view->capacity);
  cJSON* history = cJSON_AddArrayToObject(body, "history");
  for (size_t i = 0; i < view->historyCount; ++i) cJSON_AddItemToArray(history, jobJson(view->history[i]));
  cJSON* logs = cJSON_AddArrayToObject(body, "logs");
  for (size_t i = 0; i < view->logCount; ++i) {
    cJSON* entry = cJSON_CreateObject();
    cJSON_AddNumberToObject(entry, "ms", view->logs[i].ms);
    cJSON_AddStringToObject(entry, "level", view->logs[i].level);
    cJSON_AddStringToObject(entry, "text", view->logs[i].text);
    cJSON_AddItemToArray(logs, entry);
  }
  const uint64_t uptime = esp_timer_get_time() / 1000ULL;
#if APP_PRODUCTION
  const uint64_t idle = view->active ? 0 : maint.timer.idleMs;
#else
  const uint64_t idle = view->active ? 0 : uptime - view->lastActivityMs;
#endif
  const uint64_t period = maint.idleHours * 3600000ULL;
  cJSON* maintenanceJson = cJSON_AddObjectToObject(body, "maintenance");
  cJSON_AddBoolToObject(maintenanceJson, "enabled", maint.enabled);
  cJSON_AddBoolToObject(maintenanceJson, "filesystemReady", maint.filesystemReady);
  cJSON_AddBoolToObject(maintenanceJson, "templateReady", maint.templateReady);
  cJSON_AddBoolToObject(maintenanceJson, "uploading", maint.uploading);
  cJSON_AddNumberToObject(maintenanceJson, "idleHours", maint.idleHours);
  cJSON_AddNumberToObject(maintenanceJson, "idleMs", static_cast<double>(idle));
  cJSON_AddNumberToObject(maintenanceJson, "remainingMs", static_cast<double>(idle >= period ? 0 : period - idle));
#if APP_PRODUCTION
  const char* timerState = maint.timer.clock == l310::MaintenanceClock::Ready ? "ready" :
      maint.timer.clock == l310::MaintenanceClock::Saving ? "saving" : "waiting-clock";
  cJSON_AddStringToObject(maintenanceJson, "timerState", timerState);
  cJSON_AddNumberToObject(maintenanceJson, "lastActivityEpochMs", static_cast<double>(maint.timer.activityUtcMs));
#endif
  cJSON_AddNumberToObject(maintenanceJson, "templateBytes", maint.templateBytes);
  cJSON_AddStringToObject(maintenanceJson, "sha256", maint.sha256);
  cJSON_AddStringToObject(maintenanceJson, "message", maint.message);
  cJSON* system = cJSON_AddObjectToObject(body, "system");
  cJSON_AddNumberToObject(system, "uptimeMs", static_cast<double>(uptime));
  cJSON_AddNumberToObject(system, "internalFree", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  cJSON_AddNumberToObject(system, "psramBytes", ESP.getPsramSize());
  cJSON_AddNumberToObject(system, "flashBytes", ESP.getFlashChipSize());
  cJSON_AddNumberToObject(system, "totalJobs", view->totalJobs);
  cJSON_AddNumberToObject(system, "totalFailures", view->totalFailures);
  cJSON_AddBoolToObject(system, "storageBusy", view->storageBusy);
  cJSON_AddBoolToObject(system, "networkBusy", view->networkBusy);
  cJSON_AddBoolToObject(system, "configPending", view->configPending || view->rebootPending);
  cJSON_AddBoolToObject(system, "rebootPending", view->rebootPending);
  cJSON_AddBoolToObject(system, "logExporting", view->logExporting);
  cJSON_AddBoolToObject(system, "probeOnly", kProbeOnly);
  cJSON_AddBoolToObject(system, "photoTest", kPhotoTest);
  cJSON_AddBoolToObject(system, "production", kProduction);
  cJSON_AddStringToObject(system, "firmware", kFirmwareVersion);
  cJSON_AddItemToObject(body, "probe", probe.json());
  char arduinoVersion[24];
  snprintf(arduinoVersion, sizeof(arduinoVersion), "%d.%d.%d",
           ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  cJSON_AddStringToObject(system, "arduino", arduinoVersion);
  cJSON_AddStringToObject(system, "idf", esp_get_idf_version());
  delete view;
  return responseJson(request, body);
}

esp_err_t assetHandler(httpd_req_t* request) {
  const uint8_t* start = htmlStart;
  const uint8_t* end = htmlEnd;
  const char* type = "text/html; charset=utf-8";
  if (strcmp(request->uri, "/") == 0 && kProbeOnly) {
    char address[INET6_ADDRSTRLEN];
    peerAddress(httpd_req_to_sockfd(request), address, sizeof(address));
    logf("INFO", "HTTP GET / peer=%s", address);
  }
  if (strcmp(request->uri, "/app.css") == 0) {
    start = cssStart; end = cssEnd; type = "text/css; charset=utf-8";
  } else if (strcmp(request->uri, "/app.js") == 0) {
    start = jsStart; end = jsEnd; type = "application/javascript; charset=utf-8";
  } else if (strcmp(request->uri, "/icons.js") == 0) {
    start = iconsStart; end = iconsEnd; type = "application/javascript; charset=utf-8";
  } else if (strcmp(request->uri, "/pattern.png") == 0) {
    start = patternStart; end = patternEnd; type = "image/png";
  } else if (strcmp(request->uri, "/print.js") == 0) {
    start = printStart; end = printEnd; type = "application/javascript; charset=utf-8";
  } else if (strcmp(request->uri, "/urf.js") == 0) {
    start = urfStart; end = urfEnd; type = "application/javascript; charset=utf-8";
#if APP_PHOTO_TEST
  } else if (strcmp(request->uri, "/photo-test.png") == 0) {
    start = photoStart; end = photoEnd; type = "image/png";
#endif
  }
  httpd_resp_set_type(request, type);
  httpd_resp_set_hdr(request, "Cache-Control", "no-cache");
  httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
  httpd_resp_set_hdr(request, "Connection", "close");
#if APP_PRODUCTION
  char policy[512];
  char host[96] = {};
  httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host));
  if (char* colon = strchr(host, ':')) *colon = '\0';
  bool validHost = host[0] != '\0';
  for (const unsigned char* c = reinterpret_cast<const unsigned char*>(host); *c; ++c) {
    if (!(isalnum(*c) || *c == '-' || *c == '.')) validHost = false;
  }
  snprintf(policy, sizeof(policy),
           "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' blob:; "
           "connect-src 'self' http://%s:%u; base-uri 'none'; frame-ancestors 'none'; form-action 'self'",
           validHost ? host : "192.168.4.1", kIppPort);
  httpd_resp_set_hdr(request, "Content-Security-Policy", policy);
#else
  httpd_resp_set_hdr(request, "Content-Security-Policy",
                     "default-src 'self'; script-src 'self'; style-src 'self'; "
                     "img-src 'self'; connect-src 'self'; base-uri 'none'; "
                     "frame-ancestors 'none'; form-action 'self'");
#endif
  return finishResponse(request, httpd_resp_send(request, reinterpret_cast<const char*>(start), end - start));
}

#if APP_PRODUCTION
cJSON* debugJson() {
  cJSON* result = cJSON_CreateObject();
  auto* view = new (std::nothrow) Snapshot;
  if (!result || !view) {
    cJSON_Delete(result);
    delete view;
    return nullptr;
  }
  state.snapshot(*view);
  cJSON_AddStringToObject(result, "apiVersion", "1");
  cJSON_AddStringToObject(result, "firmware", kFirmwareVersion);
  cJSON_AddNumberToObject(result, "uptimeMs", static_cast<double>(esp_timer_get_time() / 1000ULL));
  cJSON_AddItemToObject(result, "time", quiet_hours::json());
  cJSON_AddItemToObject(result, "job", jobJson(view->job));
  cJSON_AddBoolToObject(result, "active", view->active);
  cJSON_AddBoolToObject(result, "recoveryRequired", view->recoveryRequired);
  cJSON_AddNumberToObject(result, "queueBytes", view->queued);
  cJSON_AddNumberToObject(result, "queueCapacity", view->capacity);
  cJSON_AddItemToObject(result, "usb", usbControllerJson(view->printer));
  cJSON_AddItemToObject(result, "logging", persistent_log::json());
  cJSON_AddNumberToObject(result, "freeHeap", ESP.getFreeHeap());
  cJSON_AddNumberToObject(result, "freePsram", ESP.getFreePsram());
  cJSON* commands = cJSON_AddArrayToObject(result, "commands");
  for (const char* name : {"snapshot", "time-preview", "time-sync"})
    cJSON_AddItemToArray(commands, cJSON_CreateString(name));
  delete view;
  return result;
}

esp_err_t debugHandler(httpd_req_t* request) { return responseJson(request, debugJson()); }

uint32_t requestedJobId(const cJSON* body) {
  const cJSON* id = cJSON_GetObjectItemCaseSensitive(body, "id");
  if (!cJSON_IsNumber(id) || id->valuedouble < 1 || id->valuedouble > UINT32_MAX) return 0;
  const uint32_t value = static_cast<uint32_t>(id->valuedouble);
  return value == id->valuedouble ? value : 0;
}
#endif

esp_err_t actionHandler(httpd_req_t* request) {
  // 此随机值只防止跨站伪造请求，不是登录认证；热点用户仍可直接操作。
  if (!allowedAction(request)) return message(request, "403 Forbidden", "请先刷新设备页面");
  if (kProbeOnly && strcmp(request->uri, "/api/network") != 0 &&
      strcmp(request->uri, "/api/reboot") != 0) {
    return message(request, "403 Forbidden", "USB 探针模式禁止打印和模板操作");
  }
  cJSON* body = readJson(request);
  if (!body) return message(request, "400 Bad Request", "需要有效的 application/json 请求");
  // Explicit browser actions count as activity; status/debug GET polling does not.
  state.noteUserActivity();
  esp_err_t result;
  if (strcmp(request->uri, "/api/network") == 0) {
    const cJSON* ssid = cJSON_GetObjectItemCaseSensitive(body, "ssid");
    const cJSON* channel = cJSON_GetObjectItemCaseSensitive(body, "channel");
    const cJSON* password = cJSON_GetObjectItemCaseSensitive(body, "password");
    const bool changePassword = cJSON_IsString(password) && password->valuestring &&
                                password->valuestring[0];
    bool valid = cJSON_IsString(ssid) && ssid->valuestring &&
                 strlen(ssid->valuestring) >= 1 && strlen(ssid->valuestring) <= 32 &&
                 cJSON_IsNumber(channel) && channel->valueint >= 1 && channel->valueint <= 11 &&
                 channel->valuedouble == channel->valueint;
    if (password && !cJSON_IsString(password)) valid = false;
    if (changePassword && !validApPassword(password->valuestring)) valid = false;
    if (valid) {
      for (const unsigned char* text = reinterpret_cast<const unsigned char*>(ssid->valuestring); *text; ++text) {
        if (*text < 32 || *text == 127) valid = false;
      }
    }
    if (!valid) {
      result = message(request, "400 Bad Request",
                       "热点名称须为 1-32 字节，信道须为 1-11；新密码须为 8-63 个 ASCII 字符");
    } else {
      auto* view = new (std::nothrow) Snapshot;
      if (!view) {
        cJSON_Delete(body);
        return message(request, "503 Service Unavailable", "内存不足");
      }
      state.snapshot(*view);
      ApSettings settings = view->settings;
      delete view;
      snprintf(settings.ssid, sizeof(settings.ssid), "%s", ssid->valuestring);
      settings.channel = channel->valueint;
      if (changePassword) {
        snprintf(settings.password, sizeof(settings.password), "%s", password->valuestring);
      }
      result = state.scheduleSettings(settings)
          ? message(request, "200 OK", "热点设置已排队保存，热点即将重启")
          : message(request, "409 Conflict", "任务忙，暂时不能更改热点");
    }
#if APP_PRODUCTION
  } else if (strcmp(request->uri, "/api/renderer/ink") == 0) {
    const auto* values = cJSON_GetObjectItemCaseSensitive(body, "ink");
    uint8_t levels[3] = {};
    bool valid = cJSON_IsArray(values) && cJSON_GetArraySize(values) == 3;
    for (int i = 0; valid && i < 3; ++i) {
      const auto* v = cJSON_GetArrayItem(values, i);
      valid = cJSON_IsNumber(v) && v->valuedouble == v->valueint &&
          v->valueint >= 70 && v->valueint <= 120;
      if (valid) levels[i] = v->valueint;
    }
    if (!valid) result = message(request, "400 Bad Request", "三色墨量须为 70–120 的整数");
    else if (!state.beginStorage()) result = message(request, "409 Conflict", "请在设备空闲时保存");
    else {
      Preferences prefs;
      const bool opened = prefs.begin("l310-color", false);
      const bool saved = opened && prefs.putBytes("cmy", levels, 3) == 3;
      if (opened) prefs.end();
      if (saved) l310::setInk(levels[0], levels[1], levels[2]);
      state.endStorage();
      result = saved ? message(request, "200 OK", "已保存彩色墨量")
                     : message(request, "500 Internal Server Error", "墨量保存失败");
    }
  } else if (strcmp(request->uri, "/api/quiet/schedule") == 0) {
    const auto* enabled = cJSON_GetObjectItemCaseSensitive(body, "enabled");
    const auto number = [&](const char* key, int maximum) {
      const auto* v = cJSON_GetObjectItemCaseSensitive(body, key);
      return cJSON_IsNumber(v) && v->valuedouble == v->valueint &&
          v->valueint >= 0 && v->valueint <= maximum ? v->valueint : -1;
    };
    l310::WeeklySchedule next;
    next.enabled = cJSON_IsTrue(enabled);
    next.days = number("days", 127);
    next.start = number("start", 1439);
    next.end = number("end", 2879);
    if (!cJSON_IsBool(enabled) || !next.valid()) {
      result = message(request, "400 Bad Request", "请检查星期和时段，时长须大于 0 且不超过 24 小时");
    } else {
      result = quiet_hours::save(next)
          ? message(request, "200 OK", "已保存每周打印限制")
          : message(request, "409 Conflict", "设备忙或保存失败，请在空闲时重试");
    }
  } else if (strcmp(request->uri, "/api/quiet/challenge") == 0) {
    const uint32_t id = requestedJobId(body);
    uint64_t nonce = (uint64_t(esp_random()) << 32) | esp_random();
    if (!nonce) nonce = 1;
    if (!id) result = message(request, "400 Bad Request", "需要有效任务 id");
    else if (!state.heldChallenge(id, nonce)) result = message(request, "409 Conflict", "任务不再等待确认");
    else {
      char text[17];
      snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(nonce));
      cJSON* answer = cJSON_CreateObject();
      cJSON_AddNumberToObject(answer, "id", id);
      cJSON_AddStringToObject(answer, "nonce", text);
      cJSON_AddNumberToObject(answer, "expiresInMs", l310::kConfirmationMs);
      result = responseJson(request, answer);
    }
  } else if (strcmp(request->uri, "/api/quiet/confirm") == 0) {
    const uint32_t id = requestedJobId(body);
    const cJSON* nonce = cJSON_GetObjectItemCaseSensitive(body, "nonce");
    const cJSON* confirmed = cJSON_GetObjectItemCaseSensitive(body, "confirmed");
    if (!id || !cJSON_IsString(nonce) || !nonce->valuestring ||
        strlen(nonce->valuestring) != 16 ||
        strspn(nonce->valuestring, "0123456789abcdef") != 16 || !cJSON_IsTrue(confirmed)) {
      result = message(request, "400 Bad Request", "需要任务 id、确认挑战和明确的二次确认");
    } else {
      const uint64_t value = strtoull(nonce->valuestring, nullptr, 16);
      const bool released = state.confirmHeld(id, value);
      if (released) logf("WARN", "Browser confirmed quiet-hours job #%lu", static_cast<unsigned long>(id));
      result = released ? message(request, "200 OK", "已放行当前任务，后续任务按设定时段处理")
                        : message(request, "409 Conflict", "确认已失效或任务已改变，请重新确认");
    }
  } else if (strcmp(request->uri, "/api/debug") == 0) {
    const cJSON* command = cJSON_GetObjectItemCaseSensitive(body, "command");
    if (!cJSON_IsString(command) || !command->valuestring) {
      result = message(request, "400 Bad Request", "需要调试 command");
    } else if (strcmp(command->valuestring, "snapshot") == 0) {
      result = responseJson(request, debugJson());
    } else if (strcmp(command->valuestring, "time-sync") == 0) {
      result = quiet_hours::requestSync() ? message(request, "202 Accepted", "已请求联网校时")
          : message(request, "409 Conflict", "内网未连接或校时请求过于频繁");
    } else if (strcmp(command->valuestring, "time-preview") == 0) {
      const cJSON* hour = cJSON_GetObjectItemCaseSensitive(body, "hour");
      const cJSON* minute = cJSON_GetObjectItemCaseSensitive(body, "minute");
      const cJSON* weekday = cJSON_GetObjectItemCaseSensitive(body, "weekday");
      unsigned day = cJSON_IsNumber(weekday) ? weekday->valueint : 0;
      bool blocked = false;
      if (weekday && (!cJSON_IsNumber(weekday) || weekday->valuedouble != weekday->valueint ||
                      day < 1 || day > 7)) {
        result = message(request, "400 Bad Request", "weekday 须为 1 至 7 的整数");
      } else if (!cJSON_IsNumber(hour) || !cJSON_IsNumber(minute) ||
          hour->valuedouble != hour->valueint || minute->valuedouble != minute->valueint ||
          hour->valueint < 0 || hour->valueint > 23 || minute->valueint < 0 || minute->valueint > 59) {
        result = message(request, "400 Bad Request", "hour 须为 0-23，minute 须为 0-59 的整数");
      } else if (!quiet_hours::preview(day, hour->valueint * 60 + minute->valueint, blocked)) {
        result = message(request, "409 Conflict", "请先选择预演星期");
      } else {
        cJSON* answer = cJSON_CreateObject();
        cJSON_AddBoolToObject(answer, "previewOnly", true);
        cJSON_AddStringToObject(answer, "timezone", "Asia/Shanghai");
        cJSON_AddNumberToObject(answer, "hour", hour->valueint);
        cJSON_AddNumberToObject(answer, "minute", minute->valueint);
        cJSON_AddNumberToObject(answer, "weekday", day);
        cJSON_AddBoolToObject(answer, "requiresConfirmation", blocked);
        cJSON_AddStringToObject(answer, "otherwise", "queue-at-sender");
        result = responseJson(request, answer);
      }
    } else result = message(request, "400 Bad Request", "不支持的调试命令");
  } else if (strcmp(request->uri, "/api/wifi") == 0) {
    const cJSON* ssid = cJSON_GetObjectItemCaseSensitive(body, "ssid");
    const cJSON* password = cJSON_GetObjectItemCaseSensitive(body, "password");
    const cJSON* enabled = cJSON_GetObjectItemCaseSensitive(body, "enabled");
    const cJSON* open = cJSON_GetObjectItemCaseSensitive(body, "open");
    char error[160] = {};
    if (!cJSON_IsBool(enabled) || !cJSON_IsBool(open) ||
        (cJSON_IsTrue(enabled) && (!cJSON_IsString(ssid) || !cJSON_IsString(password)))) {
      result = message(request, "400 Bad Request", "需要 Wi-Fi 名称、密码及启用状态");
    } else {
      result = app::network::configure(cJSON_IsString(ssid) ? ssid->valuestring : "",
               cJSON_IsString(password) ? password->valuestring : "", cJSON_IsTrue(enabled),
               cJSON_IsTrue(open), error, sizeof(error))
          ? message(request, "200 OK", "Wi-Fi 配网设置已排队保存")
          : message(request, "409 Conflict", error);
    }
  } else if (strcmp(request->uri, "/api/wifi/scan") == 0) {
    result = app::network::requestScan()
        ? message(request, "200 OK", "Wi-Fi 扫描已开始")
        : message(request, "409 Conflict", "打印或配置忙，暂时无法扫描");
  } else if (strcmp(request->uri, "/api/logging") == 0) {
    const cJSON* level = cJSON_GetObjectItemCaseSensitive(body, "level");
    const cJSON* enabled = cJSON_GetObjectItemCaseSensitive(body, "enabled");
    if (!cJSON_IsNumber(level) || level->valuedouble != level->valueint ||
        level->valueint < 0 || !l310::validLogLevel(static_cast<unsigned>(level->valueint)) ||
        !cJSON_IsBool(enabled)) {
      result = message(request, "400 Bad Request", "日志级别须为 0-4 的整数，并提供记录开关");
    } else {
      result = persistent_log::configure(static_cast<unsigned>(level->valueint), cJSON_IsTrue(enabled))
          ? message(request, "200 OK", "日志设置已应用，空闲时保存")
          : message(request, "503 Service Unavailable", "日志服务不可用");
    }
  } else if (strcmp(request->uri, "/api/renderer/dry-run") == 0) {
    const cJSON* stress = cJSON_GetObjectItemCaseSensitive(body, "stress");
    result = stress && !cJSON_IsBool(stress)
        ? message(request, "400 Bad Request", "stress must be a boolean")
        : raster_print::requestDryRun(cJSON_IsTrue(stress))
            ? message(request, "200 OK", "已开始渲染测速，不发送打印数据")
            : message(request, "409 Conflict", "设备忙，未开始测速");
#endif
#if APP_PHOTO_TEST
  } else if (strcmp(request->uri, "/api/photo/dry-run") == 0) {
    result = photo_test::requestDryRun()
        ? message(request, "200 OK", "已排队校验图片数据，不发送打印数据")
        : message(request, "409 Conflict", "正在安装或处理图片数据");
  } else if (strcmp(request->uri, "/api/photo/rearm") == 0) {
    char error[160] = {};
    result = photo_test::rearm(error, sizeof(error))
        ? message(request, "200 OK", "已重新允许自动打印一张 A4 测试页")
        : message(request, "409 Conflict", error);
  } else if (strcmp(request->uri, "/api/photo/confirm") == 0) {
    const cJSON* passed = cJSON_GetObjectItemCaseSensitive(body, "passed");
    char error[160] = {};
    result = !cJSON_IsBool(passed)
        ? message(request, "400 Bad Request", "需要明确的纸面通过或失败结果")
        : photo_test::confirm(cJSON_IsTrue(passed), error, sizeof(error))
            ? message(request, "200 OK", "纸面测试结果已记录")
            : message(request, "409 Conflict", error);
#endif
  } else if (strcmp(request->uri, "/api/maintenance") == 0) {
    const cJSON* enabled = cJSON_GetObjectItemCaseSensitive(body, "enabled");
    const cJSON* hours = cJSON_GetObjectItemCaseSensitive(body, "idleHours");
    if (!cJSON_IsBool(enabled) || !cJSON_IsNumber(hours) || hours->valueint < 1 ||
        hours->valueint > 8760 || hours->valuedouble != hours->valueint) {
      result = message(request, "400 Bad Request", "闲置间隔须为 1-8760 的整数小时");
    } else {
      result = maintenance.configure(cJSON_IsTrue(enabled), hours->valueint)
          ? message(request, "200 OK", "四色维护设置已保存")
          : message(request, "409 Conflict", "保存失败或当前任务忙");
    }
  } else if (strcmp(request->uri, "/api/maintenance/print") == 0) {
    char error[128] = {};
    result = maintenance.printNow(error, sizeof(error))
        ? message(request, "200 OK", "四色维护任务已开始")
        : message(request, "409 Conflict", error);
  } else if (strcmp(request->uri, "/api/cancel") == 0) {
#if APP_PRODUCTION
    const cJSON* specified = cJSON_GetObjectItemCaseSensitive(body, "id");
    const uint32_t id = requestedJobId(body);
    if (specified && !id) {
      cJSON_Delete(body);
      return message(request, "400 Bad Request", "任务 id 无效");
    }
    if (id) state.abortJob(id, "用户停止转发；已送出的数据无法撤回", true);
    else
#endif
    state.abortJob("用户停止转发；已送出的数据无法撤回", true);
    result = message(request, "200 OK", "已请求停止转发");
  } else if (strcmp(request->uri, "/api/resume") == 0) {
    result = state.clearRecovery()
        ? message(request, "200 OK", "已允许新任务")
        : message(request, "409 Conflict", "请等待任务停止，并恢复或拔插 USB 打印机");
  } else if (strcmp(request->uri, "/api/reboot") == 0) {
    result = state.scheduleReboot()
        ? message(request, "200 OK", "设备即将重启")
        : message(request, "409 Conflict", "任务忙，暂时不能重启");
  } else {
    result = message(request, "404 Not Found", "未知操作");
  }
  cJSON_Delete(body);
  return result;
}

#if APP_PRODUCTION
esp_err_t logInfoHandler(httpd_req_t* request) {
  return responseJson(request, persistent_log::json());
}

esp_err_t logExportHandler(httpd_req_t* request) {
  if (!allowedAction(request)) return message(request, "403 Forbidden", "请先刷新设备页面");
  if (!state.beginLogExport()) return message(request, "409 Conflict", "存储或配置忙，暂时不能导出");
  l310::LogExport plan;
  if (!persistent_log::beginExport(plan)) {
    state.endLogExport();
    return message(request, "503 Service Unavailable", "日志不可用或正在导出");
  }
  cJSON* metadata = persistent_log::json();
  if (metadata) {
    cJSON_AddStringToObject(metadata, "type", "export");
    cJSON_AddStringToObject(metadata, "firmware", kFirmwareVersion);
    cJSON_AddNumberToObject(metadata, "snapshotBytes", plan.bytes);
  }
  char* heading = metadata ? cJSON_PrintUnformatted(metadata) : nullptr;
  cJSON_Delete(metadata);
  if (!heading) {
    persistent_log::endExport();
    state.endLogExport();
    return message(request, "503 Service Unavailable", "导出内存不足");
  }
  httpd_resp_set_type(request, "application/x-ndjson; charset=utf-8");
  httpd_resp_set_hdr(request, "Content-Disposition", "attachment; filename=\"l310-logs.ndjson\"");
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
  httpd_resp_set_hdr(request, "Connection", "close");
  esp_err_t sent = httpd_resp_send_chunk(request, heading, strlen(heading));
  cJSON_free(heading);
  if (sent == ESP_OK) sent = httpd_resp_send_chunk(request, "\n", 1);
  char buffer[4096];
  const uint32_t exportStarted = millis();
  for (size_t index = 0; sent == ESP_OK && index < plan.count; ++index) {
    const size_t length = plan.segments[index].bytes - l310::kLogHeaderBytes;
    size_t offset = 0;
    while (sent == ESP_OK && offset < length) {
      if (l310::elapsed(millis(), exportStarted, 30000)) {
        sent = ESP_ERR_TIMEOUT;
        break;
      }
      const size_t count = length - offset < sizeof(buffer) ? length - offset : sizeof(buffer);
      if (!persistent_log::readExport(plan, index, offset, buffer, count)) {
        sent = ESP_FAIL;
        break;
      }
      sent = httpd_resp_send_chunk(request, buffer, count);
      offset += count;
    }
  }
  persistent_log::endExport();
  state.endLogExport();
  if (sent == ESP_OK) sent = httpd_resp_send_chunk(request, nullptr, 0);
  else httpd_sess_trigger_close(request->handle, httpd_req_to_sockfd(request));
  return finishResponse(request, sent);
}

esp_err_t firmwareHandler(httpd_req_t* request) {
  if (!allowedAction(request)) return message(request, "403 Forbidden", "请先刷新设备页面");
  static bool authFailed = false;
  static uint32_t lastAuthFailureMs = 0;
  if (authFailed && !l310::elapsed(millis(), lastAuthFailureMs, 2000)) {
    return message(request, "429 Too Many Requests", "请稍后重试");
  }
  char password[64] = {};
  auto* view = new (std::nothrow) Snapshot;
  if (!view) return message(request, "503 Service Unavailable", "内存不足");
  state.snapshot(*view);
  const bool authorized =
      httpd_req_get_hdr_value_str(request, "X-L310-Password", password, sizeof(password)) == ESP_OK &&
      l310::otaPasswordsEqual(password, view->settings.password);
  delete view;
  memset(password, 0, sizeof(password));
  if (!authorized) {
    authFailed = true;
    lastAuthFailureMs = millis();
    return message(request, "403 Forbidden", "OTA 密码错误，须使用当前热点密码");
  }
  char type[64] = {}, expectedHash[65] = {}, error[192] = {};
  if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
      strcmp(type, "application/octet-stream") != 0) {
    return message(request, "400 Bad Request", "需要 application/octet-stream 固件镜像");
  }
  const size_t hashLength = httpd_req_get_hdr_value_len(request, "X-L310-SHA256");
  if (hashLength && (hashLength != 64 ||
      httpd_req_get_hdr_value_str(request, "X-L310-SHA256", expectedHash, sizeof(expectedHash)) != ESP_OK)) {
    return message(request, "400 Bad Request", "SHA-256 请求头格式错误");
  }
  return firmware_ota::upload(request, expectedHash, error, sizeof(error))
      ? message(request, "200 OK", "固件已校验，设备即将重启")
      : message(request, "409 Conflict", error);
}
#endif

esp_err_t uploadHandler(httpd_req_t* request) {
  if (kProbeOnly) return message(request, "403 Forbidden", "USB 探针模式禁止模板上传");
  if (!allowedAction(request)) return message(request, "403 Forbidden", "请先刷新设备页面");
  char type[64] = {};
  if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
      strcmp(type, "application/octet-stream") != 0) {
    return message(request, "415 Unsupported Media Type", "模板使用 application/octet-stream");
  }
  File file;
  char error[144] = {};
  if (!maintenance.beginUpload(file, request->content_len, error, sizeof(error))) {
    return message(request, "409 Conflict", error);
  }
  uint8_t buffer[kUsbChunk];
  size_t remaining = request->content_len;
  uint64_t lastProgress = esp_timer_get_time();
  bool complete = true;
  while (remaining) {
    const size_t needed = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
    const int count = httpd_req_recv(request, reinterpret_cast<char*>(buffer), needed);
    if (count == HTTPD_SOCK_ERR_TIMEOUT && esp_timer_get_time() - lastProgress < 10000000LL) continue;
    if (count <= 0 || file.write(buffer, count) != static_cast<size_t>(count)) {
      complete = false;
      break;
    }
    maintenance.hashUpload(buffer, count);
    remaining -= count;
    lastProgress = esp_timer_get_time();
  }
  const bool saved = maintenance.finishUpload(file, complete && !remaining, error, sizeof(error));
  return saved ? message(request, "200 OK", "L310 维护模板已保存")
               : message(request, "400 Bad Request", error);
}

esp_err_t probeHandler(httpd_req_t* request) {
  httpd_resp_set_hdr(request, "Content-Disposition", "attachment; filename=\"l310-probe.json\"");
  return responseJson(request, probe.json());
}

esp_err_t diagnosticHandler(httpd_req_t* request) {
  if (!kUsbDiagnostic) return message(request, "404 Not Found", "Diagnostic firmware required");
  return responseJson(request, runtime_diag::json());
}

#if APP_PHOTO_TEST
esp_err_t photoUploadHandler(httpd_req_t* request) {
  if (!allowedAction(request)) return message(request, "403 Forbidden", "请先刷新设备页面");
  char type[64] = {};
  if (httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
      strcmp(type, "application/octet-stream") != 0) {
    return message(request, "415 Unsupported Media Type", "需要 application/octet-stream");
  }
  File file;
  char error[160] = {};
  if (!photo_test::beginUpload(file, request->content_len, error, sizeof(error))) {
    return message(request, "409 Conflict", error);
  }
  uint8_t buffer[1024];
  size_t remaining = request->content_len;
  uint64_t lastProgress = esp_timer_get_time();
  bool complete = true;
  while (remaining) {
    const size_t needed = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
    const int bytes = httpd_req_recv(request, reinterpret_cast<char*>(buffer), needed);
    if (bytes == HTTPD_SOCK_ERR_TIMEOUT && esp_timer_get_time() - lastProgress < 15000000LL) continue;
    if (bytes <= 0 || file.write(buffer, bytes) != static_cast<size_t>(bytes)) {
      complete = false;
      break;
    }
    photo_test::hashUpload(buffer, bytes);
    remaining -= bytes;
    lastProgress = esp_timer_get_time();
  }
  const bool saved = photo_test::finishUpload(file, complete && !remaining, error, sizeof(error));
  return saved ? message(request, "200 OK", "测试图片数据已安装，正在校验")
               : message(request, "400 Bad Request", error);
}

esp_err_t photoHandler(httpd_req_t* request) {
  return responseJson(request, photo_test::json());
}
#endif
#if APP_PRODUCTION
esp_err_t scanHandler(httpd_req_t* request) {
  return responseJson(request, app::network::scanJson());
}
#endif
}  // namespace

bool startWebServer() {
  snprintf(csrfToken, sizeof(csrfToken), "%08lx%08lx",
           static_cast<unsigned long>(esp_random()), static_cast<unsigned long>(esp_random()));
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = kWebPort;
  config.ctrl_port = kHttpControlPort;
  config.stack_size = 8192;
  config.max_uri_handlers = kProduction ? 36 : kPhotoTest ? 30 : 20;
  // Allow browser preconnections without evicting requests that have not been read yet.
  config.max_open_sockets = 8;
  config.backlog_conn = 8;
  config.lru_purge_enable = false;
  config.recv_wait_timeout = 5;
  config.send_wait_timeout = 5;
  config.open_fn = socketOpened;
  httpd_handle_t server = nullptr;
  const esp_err_t started = httpd_start(&server, &config);
  if (started != ESP_OK) {
    logf("ERROR", "httpd_start: %s", esp_err_to_name(started));
    return false;
  }
  const char* assets[] = {"/", "/app.css", "/app.js", "/icons.js", "/pattern.png", "/print.js", "/urf.js"
#if APP_PHOTO_TEST
                         , "/photo-test.png"
#endif
  };
  for (const char* path : assets) {
    httpd_uri_t uri = {};
    uri.uri = path; uri.method = HTTP_GET; uri.handler = assetHandler;
    if (httpd_register_uri_handler(server, &uri) != ESP_OK) {
      httpd_stop(server); return false;
    }
  }
  httpd_uri_t status = {};
  status.uri = "/api/status"; status.method = HTTP_GET; status.handler = statusHandler;
  if (httpd_register_uri_handler(server, &status) != ESP_OK) {
    httpd_stop(server); return false;
  }
  const char* actions[] = {"/api/network", "/api/maintenance", "/api/maintenance/print",
                           "/api/cancel", "/api/resume", "/api/reboot"
#if APP_PRODUCTION
                           , "/api/wifi", "/api/wifi/scan", "/api/renderer/dry-run", "/api/renderer/ink", "/api/logging"
                           , "/api/quiet/challenge", "/api/quiet/confirm", "/api/quiet/schedule", "/api/debug"
#endif
#if APP_PHOTO_TEST
                           , "/api/photo/dry-run",
                           "/api/photo/rearm", "/api/photo/confirm"
#endif
  };
  for (const char* path : actions) {
    httpd_uri_t uri = {};
    uri.uri = path; uri.method = HTTP_POST; uri.handler = actionHandler;
    if (httpd_register_uri_handler(server, &uri) != ESP_OK) {
      httpd_stop(server); return false;
    }
  }
  httpd_uri_t upload = {};
  upload.uri = "/api/maintenance/template"; upload.method = HTTP_POST; upload.handler = uploadHandler;
  if (httpd_register_uri_handler(server, &upload) != ESP_OK) {
    httpd_stop(server); return false;
  }
  httpd_uri_t report = {};
  report.uri = "/api/probe"; report.method = HTTP_GET; report.handler = probeHandler;
  if (httpd_register_uri_handler(server, &report) != ESP_OK) {
    httpd_stop(server); return false;
  }
  if (kUsbDiagnostic) {
    httpd_uri_t diagnostic = {};
    diagnostic.uri = "/api/diagnostic";
    diagnostic.method = HTTP_GET;
    diagnostic.handler = diagnosticHandler;
    if (httpd_register_uri_handler(server, &diagnostic) != ESP_OK) {
      httpd_stop(server); return false;
    }
  }
#if APP_PHOTO_TEST
  httpd_uri_t photo = {};
  photo.uri = "/api/photo"; photo.method = HTTP_GET; photo.handler = photoHandler;
  httpd_uri_t photoUpload = {};
  photoUpload.uri = "/api/photo/template"; photoUpload.method = HTTP_POST; photoUpload.handler = photoUploadHandler;
  if (httpd_register_uri_handler(server, &photo) != ESP_OK ||
      httpd_register_uri_handler(server, &photoUpload) != ESP_OK) {
    httpd_stop(server); return false;
  }
#endif
#if APP_PRODUCTION
  httpd_uri_t debug = {};
  debug.uri = "/api/debug"; debug.method = HTTP_GET; debug.handler = debugHandler;
  if (httpd_register_uri_handler(server, &debug) != ESP_OK) {
    httpd_stop(server); return false;
  }
  httpd_uri_t logInfo = {};
  logInfo.uri = "/api/logging"; logInfo.method = HTTP_GET; logInfo.handler = logInfoHandler;
  httpd_uri_t logExport = {};
  logExport.uri = "/api/logs/export"; logExport.method = HTTP_GET; logExport.handler = logExportHandler;
  if (httpd_register_uri_handler(server, &logInfo) != ESP_OK ||
      httpd_register_uri_handler(server, &logExport) != ESP_OK) {
    httpd_stop(server); return false;
  }
  httpd_uri_t firmware = {};
  firmware.uri = "/api/firmware"; firmware.method = HTTP_POST; firmware.handler = firmwareHandler;
  if (httpd_register_uri_handler(server, &firmware) != ESP_OK) {
    httpd_stop(server); return false;
  }
  httpd_uri_t scan = {};
  scan.uri = "/api/wifi/scan"; scan.method = HTTP_GET; scan.handler = scanHandler;
  if (httpd_register_uri_handler(server, &scan) != ESP_OK) {
    httpd_stop(server); return false;
  }
#endif
  logf("INFO", "WebUI AP or STA IP:%u; internal HTTP control UDP=%u",
       kWebPort, kHttpControlPort);
  return true;
}
}  // namespace app
