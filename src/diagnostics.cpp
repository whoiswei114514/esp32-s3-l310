#include "services.h"
#include "state.h"
#include "probe.h"
#if APP_PRODUCTION
#include "network.h"
#include "raster_print.h"
#endif

#include <new>
#include "soc/usb_dwc_struct.h"
#include "soc/usb_wrap_struct.h"
#include "soc/rtc_cntl_struct.h"
#if !APP_PHOTO_TEST
#include <WiFi.h>
#include "esp_wifi.h"
#include "esp_http_client.h"
#include "esp_netif.h"
#endif

namespace app {
#if !APP_PHOTO_TEST
namespace {
struct HttpCheck {
  bool connected = false;
  bool finished = false;
  esp_err_t result = ESP_ERR_NO_MEM;
  int status = 0;
  size_t bodyBytes = 0;
};

esp_err_t httpEvent(esp_http_client_event_t* event) {
  auto* check = static_cast<HttpCheck*>(event->user_data);
  if (event->event_id == HTTP_EVENT_ON_CONNECTED) check->connected = true;
  else if (event->event_id == HTTP_EVENT_ON_FINISH) check->finished = true;
  else if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
    check->bodyBytes += event->data_len;
  }
  return ESP_OK;
}

HttpCheck checkHttp(const IPAddress& address, const char* path) {
  HttpCheck result;
  const String host = address.toString();
  esp_http_client_config_t config = {};
  config.host = host.c_str();
  config.port = kWebPort;
  config.path = path;
  config.transport_type = HTTP_TRANSPORT_OVER_TCP;
  config.timeout_ms = 2000;
  config.disable_auto_redirect = true;
  config.max_authorization_retries = -1;
  config.event_handler = httpEvent;
  config.user_data = &result;
  const esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) return result;
  result.result = esp_http_client_perform(client);
  result.status = esp_http_client_get_status_code(client);
  esp_http_client_cleanup(client);
  return result;
}

void addHttpCheck(cJSON* checks, const IPAddress& address, const char* path) {
  const HttpCheck check = checkHttp(address, path);
  cJSON* item = cJSON_CreateObject();
  cJSON_AddStringToObject(item, "address", address.toString().c_str());
  cJSON_AddStringToObject(item, "path", path);
  cJSON_AddBoolToObject(item, "connected", check.connected);
  cJSON_AddNumberToObject(item, "status", check.status);
  cJSON_AddBoolToObject(item, "complete", check.result == ESP_OK && check.finished);
  cJSON_AddNumberToObject(item, "bodyBytes", check.bodyBytes);
  cJSON_AddStringToObject(item, "result", esp_err_to_name(check.result));
  cJSON_AddItemToArray(checks, item);
}

int burstBody(http_parser* parser, const char*, size_t length) {
  static_cast<HttpCheck*>(parser->data)->bodyBytes += length;
  return 0;
}

int burstComplete(http_parser* parser) {
  static_cast<HttpCheck*>(parser->data)->finished = true;
  return 0;
}
}  // namespace
#endif

cJSON* usbControllerJson(const Printer& printer) {
  cJSON* usb = cJSON_CreateObject();
  if (!usb) return nullptr;
  cJSON_AddBoolToObject(usb, "hostReady", printer.hostReady);
  cJSON_AddBoolToObject(usb, "connected", printer.connected);
  cJSON_AddBoolToObject(usb, "fault", printer.fault);
  cJSON_AddStringToObject(usb, "error", printer.error);
  cJSON_AddStringToObject(usb, "controllerMode", "not_initialized");
  // All reads are non-clearing. Do not touch controller registers before installation.
  if (printer.hostReady) {
    usb_dwc_gintsts_reg_t interrupt = {};
    usb_dwc_gusbcfg_reg_t configuration = {};
    usb_dwc_hprt_reg_t port = {};
    usb_wrap_otg_conf_reg_t phy = {};
    interrupt.val = USB_DWC.gintsts_reg.val;
    configuration.val = USB_DWC.gusbcfg_reg.val;
    port.val = USB_DWC.hprt_reg.val;
    phy.val = USB_WRAP.otg_conf.val;
    const bool phyOverride = RTCCNTL.usb_conf.sw_hw_usb_phy_sel;
    const bool otgInternal = RTCCNTL.usb_conf.sw_usb_phy_sel;
    cJSON_ReplaceItemInObjectCaseSensitive(usb, "controllerMode",
        cJSON_CreateString(interrupt.curmod_int ? "host" : "device"));
    cJSON_AddBoolToObject(usb, "forceHostMode", configuration.forcehstmode);
    cJSON_AddBoolToObject(usb, "forceDeviceMode", configuration.forcedevmode);
    char raw[16];
    snprintf(raw, sizeof(raw), "0x%08lx", static_cast<unsigned long>(interrupt.val));
    cJSON_AddStringToObject(usb, "modeRegister", raw);
    snprintf(raw, sizeof(raw), "0x%08lx", static_cast<unsigned long>(configuration.val));
    cJSON_AddStringToObject(usb, "configurationRegister", raw);
    snprintf(raw, sizeof(raw), "0x%08lx", static_cast<unsigned long>(port.val));
    cJSON_AddStringToObject(usb, "rootPortRegister", raw);
    cJSON_AddBoolToObject(usb, "rootPortAttached", port.prtconnsts);
    cJSON_AddBoolToObject(usb, "rootPortEnabled", port.prtena);
    cJSON_AddBoolToObject(usb, "portPowerRequested", port.prtpwr);
    cJSON_AddNumberToObject(usb, "lineState", port.prtlnsts);
    cJSON_AddBoolToObject(usb, "dpLevel", (port.prtlnsts & 1) != 0);
    cJSON_AddBoolToObject(usb, "dmLevel", (port.prtlnsts & 2) != 0);
    cJSON* phyJson = cJSON_AddObjectToObject(usb, "phy");
    cJSON_AddStringToObject(phyJson, "path", phy.phy_sel ? "external" : "internal");
    cJSON_AddBoolToObject(phyJson, "routingOverride", phyOverride);
    cJSON_AddStringToObject(phyJson, "routing", !phyOverride ? "hardware_default" :
        otgInternal ? "otg_internal" : "serial_jtag_internal");
    cJSON_AddBoolToObject(phyJson, "padEnabled", phy.pad_enable);
    cJSON_AddBoolToObject(phyJson, "pullOverride", phy.pad_pull_override);
    cJSON_AddBoolToObject(phyJson, "dpPullUp", phy.dp_pullup);
    cJSON_AddBoolToObject(phyJson, "dmPullUp", phy.dm_pullup);
    cJSON_AddBoolToObject(phyJson, "dpPullDown", phy.dp_pulldown);
    cJSON_AddBoolToObject(phyJson, "dmPullDown", phy.dm_pulldown);
  }
  // PHY VBUS-valid and port-power bits may be software overrides, not voltage measurements.
  cJSON_AddNullToObject(usb, "vbusVolts");
  cJSON_AddBoolToObject(usb, "vbusMeasured", false);
  return usb;
}

void printDiagnostics() {
  if (!kProbeOnly && !kPhotoTest && !kProduction) return;
  auto* view = new (std::nothrow) Snapshot;
  cJSON* root = cJSON_CreateObject();
  if (!view || !root) {
    delete view;
    cJSON_Delete(root);
    Serial.println("DIAGNOSTICS: allocation failed");
    return;
  }
  cJSON_AddStringToObject(root, "firmware", kFirmwareVersion);
#if !APP_PHOTO_TEST
  cJSON* http = cJSON_AddObjectToObject(root, "http");
  cJSON_AddStringToObject(http, "scope", "local TCP self-test; wireless client path not tested");
  cJSON_AddNumberToObject(http, "port", kWebPort);
  cJSON* checks = cJSON_AddArrayToObject(http, "checks");
  addHttpCheck(checks, IPAddress(127, 0, 0, 1), "/");
  const IPAddress apIp = WiFi.softAPIP();
  if (apIp != IPAddress(0, 0, 0, 0)) {
    addHttpCheck(checks, apIp, "/");
    addHttpCheck(checks, apIp, "/api/status");
  }
#endif
  state.snapshot(*view);
  cJSON_AddNumberToObject(root, "uptimeMs", millis());
  cJSON* network = cJSON_AddObjectToObject(root, "network");
#if APP_PHOTO_TEST
  cJSON_AddBoolToObject(network, "enabled", false);
  cJSON_AddStringToObject(network, "scope", "Standalone USB test; no WiFi or network services");
#else
  wifi_mode_t mode = WIFI_MODE_NULL;
  const esp_err_t modeResult = esp_wifi_get_mode(&mode);
  wifi_sta_list_t stations = {};
  const esp_err_t stationsResult = esp_wifi_ap_get_sta_list(&stations);
  cJSON_AddStringToObject(network, "ssid", view->settings.ssid);
  cJSON_AddStringToObject(network, "ip", apIp.toString().c_str());
  cJSON_AddBoolToObject(network, "apReady", view->apReady);
  cJSON_AddNumberToObject(network, "mode", mode);
  cJSON_AddStringToObject(network, "modeResult", esp_err_to_name(modeResult));
  cJSON_AddStringToObject(network, "stationsResult", esp_err_to_name(stationsResult));
  cJSON_AddNumberToObject(network, "stations", stations.num);
  esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  esp_netif_dhcp_status_t dhcp = ESP_NETIF_DHCP_INIT;
  const esp_err_t dhcpResult = netif ? esp_netif_dhcps_get_status(netif, &dhcp) : ESP_ERR_NOT_FOUND;
  cJSON_AddBoolToObject(network, "interfaceUp", netif && esp_netif_is_netif_up(netif));
  cJSON_AddBoolToObject(network, "dhcpStarted",
                       dhcpResult == ESP_OK && dhcp == ESP_NETIF_DHCP_STARTED);
  cJSON_AddStringToObject(network, "dhcpResult", esp_err_to_name(dhcpResult));
  cJSON_AddStringToObject(network, "subnetMask", WiFi.softAPSubnetMask().toString().c_str());
#if APP_PRODUCTION
  cJSON_AddItemToObject(network, "sta", app::network::stationJson(view->station));
  cJSON_AddItemToObject(root, "printing", raster_print::json());
#endif
#endif
  cJSON_AddNumberToObject(root, "freeHeap", ESP.getFreeHeap());
  cJSON_AddNumberToObject(root, "freePsram", ESP.getFreePsram());
  cJSON_AddNumberToObject(root, "loopStackFreeBytes", uxTaskGetStackHighWaterMark(nullptr));
  cJSON_AddItemToObject(root, "usb", usbControllerJson(view->printer));
  cJSON_AddItemToObject(root, "probe", probe.json());
  cJSON* logs = cJSON_AddArrayToObject(root, "logs");
  for (size_t i = 0; i < view->logCount; ++i) {
    cJSON* item = cJSON_CreateObject();
    cJSON_AddNumberToObject(item, "ms", view->logs[i].ms);
    cJSON_AddStringToObject(item, "level", view->logs[i].level);
    cJSON_AddStringToObject(item, "text", view->logs[i].text);
    cJSON_AddItemToArray(logs, item);
  }
  delete view;
  char* text = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (text) {
    Serial.println("\r\nBEGIN_L310_DIAGNOSTICS_JSON");
    Serial.println(text);
    Serial.println("END_L310_DIAGNOSTICS_JSON");
    cJSON_free(text);
  }
}

void printBrowserBurst() {
#if !APP_PHOTO_TEST
  if (!kProbeOnly) return;
  cJSON* root = cJSON_CreateObject();
  if (!root) return;
  cJSON_AddStringToObject(root, "firmware", kFirmwareVersion);
  cJSON_AddStringToObject(root, "scope", "local TCP preconnection burst; not a wireless client test");
  const unsigned clientsConnected = WiFi.softAPgetStationNum();
  if (clientsConnected) {
    cJSON_AddStringToObject(root, "skipped", "wireless clients connected");
  } else {
    constexpr size_t count = 5;
    const char* paths[count] = {"/", "/app.css", "/icons.js", "/app.js", "/api/probe"};
    WiFiClient connections[count];
    HttpCheck results[count];
    http_parser parsers[count] = {};
    http_parser_settings parserSettings = {};
    parserSettings.on_body = burstBody;
    parserSettings.on_message_complete = burstComplete;
    const IPAddress address = WiFi.softAPIP();
    // Keep all preconnections open before sending any requests, as a browser may do.
    for (size_t i = 0; i < count; ++i) {
      http_parser_init(&parsers[i], HTTP_RESPONSE);
      parsers[i].data = &results[i];
      results[i].connected = connections[i].connect(address, kWebPort, 500);
      vTaskDelay(pdMS_TO_TICKS(20));
    }
    for (size_t i = 0; i < count; ++i) {
      if (results[i].connected) {
        connections[i].printf("GET %s HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\n"
                              "Connection: keep-alive\r\n\r\n",
                              paths[i], address[0], address[1], address[2], address[3], kWebPort);
      }
    }
    const uint32_t started = millis();
    while (!l310::elapsed(millis(), started, 2000)) {
      bool pending = false;
      for (size_t i = 0; i < count; ++i) {
        if (!results[i].connected || results[i].finished) continue;
        uint8_t buffer[256];
        const int available = connections[i].available();
        if (available > 0) {
          const int received = connections[i].read(buffer,
              available < static_cast<int>(sizeof(buffer)) ? available : sizeof(buffer));
          if (received > 0) {
            http_parser_execute(&parsers[i], &parserSettings,
                                reinterpret_cast<const char*>(buffer), received);
          }
        }
        if (HTTP_PARSER_ERRNO(&parsers[i]) == HPE_OK &&
            !results[i].finished &&
            (connections[i].available() > 0 || connections[i].connected())) pending = true;
      }
      if (!pending) break;
      vTaskDelay(1);
    }
    cJSON_AddNumberToObject(root, "preconnections", count);
    cJSON* checks = cJSON_AddArrayToObject(root, "checks");
    bool passed = true;
    for (size_t i = 0; i < count; ++i) {
      connections[i].stop();
      cJSON* item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "path", paths[i]);
      cJSON_AddBoolToObject(item, "connected", results[i].connected);
      cJSON_AddBoolToObject(item, "complete", results[i].finished);
      cJSON_AddNumberToObject(item, "status", parsers[i].status_code);
      cJSON_AddNumberToObject(item, "bodyBytes", results[i].bodyBytes);
      cJSON_AddStringToObject(item, "parser", http_errno_name(HTTP_PARSER_ERRNO(&parsers[i])));
      cJSON_AddItemToArray(checks, item);
      passed = passed && results[i].connected && results[i].finished && parsers[i].status_code == 200;
    }
    cJSON_AddBoolToObject(root, "passed", passed);
  }
  char* text = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (text) {
    Serial.println("\r\nBEGIN_L310_BROWSER_BURST_JSON");
    Serial.println(text);
    Serial.println("END_L310_BROWSER_BURST_JSON");
    cJSON_free(text);
  }
#endif
}
}  // namespace app
