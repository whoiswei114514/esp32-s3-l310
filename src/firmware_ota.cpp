#include "firmware_ota.h"

#if APP_PRODUCTION
#include "ota_image_core.h"
#include "state.h"
#include <new>
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "mbedtls/sha256.h"

namespace app {
namespace firmware_ota {
namespace {
// IDF places this immediately after esp_app_desc_t in the first DROM segment.
__attribute__((section(".rodata_custom_desc"), used))
const l310::OtaIdentity identity = {
    "L310-S3-OTA1", l310::kOtaSlotBytes, l310::kOtaStorageAddress,
    l310::kOtaStorageBytes, l310::kOtaSecondSlotAddress};

bool validSlot(const esp_partition_t* slot) {
  return slot && slot->type == ESP_PARTITION_TYPE_APP &&
      slot->size == l310::kOtaSlotBytes &&
      ((slot->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 && slot->address == 0x10000) ||
       (slot->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1 &&
        slot->address == l310::kOtaSecondSlotAddress));
}

const esp_partition_t* inactiveSlot() {
  const auto* running = esp_ota_get_running_partition();
  const auto* target = esp_ota_get_next_update_partition(nullptr);
  const auto* storage = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
  if (!validSlot(running) || !validSlot(target) || target->address == running->address ||
      !storage || storage->address != identity.storageAddress ||
      storage->size != identity.storageBytes) return nullptr;
  return target;
}

esp_err_t readExact(httpd_req_t* request, uint8_t* bytes, size_t length) {
  size_t received = 0;
  unsigned timeouts = 0;
  while (received < length) {
    const int count = httpd_req_recv(request, reinterpret_cast<char*>(bytes + received),
                                    length - received);
    if (count == HTTPD_SOCK_ERR_TIMEOUT) {
      if (++timeouts <= 2) continue;
      return ESP_ERR_TIMEOUT;
    }
    if (count <= 0) return ESP_ERR_INVALID_RESPONSE;
    received += count;
  }
  return ESP_OK;
}
}  // namespace

cJSON* json() {
  cJSON* result = cJSON_CreateObject();
  if (!result) return nullptr;
  const auto* running = esp_ota_get_running_partition();
  const auto* target = inactiveSlot();
  cJSON_AddBoolToObject(result, "available", target != nullptr);
  cJSON_AddStringToObject(result, "version", kFirmwareVersion);
  cJSON_AddStringToObject(result, "product", identity.product);
  cJSON_AddStringToObject(result, "runningSlot", running ? running->label : "");
  cJSON_AddStringToObject(result, "updateSlot", target ? target->label : "");
  cJSON_AddNumberToObject(result, "maxBytes", target ? target->size : 0);
  cJSON_AddStringToObject(result, "authentication", "ap-password");
  return result;
}

bool upload(httpd_req_t* request, const char* expectedSha256, char* error, size_t capacity) {
  const auto* target = inactiveSlot();
  if (!target || request->content_len <= l310::kOtaPrefixBytes ||
      request->content_len > target->size) {
    snprintf(error, capacity, "OTA slot unavailable or application image size invalid");
    return false;
  }
  if (expectedSha256 && expectedSha256[0]) {
    if (strlen(expectedSha256) != 64 ||
        strspn(expectedSha256, "0123456789abcdef") != 64) {
      snprintf(error, capacity, "Expected SHA-256 must be 64 lowercase hexadecimal characters");
      return false;
    }
  }
  if (!state.beginStorage()) {
    snprintf(error, capacity, "Device busy; firmware update not started");
    return false;
  }
  uint8_t prefix[l310::kOtaPrefixBytes];
  esp_err_t result = readExact(request, prefix, sizeof(prefix));
  bool okay = result == ESP_OK &&
      l310::validOtaPrefix(prefix, sizeof(prefix), request->content_len);
  if (!okay) {
    state.endStorage();
    snprintf(error, capacity, "Only a complete L310 ESP32-S3 OTA application image is accepted");
    return false;
  }
  auto* bytes = new (std::nothrow) uint8_t[4096];
  if (!bytes) {
    state.endStorage();
    snprintf(error, capacity, "Insufficient memory for OTA buffer");
    return false;
  }
  esp_ota_handle_t handle = 0;
  result = esp_ota_begin(target, request->content_len, &handle);
  bool opened = result == ESP_OK;
  mbedtls_sha256_context hash;
  mbedtls_sha256_init(&hash);
  okay = opened;
  if (okay && mbedtls_sha256_starts_ret(&hash, 0) != 0) {
    result = ESP_FAIL;
    okay = false;
  }
  size_t received = 0;
  if (okay) {
    result = esp_ota_write(handle, prefix, sizeof(prefix));
    okay = result == ESP_OK;
    if (okay && mbedtls_sha256_update_ret(&hash, prefix, sizeof(prefix)) != 0) {
      result = ESP_FAIL;
      okay = false;
    }
    received = sizeof(prefix);
  }
  while (okay && received < request->content_len) {
    size_t count = request->content_len - received;
    if (count > 4096) count = 4096;
    result = readExact(request, bytes, count);
    okay = result == ESP_OK;
    if (!okay) break;
    result = esp_ota_write(handle, bytes, count);
    okay = result == ESP_OK;
    if (okay && mbedtls_sha256_update_ret(&hash, bytes, count) != 0) {
      result = ESP_FAIL;
      okay = false;
    }
    received += count;
    vTaskDelay(1);
  }
  uint8_t digest[32] = {};
  char hex[65] = {};
  if (okay && received != request->content_len) {
    result = ESP_ERR_INVALID_SIZE;
    okay = false;
  }
  if (okay && mbedtls_sha256_finish_ret(&hash, digest) != 0) {
    result = ESP_FAIL;
    okay = false;
  }
  mbedtls_sha256_free(&hash);
  delete[] bytes;
  for (size_t i = 0; i < sizeof(digest); ++i) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
  if (okay && expectedSha256 && expectedSha256[0] && strcmp(hex, expectedSha256) != 0) {
    result = ESP_ERR_INVALID_CRC;
    okay = false;
  }
  if (okay) {
    // esp_ota_end verifies the image checksum and its required appended SHA-256.
    result = esp_ota_end(handle);
    opened = false;
    okay = result == ESP_OK;
  }
  if (opened) esp_ota_abort(handle);
  if (okay) {
    result = esp_ota_set_boot_partition(target);
    okay = result == ESP_OK;
  }
  if (okay && !state.finishStorageForReboot()) {
    esp_ota_set_boot_partition(esp_ota_get_running_partition());
    okay = false;
    result = ESP_ERR_INVALID_STATE;
  }
  if (!okay) {
    state.endStorage();
    snprintf(error, capacity, "OTA failed (%s); current firmware retained", esp_err_to_name(result));
  }
  logf(okay ? "INFO" : "WARN", "OTA slot=%s bytes=%u verified=%u SHA256=%s",
       target->label, static_cast<unsigned>(received), okay, hex);
  return okay;
}
}  // namespace firmware_ota
}  // namespace app
#endif
