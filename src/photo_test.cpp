#include "photo_test.h"

#if APP_PHOTO_TEST
#include "photo_asset.h"
#include "photo_core.h"
#include "print_stream.h"
#include "state.h"
#include <LittleFS.h>
#include <Preferences.h>
#include <atomic>
#include <new>
#include <string.h>
#include "mbedtls/sha256.h"
#include "esp_system.h"

namespace app {
namespace photo_test {
namespace {
enum class Phase : uint8_t { Waiting, Checking, Streaming, Draining, Review, Failed, Passed };
struct Record {
  uint32_t schema = 1;
  char imageHash[65] = {};
  bool attempted = false;
  bool passed = false;
  bool reviewed = false;
  uint32_t attempts = 0;
  uint64_t received = 0;
  uint64_t forwarded = 0;
  char message[192] = {};
};
struct Status {
  Phase phase = Phase::Waiting;
  bool busy = false;
  bool uploading = false;
  bool fileReady = false;
  uint32_t jobId = 0;
  uint32_t stackFree = 0;
  uint64_t checkedBytes = 0;
  size_t workspaceBytes = 0;
  size_t filesystemBytes = 0;
  size_t filesystemUsed = 0;
  char message[192] = "Waiting for the stored 360 DPI page";
};
struct StreamContext {
  File file;
  uint32_t jobId = 0;
  bool dry = true;
  uint32_t lastUpdate = 0;
  mbedtls_sha256_context hash;
};
SemaphoreHandle_t mutex = nullptr;
Record record;
Status status;
Snapshot workerView;
std::atomic<bool> validationRequested{true};
uint32_t printerReadySince = 0;
uint8_t replyBuffer[kReplyChunk];
mbedtls_sha256_context uploadHash;
size_t uploadedBytes = 0;
bool uploadHashOkay = false;
const char* const recordKey = "ab1d7e9cf40a20";

class Lock {
 public:
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

const char* phaseName(Phase phase) {
  const char* names[] = {"waiting", "checking", "streaming", "draining", "review", "failed", "passed"};
  return names[static_cast<unsigned>(phase)];
}

void hexDigest(const uint8_t digest[32], char text[65]) {
  for (size_t i = 0; i < 32; ++i) snprintf(text + 2 * i, 3, "%02x", digest[i]);
}

bool saveRecord() {
  Preferences preferences;
  if (!preferences.begin("l310-photo", false)) return false;
  const bool saved = preferences.putBytes(recordKey, &record, sizeof(record)) == sizeof(record);
  preferences.end();
  return saved;
}

void setPhase(Phase phase, bool busy, const char* message) {
  Lock lock;
  status.phase = phase;
  status.busy = busy;
  snprintf(status.message, sizeof(status.message), "%s", message);
}

void consumeReplies(uint32_t id) {
  const size_t bytes = state.peekReply(replyBuffer, sizeof(replyBuffer));
  if (bytes) state.consumeReply(id, bytes);
}

bool ownsJob(uint32_t id) {
  state.snapshot(workerView);
  return workerView.active && workerView.job.id == id && !workerView.abortRequested;
}

bool hashStoredFile(File& file) {
  if (!file || file.size() != photo_asset::compressedBytes) return false;
  mbedtls_sha256_context hash;
  mbedtls_sha256_init(&hash);
  bool okay = mbedtls_sha256_starts_ret(&hash, 0) == 0;
  uint8_t buffer[1024];
  file.seek(0);
  while (okay && file.available()) {
    const size_t count = file.read(buffer, sizeof(buffer));
    okay = count && mbedtls_sha256_update_ret(&hash, buffer, count) == 0;
    vTaskDelay(1);
  }
  uint8_t digest[32] = {};
  char text[65] = {};
  okay = okay && mbedtls_sha256_finish_ret(&hash, digest) == 0;
  mbedtls_sha256_free(&hash);
  hexDigest(digest, text);
  file.seek(0);
  return okay && strcmp(text, photo_asset::compressedSha256) == 0;
}

int readPage(void* argument, uint8_t* data, size_t length) {
  auto* context = static_cast<StreamContext*>(argument);
  return context->file.read(data, length);
}

bool canceled(void* argument) {
  auto* context = static_cast<StreamContext*>(argument);
  return !context->dry && !ownsJob(context->jobId);
}

bool writePage(void* argument, const uint8_t* data, size_t length) {
  auto* context = static_cast<StreamContext*>(argument);
  if (mbedtls_sha256_update_ret(&context->hash, data, length) != 0) return false;
  if (context->dry) return true;
  size_t sent = 0;
  while (sent < length) {
    if (!ownsJob(context->jobId)) return false;
    consumeReplies(context->jobId);
    size_t count = state.inputSpace();
    if (count > length - sent) count = length - sent;
    if (count) {
      if (!state.appendInput(context->jobId, data + sent, count)) return false;
      sent += count;
    }
    vTaskDelay(1);
  }
  return true;
}

void progress(void* argument, uint64_t, uint64_t decoded) {
  auto* context = static_cast<StreamContext*>(argument);
  const uint32_t now = millis();
  if (!l310::elapsed(now, context->lastUpdate, 500)) return;
  context->lastUpdate = now;
  if (!context->dry) state.snapshot(workerView);
  Lock lock;
  status.stackFree = uxTaskGetStackHighWaterMark(nullptr);
  if (context->dry) status.checkedBytes = decoded;
  else {
    record.received = workerView.job.received;
    record.forwarded = workerView.job.forwarded;
  }
}

void yieldStream(void*) { vTaskDelay(1); }

bool decodePage(StreamContext& context, l310::StreamResult& result) {
  mbedtls_sha256_init(&context.hash);
  bool okay = mbedtls_sha256_starts_ret(&context.hash, 0) == 0;
  l310::StreamHooks hooks;
  hooks.context = &context;
  hooks.read = readPage;
  hooks.write = writePage;
  hooks.canceled = canceled;
  hooks.progress = progress;
  hooks.yield = yieldStream;
  okay = okay && l310::inflatePrint(hooks, photo_asset::compressedBytes,
                                   photo_asset::rawBytes, photo_asset::rawCrc32, result);
  uint8_t digest[32] = {};
  char digestHex[65] = {};
  okay = okay && mbedtls_sha256_finish_ret(&context.hash, digest) == 0;
  mbedtls_sha256_free(&context.hash);
  hexDigest(digest, digestHex);
  if (okay && strcmp(digestHex, photo_asset::rawSha256) != 0) {
    snprintf(result.error, sizeof(result.error), "Decompressed page SHA-256 mismatch");
    okay = false;
  }
  context.file.close();
  return okay;
}

void validatePage() {
  if (!state.beginStorage()) return;
  validationRequested.store(false);
  setPhase(Phase::Checking, true, "Verifying the stored page without sending USB print data");
  StreamContext context;
  context.file = LittleFS.open(photo_asset::filePath, FILE_READ);
  bool okay = hashStoredFile(context.file);
  l310::StreamResult result;
  if (okay) okay = decodePage(context, result);
  else context.file.close();
  {
    Lock lock;
    status.fileReady = okay;
    status.busy = false;
    status.checkedBytes = result.decoded;
    status.workspaceBytes = result.workspaceBytes;
    status.filesystemBytes = LittleFS.totalBytes();
    status.filesystemUsed = LittleFS.usedBytes();
    status.phase = record.attempted ? record.passed ? Phase::Passed : Phase::Failed : Phase::Waiting;
    snprintf(status.message, sizeof(status.message), "%s",
             okay ? record.attempted ? "Stored page verified; automatic replay disabled" :
                                      "Stored 360 DPI page verified; waiting for L310"
                  : result.error[0] ? result.error : "Install the verified compressed photo page");
  }
  state.endStorage();
  logf(okay ? "INFO" : "WARN", "Photo dry verification=%u raw=%llu CRC=%08lx workspace=%u; no USB print data",
       okay, static_cast<unsigned long long>(result.decoded),
       static_cast<unsigned long>(result.crc32), static_cast<unsigned>(result.workspaceBytes));
}

void printPage() {
  uint32_t id = 0;
  state.snapshot(workerView);
  if (!l310::isPhotoTestL310(workerView.printer.vid, workerView.printer.pid,
                           workerView.printer.model, workerView.printer.interface) ||
      !state.startJob("Stored A4 photo", id, JobSource::PhotoTest)) return;
  bool latched;
  {
    Lock lock;
    record.attempted = true;
    record.passed = record.reviewed = false;
    record.received = record.forwarded = 0;
    ++record.attempts;
    snprintf(record.message, sizeof(record.message), "Attempt recorded before the first print byte");
    status.jobId = id;
    status.busy = true;
    latched = saveRecord();
  }
  if (!latched) {
    state.abortJob(id, "Photo attempt could not be saved; no print bytes sent");
    setPhase(Phase::Draining, true, "NVS latch write failed; no print bytes sent");
    return;
  }
  logf("INFO", "Photo #%lu latch saved; stored A4 Color %ux%u DPI; raw=%lu",
       static_cast<unsigned long>(id), photo_asset::dpiX, photo_asset::dpiY,
       static_cast<unsigned long>(photo_asset::rawBytes));
  setPhase(Phase::Streaming, true, "Decompressing the stored colour page and forwarding to USB");
  StreamContext context;
  context.dry = false;
  context.jobId = id;
  context.file = LittleFS.open(photo_asset::filePath, FILE_READ);
  l310::StreamResult result;
  const bool okay = context.file && decodePage(context, result);
  {
    Lock lock;
    status.workspaceBytes = result.workspaceBytes;
  }
  if (okay) {
    state.inputEof(id);
    setPhase(Phase::Draining, true, "Verified full page; waiting for USB acknowledgements");
  } else {
    const char* error = result.error[0] ? result.error : "Stored photo file could not be read";
    state.abortJob(id, error);
    setPhase(Phase::Draining, true, error);
  }
}

void updateCompletion() {
  uint32_t id;
  {
    Lock lock;
    id = status.jobId;
  }
  if (!id) return;
  consumeReplies(id);
  state.snapshot(workerView);
  const Job* job = nullptr;
  if (workerView.job.id == id) job = &workerView.job;
  else for (size_t i = 0; i < workerView.historyCount; ++i) {
    if (workerView.history[i].id == id) job = &workerView.history[i];
  }
  if (!job) return;
  {
    Lock lock;
    record.received = job->received;
    record.forwarded = job->forwarded;
  }
  if (workerView.active && workerView.job.id == id) return;
  if (!state.beginStorage()) return;
  {
    Lock lock;
    const bool complete = job->phase == JobPhase::Forwarded &&
        job->received == photo_asset::rawBytes && job->forwarded == photo_asset::rawBytes;
    status.phase = complete ? Phase::Review : Phase::Failed;
    status.busy = false;
    status.jobId = 0;
    snprintf(status.message, sizeof(status.message), "%s",
             complete ? "USB received the page; paper result requires human confirmation" : job->reason);
    snprintf(record.message, sizeof(record.message), "%s", status.message);
    if (!saveRecord()) logf("ERROR", "Photo completion record save failed; attempt latch remains set");
  }
  state.endStorage();
}

void task(void*) {
  for (;;) {
    {
      Lock lock;
      status.stackFree = uxTaskGetStackHighWaterMark(nullptr);
    }
    updateCompletion();
    state.snapshot(workerView);
    if (validationRequested.load() && !workerView.active) validatePage();
    bool attempted, fileReady, busy;
    {
      Lock lock;
      attempted = record.attempted;
      fileReady = status.fileReady;
      busy = status.busy;
    }
    state.snapshot(workerView);
    if (!attempted && fileReady && !busy) {
      const bool matching = workerView.printer.ready &&
          l310::isPhotoTestL310(workerView.printer.vid, workerView.printer.pid,
                              workerView.printer.model, workerView.printer.interface);
      const bool fresh = workerView.printer.statusValid &&
          !l310::elapsed(millis(), workerView.printer.statusMs, kStatusFreshMs);
      const auto port = l310::decodePortStatus(workerView.printer.portBits);
      if (!matching || (fresh && (port.paperEmpty || !port.selected || !port.noError))) {
        printerReadySince = 0;
        setPhase(Phase::Waiting, false, matching ? "Waiting for paper / printer ready state" :
                 "Waiting for matching EPSON L310 (04B8:007B)");
      } else if (!workerView.active && workerView.tcpClosed && !workerView.recoveryRequired &&
                 !workerView.configPending && !workerView.rebootPending && !workerView.storageBusy) {
        if (!printerReadySince) printerReadySince = millis();
        if (l310::elapsed(millis(), printerReadySince, 3000)) printPage();
      }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
}  // namespace

bool begin() {
  mutex = xSemaphoreCreateMutex();
  if (!mutex) return false;
  snprintf(record.imageHash, sizeof(record.imageHash), "%s", photo_asset::imageSha256);
  Preferences preferences;
  if (preferences.begin("l310-photo", true)) {
    Record stored;
    if (preferences.getBytesLength(recordKey) == sizeof(stored) &&
        preferences.getBytes(recordKey, &stored, sizeof(stored)) == sizeof(stored)) {
      stored.imageHash[64] = stored.message[191] = '\0';
      if (stored.schema == 1 && strcmp(stored.imageHash, photo_asset::imageSha256) == 0) record = stored;
    }
    preferences.end();
  }
  if (record.attempted) {
    status.phase = record.passed ? Phase::Passed : Phase::Failed;
    snprintf(status.message, sizeof(status.message), "%s",
             record.passed ? "Paper result confirmed" : "Previous attempt recorded; automatic replay disabled");
  }
  logf("INFO", "PHOTO TEST image=%s 360 DPI; autoReplay=%s; no maintenance printing",
       photo_asset::name, record.attempted ? "disabled" : "armed once");
  return xTaskCreatePinnedToCore(task, "photo_test", 12288, nullptr, 1, nullptr, 1) == pdPASS;
}

cJSON* json() {
  if (!mutex) return nullptr;
  Lock lock;
  cJSON* body = cJSON_CreateObject();
  if (!body) return nullptr;
  cJSON_AddStringToObject(body, "phase", phaseName(status.phase));
  cJSON_AddStringToObject(body, "message", status.message);
  cJSON_AddStringToObject(body, "image", photo_asset::name);
  cJSON_AddStringToObject(body, "imageSha256", photo_asset::imageSha256);
  cJSON_AddStringToObject(body, "rawSha256", photo_asset::rawSha256);
  cJSON_AddStringToObject(body, "compressedSha256", photo_asset::compressedSha256);
  cJSON_AddBoolToObject(body, "attempted", record.attempted);
  cJSON_AddBoolToObject(body, "passed", record.passed);
  cJSON_AddBoolToObject(body, "reviewed", record.reviewed);
  cJSON_AddBoolToObject(body, "busy", status.busy || validationRequested.load());
  cJSON_AddBoolToObject(body, "uploading", status.uploading);
  cJSON_AddBoolToObject(body, "fileReady", status.fileReady);
  cJSON_AddNumberToObject(body, "attempts", record.attempts);
  cJSON_AddNumberToObject(body, "received", static_cast<double>(record.received));
  cJSON_AddNumberToObject(body, "forwarded", static_cast<double>(record.forwarded));
  cJSON_AddNumberToObject(body, "rawBytes", photo_asset::rawBytes);
  cJSON_AddNumberToObject(body, "compressedBytes", photo_asset::compressedBytes);
  cJSON_AddNumberToObject(body, "checkedBytes", static_cast<double>(status.checkedBytes));
  cJSON_AddNumberToObject(body, "workspaceBytes", status.workspaceBytes);
  cJSON_AddNumberToObject(body, "filesystemBytes", status.filesystemBytes);
  cJSON_AddNumberToObject(body, "filesystemUsed", status.filesystemUsed);
  cJSON_AddNumberToObject(body, "filesystemFree", status.filesystemBytes - status.filesystemUsed);
  cJSON_AddNumberToObject(body, "imageWidth", photo_asset::imageWidth);
  cJSON_AddNumberToObject(body, "imageHeight", photo_asset::imageHeight);
  cJSON_AddNumberToObject(body, "dpiX", photo_asset::dpiX);
  cJSON_AddNumberToObject(body, "dpiY", photo_asset::dpiY);
  cJSON_AddNumberToObject(body, "imageWidthMm", photo_asset::imageWidthMm);
  cJSON_AddNumberToObject(body, "imageHeightMm", photo_asset::imageHeightMm);
  cJSON_AddNumberToObject(body, "taskStackFreeBytes", status.stackFree);
  cJSON_AddNumberToObject(body, "resetReason", esp_reset_reason());
  return body;
}

bool beginUpload(File& file, size_t bytes, char* error, size_t capacity) {
  if (bytes != photo_asset::compressedBytes || !state.beginStorage()) {
    snprintf(error, capacity, "Wrong compressed page size or printing/configuration is busy");
    return false;
  }
  bool allowed;
  {
    Lock lock;
    allowed = !status.busy && !status.uploading && !status.fileReady;
  }
  if (!allowed || !LittleFS.totalBytes() || LittleFS.exists(photo_asset::filePath) ||
      LittleFS.totalBytes() - LittleFS.usedBytes() < bytes + 65536) {
    state.endStorage();
    snprintf(error, capacity, "Page already installed, verification busy, or filesystem space is insufficient");
    return false;
  }
  LittleFS.remove(photo_asset::temporaryPath);
  file = LittleFS.open(photo_asset::temporaryPath, FILE_WRITE);
  if (!file) {
    state.endStorage();
    snprintf(error, capacity, "Compressed page file could not be created");
    return false;
  }
  mbedtls_sha256_init(&uploadHash);
  uploadHashOkay = mbedtls_sha256_starts_ret(&uploadHash, 0) == 0;
  uploadedBytes = 0;
  {
    Lock lock;
    status.uploading = status.busy = true;
    snprintf(status.message, sizeof(status.message), "Installing the stored 360 DPI page");
  }
  return true;
}

void hashUpload(const uint8_t* bytes, size_t length) {
  uploadedBytes += length;
  if (mbedtls_sha256_update_ret(&uploadHash, bytes, length) != 0) uploadHashOkay = false;
}

bool finishUpload(File& file, bool complete, char* error, size_t capacity) {
  file.flush();
  const size_t storedBytes = file.size();
  file.close();
  uint8_t digest[32] = {};
  char digestHex[65] = {};
  bool okay = complete && uploadHashOkay && uploadedBytes == photo_asset::compressedBytes &&
      storedBytes == photo_asset::compressedBytes && mbedtls_sha256_finish_ret(&uploadHash, digest) == 0;
  mbedtls_sha256_free(&uploadHash);
  hexDigest(digest, digestHex);
  okay = okay && strcmp(digestHex, photo_asset::compressedSha256) == 0 &&
      !LittleFS.exists(photo_asset::filePath) &&
      LittleFS.rename(photo_asset::temporaryPath, photo_asset::filePath);
  if (!okay) {
    LittleFS.remove(photo_asset::temporaryPath);
    snprintf(error, capacity, "Photo install failed; existing files were preserved");
  }
  {
    Lock lock;
    status.uploading = status.busy = false;
    status.fileReady = false;
    status.filesystemBytes = LittleFS.totalBytes();
    status.filesystemUsed = LittleFS.usedBytes();
    snprintf(status.message, sizeof(status.message), "%s",
             okay ? "Compressed page installed; dry verification pending" : error);
  }
  if (okay) validationRequested.store(true);
  state.endStorage();
  logf(okay ? "INFO" : "ERROR", "Photo install bytes=%u SHA-256 verified=%u",
       static_cast<unsigned>(uploadedBytes), okay);
  return okay;
}

bool requestDryRun() {
  Lock lock;
  if (status.busy || status.uploading) return false;
  validationRequested.store(true);
  return true;
}

bool rearm(char* error, size_t capacity) {
  auto* view = new (std::nothrow) Snapshot;
  if (!view) {
    snprintf(error, capacity, "Insufficient memory");
    return false;
  }
  state.snapshot(*view);
  const bool recovery = view->recoveryRequired;
  delete view;
  if (recovery || !state.beginStorage()) {
    snprintf(error, capacity, "Clear the interrupted printer job before rearming");
    return false;
  }
  bool saved = false;
  {
    Lock lock;
    if (!status.busy && status.fileReady) {
      const Record previous = record;
      record.attempted = record.passed = record.reviewed = false;
      record.received = record.forwarded = 0;
      record.message[0] = '\0';
      saved = saveRecord();
      if (!saved) record = previous;
      else {
        status.phase = Phase::Waiting;
        snprintf(status.message, sizeof(status.message), "Explicitly rearmed for one new A4 page");
      }
    }
  }
  state.endStorage();
  if (!saved) snprintf(error, capacity, "Rearm save failed or stored page is not ready");
  return saved;
}

bool confirm(bool passed, char* error, size_t capacity) {
  if (!state.beginStorage()) {
    snprintf(error, capacity, "Wait until the print transfer stops");
    return false;
  }
  bool saved = false;
  {
    Lock lock;
    if (record.attempted && !status.busy && (!passed ||
        (record.received == photo_asset::rawBytes && record.forwarded == photo_asset::rawBytes))) {
      const Record previous = record;
      record.passed = passed;
      record.reviewed = true;
      snprintf(record.message, sizeof(record.message), "%s",
               passed ? "Paper result confirmed by the operator" : "Paper result rejected by the operator");
      saved = saveRecord();
      if (!saved) record = previous;
      else {
        status.phase = passed ? Phase::Passed : Phase::Failed;
        snprintf(status.message, sizeof(status.message), "%s", record.message);
      }
    }
  }
  state.endStorage();
  if (!saved) snprintf(error, capacity, "No completed attempt is available for confirmation");
  return saved;
}

void printReport() {
  cJSON* body = json();
  char* text = body ? cJSON_PrintUnformatted(body) : nullptr;
  Serial.println("\r\nBEGIN_L310_PHOTO_JSON");
  Serial.println(text ? text : "{}");
  Serial.println("END_L310_PHOTO_JSON\r\n");
  if (text) cJSON_free(text);
  cJSON_Delete(body);
}
}  // namespace photo_test
}  // namespace app
#endif
