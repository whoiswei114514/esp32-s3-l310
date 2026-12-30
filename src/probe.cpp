#include "probe.h"
#include "config.h"
#include "state.h"
#include "runtime_diagnostics.h"
#include <LittleFS.h>
#include <new>
#include <string.h>

namespace app {
Probe probe;
namespace {
class Lock {
 public:
  explicit Lock(SemaphoreHandle_t mutex) : mutex_(mutex) { xSemaphoreTake(mutex_, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex_); }
 private:
  SemaphoreHandle_t mutex_;
};

const char* slotPath(uint8_t slot) { return slot == 0 ? "/probe-a.bin" : "/probe-b.bin"; }

bool readPacket(uint8_t slot, l310::ProbePacket& packet) {
  if (!LittleFS.exists(slotPath(slot))) return false;
  File file = LittleFS.open(slotPath(slot), FILE_READ);
  return file && file.size() == sizeof(packet) &&
         file.read(reinterpret_cast<uint8_t*>(&packet), sizeof(packet)) == sizeof(packet) &&
         l310::validProbePacket(packet);
}

void addHex(cJSON* object, const char* name, const uint8_t* data, size_t length) {
  char* text = new (std::nothrow) char[length * 2 + 1];
  if (!text) return;
  for (size_t i = 0; i < length; ++i) snprintf(text + i * 2, 3, "%02x", data[i]);
  text[length * 2] = '\0';
  cJSON_AddStringToObject(object, name, text);
  delete[] text;
}
}  // namespace

bool Probe::begin() {
  if (!kProbeOnly) return true;
  mutex_ = xSemaphoreCreateMutex();
  if (!mutex_) return false;
  auto* packet = new (std::nothrow) l310::ProbePacket;
  if (!packet) return false;
  for (uint8_t slot = 0; slot < 2; ++slot) {
    if (readPacket(slot, *packet) && (!hasReport_ || packet->sequence > sequence_)) {
      record_ = packet->record;
      sequence_ = packet->sequence;
      slot_ = slot;
      hasReport_ = true;
    }
  }
  delete packet;
  // Exercise real flash I/O without creating a synthetic printer report.
  const uint8_t marker[] = {0x4c, 0x33, 0x50, 0x42, 0x19, 0x64, 0xa7, 0xf2};
  File test = LittleFS.open("/probe-io.tmp", FILE_WRITE);
  bool okay = test && test.write(marker, sizeof(marker)) == sizeof(marker);
  if (test) { test.flush(); test.close(); }
  test = LittleFS.open("/probe-io.tmp", FILE_READ);
  uint8_t actual[sizeof(marker)] = {};
  okay = okay && test && test.read(actual, sizeof(actual)) == sizeof(actual) &&
         memcmp(actual, marker, sizeof(marker)) == 0;
  test.close();
  LittleFS.remove("/probe-io.tmp");
  storageReady_ = okay;
  if (!okay) snprintf(error_, sizeof(error_), "Flash 文件系统读写自检失败");
  logf(okay ? "INFO" : "ERROR", "PROBE flash I/O self-test=%s storedReport=%u sequence=%lu",
       okay ? "PASS" : "FAIL", hasReport_, static_cast<unsigned long>(sequence_));
  return true;
}

void Probe::changed() {
  ++generation_;
  lastChangeMs_ = millis();
}

void Probe::device(const uint8_t* descriptor, const uint8_t* configuration, size_t length,
                   uint8_t address, uint8_t speed, uint8_t activeConfiguration,
                   const char* manufacturer, const char* product, const char* serial) {
  if (!kProbeOnly || !mutex_) return;
  runtime_diag::note("probe_capture_enter");
  Lock lock(mutex_);
  l310::resetProbeRecord(record_);
  runtime_diag::note("probe_record_reset");
  record_.capturedUptimeMs = millis();
  record_.vid = descriptor[8] | (descriptor[9] << 8);
  record_.pid = descriptor[10] | (descriptor[11] << 8);
  record_.address = address;
  record_.speed = speed;
  record_.activeConfiguration = activeConfiguration;
  memcpy(record_.deviceDescriptor, descriptor, sizeof(record_.deviceDescriptor));
  record_.configurationBytes = length;
  record_.storedConfigurationBytes = length < sizeof(record_.configuration)
      ? length : sizeof(record_.configuration);
  memcpy(record_.configuration, configuration, record_.storedConfigurationBytes);
  l310::PrinterInterface selected;
  l310::inspectProbeConfiguration(configuration, length, record_.parsed, selected);
  runtime_diag::note("probe_config_parsed");
  snprintf(record_.manufacturer, sizeof(record_.manufacturer), "%s", manufacturer);
  snprintf(record_.product, sizeof(record_.product), "%s", product);
  snprintf(record_.serial, sizeof(record_.serial), "%s", serial);
  hasReport_ = true;
  connected_ = true;
  seenThisBoot_ = true;
  changed();
  runtime_diag::note("probe_capture_done", uxTaskGetStackHighWaterMark(nullptr));
}

#if APP_USB_DIAGNOSTIC
bool Probe::memorySelfTest() {
  // The trial is heap-only and never ticks, so it cannot save synthetic reports.
  auto* trial = new (std::nothrow) Probe;
  if (!trial) return false;
  trial->mutex_ = xSemaphoreCreateMutex();
  if (!trial->mutex_) { delete trial; return false; }
  static const uint8_t descriptor[] = {
    18, 1, 0, 2, 0, 0, 0, 64, 0xb8, 4, 0x42, 0x7f, 0, 1, 1, 2, 3, 1
  };
  static const uint8_t configuration[] = {
    9, 2, 32, 0, 1, 1, 0, 0x80, 50,
    9, 4, 0, 0, 2, 7, 1, 2, 0,
    7, 5, 2, 2, 64, 0, 0, 7, 5, 0x82, 2, 64, 0, 0
  };
  trial->device(descriptor, configuration, sizeof(configuration), 1, 1, 1,
                "RAM-only self-test", "Not a connected printer", "TEST");
  const bool okay = trial->hasReport_ && trial->generation_ == 1 &&
      trial->record_.vid == 0x04b8 && trial->record_.pid == 0x7f42 &&
      trial->record_.storedConfigurationBytes == sizeof(configuration) &&
      trial->record_.parsed.interfaceCount == 1 &&
      trial->record_.parsed.endpointCount == 2 &&
      strcmp(trial->record_.manufacturer, "RAM-only self-test") == 0 &&
      strcmp(trial->record_.serial, "TEST") == 0;
  vSemaphoreDelete(trial->mutex_);
  delete trial;
  return okay;
}
#endif

void Probe::deviceId(const uint8_t* data, size_t length, const char* error) {
  if (!kProbeOnly || !mutex_) return;
  Lock lock(mutex_);
  record_.rawIdBytes = length < sizeof(record_.rawDeviceId) ? length : sizeof(record_.rawDeviceId);
  if (data && record_.rawIdBytes) memcpy(record_.rawDeviceId, data, record_.rawIdBytes);
  l310::decodeDeviceId(data, record_.rawIdBytes, record_.deviceId, sizeof(record_.deviceId),
                       record_.idTruncated);
  snprintf(record_.idError, sizeof(record_.idError), "%s", error ? error : "");
  changed();
}

void Probe::portStatus(bool valid, uint8_t bits, const char* error) {
  if (!kProbeOnly || !mutex_) return;
  Lock lock(mutex_);
  const char* message = error ? error : "";
  if (record_.statusValid == valid && record_.portBits == bits &&
      strcmp(record_.statusError, message) == 0) return;
  record_.statusValid = valid;
  record_.portBits = bits;
  snprintf(record_.statusError, sizeof(record_.statusError), "%s", message);
  changed();
}

void Probe::disconnected() {
  if (!kProbeOnly || !mutex_) return;
  Lock lock(mutex_);
  connected_ = false;
}

void Probe::tick() {
  if (!kProbeOnly || !mutex_ || !storageReady_) return;
  auto* packet = static_cast<l310::ProbePacket*>(nullptr);
  uint32_t generation = 0;
  uint8_t destination = 0;
  {
    Lock lock(mutex_);
    if (!hasReport_ || generation_ == savedGeneration_ ||
        !l310::elapsed(millis(), lastChangeMs_, 750) ||
        (lastAttemptMs_ && !l310::elapsed(millis(), lastAttemptMs_, 3000))) return;
    packet = new (std::nothrow) l310::ProbePacket;
    if (!packet) return;
    packet->sequence = sequence_ + 1;
    packet->record = record_;
    generation = generation_;
    destination = slot_ == 0 ? 1 : 0;
    lastAttemptMs_ = millis();
  }
  if (!state.beginStorage()) { delete packet; return; }
  l310::sealProbePacket(*packet);
  File file = LittleFS.open("/probe-save.tmp", FILE_WRITE);
  bool okay = file && file.write(reinterpret_cast<const uint8_t*>(packet),
                                 sizeof(*packet)) == sizeof(*packet);
  if (file) { file.flush(); file.close(); }
  File check = LittleFS.open("/probe-save.tmp", FILE_READ);
  auto* verify = new (std::nothrow) l310::ProbePacket;
  okay = okay && check && verify && check.size() == sizeof(*verify) &&
         check.read(reinterpret_cast<uint8_t*>(verify), sizeof(*verify)) == sizeof(*verify) &&
         l310::validProbePacket(*verify) && verify->sequence == packet->sequence;
  check.close();
  delete verify;
  if (okay) {
    // Replace only the inactive slot; the previous valid report survives power loss.
    LittleFS.remove(slotPath(destination));
    okay = LittleFS.rename("/probe-save.tmp", slotPath(destination));
  }
  {
    Lock lock(mutex_);
    if (okay) {
      slot_ = destination;
      sequence_ = packet->sequence;
      savedGeneration_ = generation;
      error_[0] = '\0';
    } else {
      snprintf(error_, sizeof(error_), "探针报告写入失败，旧报告仍保留");
    }
  }
  delete packet;
  state.endStorage();
  logf(okay ? "INFO" : "ERROR", "PROBE report flash commit=%s sequence=%lu",
       okay ? "PASS" : "FAIL", static_cast<unsigned long>(sequence_));
}

cJSON* Probe::json() {
  cJSON* root = cJSON_CreateObject();
  if (!root) return nullptr;
  cJSON_AddBoolToObject(root, "enabled", kProbeOnly);
  if (!kProbeOnly || !mutex_) return root;
  auto* copy = new (std::nothrow) l310::ProbeRecord;
  if (!copy) { cJSON_Delete(root); return nullptr; }
  {
    Lock lock(mutex_);
    cJSON_AddBoolToObject(root, "hasReport", hasReport_);
    cJSON_AddBoolToObject(root, "connected", connected_);
    cJSON_AddBoolToObject(root, "seenThisBoot", seenThisBoot_);
    cJSON_AddBoolToObject(root, "storageReady", storageReady_);
    cJSON_AddBoolToObject(root, "saved", hasReport_ && generation_ == savedGeneration_);
    cJSON_AddNumberToObject(root, "sequence", sequence_);
    cJSON_AddStringToObject(root, "error", error_);
    *copy = record_;
    if (!hasReport_) { delete copy; return root; }
  }
  cJSON* report = cJSON_AddObjectToObject(root, "report");
  cJSON_AddNumberToObject(report, "schema", 1);
  cJSON_AddNumberToObject(report, "capturedUptimeMs", copy->capturedUptimeMs);
  cJSON_AddNumberToObject(report, "vid", copy->vid);
  cJSON_AddNumberToObject(report, "pid", copy->pid);
  cJSON_AddNumberToObject(report, "address", copy->address);
  cJSON_AddStringToObject(report, "speed", copy->speed == 1 ? "full/12Mbps" : "low/1.5Mbps");
  cJSON_AddNumberToObject(report, "activeConfiguration", copy->activeConfiguration);
  cJSON_AddStringToObject(report, "manufacturer", copy->manufacturer);
  cJSON_AddStringToObject(report, "product", copy->product);
  cJSON_AddStringToObject(report, "serial", copy->serial);
  cJSON_AddStringToObject(report, "deviceId", copy->deviceId);
  cJSON_AddStringToObject(report, "idError", copy->idError);
  cJSON_AddBoolToObject(report, "idTruncated", copy->idTruncated);
  cJSON_AddNumberToObject(report, "configurationBytes", copy->configurationBytes);
  cJSON_AddBoolToObject(report, "configurationTruncated",
                         copy->configurationBytes != copy->storedConfigurationBytes);
  cJSON_AddBoolToObject(report, "descriptorMalformed", copy->parsed.malformed);
  cJSON_AddBoolToObject(report, "entriesTruncated", copy->parsed.truncated);
  addHex(report, "deviceDescriptorHex", copy->deviceDescriptor, sizeof(copy->deviceDescriptor));
  addHex(report, "configurationHex", copy->configuration, copy->storedConfigurationBytes);
  addHex(report, "rawDeviceIdHex", copy->rawDeviceId, copy->rawIdBytes);
  char commands[256] = {};
  l310::deviceIdField(copy->deviceId, "CMD", commands, sizeof(commands));
  cJSON_AddStringToObject(report, "commands", commands);
  cJSON* interfaces = cJSON_AddArrayToObject(report, "interfaces");
  for (size_t i = 0; i < copy->parsed.interfaceCount; ++i) {
    const auto& entry = copy->parsed.interfaces[i];
    cJSON* item = cJSON_CreateObject();
    cJSON_AddNumberToObject(item, "number", entry.number);
    cJSON_AddNumberToObject(item, "alternate", entry.alternate);
    cJSON_AddNumberToObject(item, "class", entry.deviceClass);
    cJSON_AddNumberToObject(item, "subclass", entry.subclass);
    cJSON_AddNumberToObject(item, "protocol", entry.protocol);
    cJSON_AddNumberToObject(item, "endpoints", entry.endpoints);
    cJSON_AddItemToArray(interfaces, item);
  }
  cJSON* endpoints = cJSON_AddArrayToObject(report, "endpoints");
  for (size_t i = 0; i < copy->parsed.endpointCount; ++i) {
    const auto& entry = copy->parsed.endpoints[i];
    cJSON* item = cJSON_CreateObject();
    cJSON_AddNumberToObject(item, "interface", entry.interfaceNumber);
    cJSON_AddNumberToObject(item, "alternate", entry.alternate);
    cJSON_AddNumberToObject(item, "address", entry.address);
    cJSON_AddStringToObject(item, "direction", entry.address & 0x80 ? "IN" : "OUT");
    cJSON_AddNumberToObject(item, "type", entry.attributes & 3);
    cJSON_AddNumberToObject(item, "maxPacket", entry.maxPacket);
    cJSON_AddNumberToObject(item, "interval", entry.interval);
    cJSON_AddItemToArray(endpoints, item);
  }
  cJSON* port = cJSON_AddObjectToObject(report, "lastPortStatus");
  const auto bits = l310::decodePortStatus(copy->portBits);
  cJSON_AddBoolToObject(port, "valid", copy->statusValid);
  cJSON_AddNumberToObject(port, "raw", copy->portBits);
  cJSON_AddBoolToObject(port, "paperEmpty", bits.paperEmpty);
  cJSON_AddBoolToObject(port, "selected", bits.selected);
  cJSON_AddBoolToObject(port, "noError", bits.noError);
  cJSON_AddStringToObject(port, "error", copy->statusError);
  cJSON_AddNullToObject(report, "vbusVolts");
  delete copy;
  return root;
}

void Probe::printReport() {
  if (!kProbeOnly) return;
  cJSON* root = json();
  if (!root) return;
  char* text = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (text) {
    Serial.println("\r\nBEGIN_L310_PROBE_JSON");
    Serial.println(text);
    Serial.println("END_L310_PROBE_JSON");
    cJSON_free(text);
  }
}
}  // namespace app
