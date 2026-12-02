#pragma once

#include <Arduino.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "config.h"
#include "core.h"

namespace app {

enum class JobPhase : uint8_t { Idle, Receiving, Draining, Forwarded, Failed, Canceled, Held };
enum class JobSource : uint8_t { Tcp, Maintenance, PhotoTest, Ipp };
const char* phaseName(JobPhase phase);

struct Job {
  uint32_t id = 0;
  JobPhase phase = JobPhase::Idle;
  JobSource source = JobSource::Tcp;
  uint32_t startedMs = 0;
  uint32_t endedMs = 0;
  uint64_t received = 0;
  uint64_t forwarded = 0;
  uint64_t replied = 0;
  uint64_t usbOutWaitMs = 0;
  uint32_t usbOutMaxMs = 0;
  uint32_t usbOutTransfers = 0;
  uint64_t usbReplyBytes = 0;
  uint32_t usbInTransfers = 0;
  bool quietConfirmed = false;
  char peer[24] = {};
  char reason[128] = {};
};

struct Printer {
  bool hostReady = false;
  bool connected = false;
  bool ready = false;
  bool fault = false;
  bool statusValid = false;
  bool statusUnsupported = false;
  bool idTruncated = false;
  uint8_t portBits = 0;
  uint32_t statusMs = 0;
  uint16_t vid = 0;
  uint16_t pid = 0;
  l310::PrinterInterface interface;
  char deviceId[256] = {};
  char model[64] = {};
  char commands[80] = {};
  char error[128] = {};
};

struct LogEntry {
  uint32_t ms = 0;
  char level[8] = {};
  char text[144] = {};
};

struct LogContext {
  uint32_t jobId = 0;
  uint64_t received = 0;
  uint64_t forwarded = 0;
  uint64_t replied = 0;
  uint64_t usbWaitMs = 0;
  uint32_t usbMaxMs = 0;
  uint32_t queued = 0;
  uint32_t failures = 0;
  int32_t rssi = 0;
  uint32_t disconnectReason = 0;
  uint8_t phase = 0;
  uint8_t portStatus = 0;
  bool active = false;
  bool printerConnected = false;
  bool printerFault = false;
  bool portStatusFresh = false;
  bool stationConnected = false;
  bool recoveryRequired = false;
  bool storageBusy = false;
  bool networkBusy = false;
  bool configPending = false;
};

struct Snapshot {
  ApSettings settings;
  StationStatus station;
  Printer printer;
  Job job;
  Job history[kHistoryCount];
  LogEntry logs[kLogCount];
  size_t historyCount = 0;
  size_t logCount = 0;
  size_t queued = 0;
  size_t capacity = 0;
  size_t replyQueued = 0;
  bool active = false;
  bool inputClosed = true;
  bool tcpClosed = true;
  bool outBusy = false;
  bool inBusy = false;
  bool abortRequested = false;
  bool recoveryRequired = false;
  bool apReady = false;
  bool configPending = false;
  bool rebootPending = false;
  bool storageBusy = false;
  bool networkBusy = false;
  bool logExporting = false;
  uint8_t stations = 0;
  uint32_t totalJobs = 0;
  uint32_t totalFailures = 0;
  uint32_t outStartedMs = 0;
  uint64_t lastActivityMs = 0;
  uint64_t recoveryRemainingMs = 0;
  bool recoveryCounting = false;
  uint32_t recoveryAutoReleases = 0;
  char apIp[16] = "192.168.4.1";

  bool networkReady() const { return apReady || station.connected; }
};

struct TransportSnapshot {
  Job job;
  size_t queued = 0;
  size_t capacity = 0;
  bool active = false;
  bool inputClosed = true;
  bool outBusy = false;
  bool abortRequested = false;
  bool storageBusy = false;
  uint32_t outStartedMs = 0;
};

class State {
 public:
  bool begin();
  void snapshot(Snapshot& result);
  void transportSnapshot(TransportSnapshot& result);
  void logContext(LogContext& result);
  void setNetwork(const ApSettings& settings, bool ready, uint8_t stations);
  void setStation(const StationStatus& status);
  void setAccessPointIp(const char* ip);
  void setPrinter(const Printer& printer);
  bool startJob(const char* peer, uint32_t& id, JobSource source = JobSource::Tcp,
                uint64_t expectedActivityMs = UINT64_MAX);
  void setPrintPolicy(bool trusted, bool quiet);
  void setPrintPolicyCheck(bool (*check)());
  bool heldChallenge(uint32_t id, uint64_t nonce);
  bool confirmHeld(uint32_t id, uint64_t nonce);
  void restoreRecovery();
  bool jobActive(uint32_t id);
  JobPhase jobPhase(uint32_t id);
  size_t inputSpace();
  bool appendInput(uint32_t id, const uint8_t* data, size_t length);
  void inputEof(uint32_t id);
  void tcpClosed(uint32_t id);
  void abortJob(const char* reason, bool canceled = false);
  void abortJob(uint32_t id, const char* reason, bool canceled = false);
  size_t prepareOutput(uint8_t* target, size_t capacity, uint32_t& id);
  void completeOutput(uint32_t id, bool completed, size_t actual, size_t requested,
                      const char* error);
  bool prepareInput();
  void completeInput(const uint8_t* data, size_t length, bool completed,
                     bool intentionalCancel, const char* error);
  size_t peekReply(uint8_t* data, size_t capacity);
  void consumeReply(uint32_t id, size_t length);
  void discardReplies();
  void finishIfPossible();
  bool clearRecovery();
  void noteUserActivity();
  bool tickRecovery();
  bool scheduleSettings(const ApSettings& settings);
  bool takeSettings(ApSettings& settings);
  bool scheduleStationSettings(const StationSettings& settings);
  bool takeStationSettings(StationSettings& settings);
  void settingsApplied();
  bool scheduleReboot();
  bool beginStorage();
  void endStorage();
  bool finishStorageForReboot();
  bool beginNetwork();
  void endNetwork();
  bool beginLogExport();
  void endLogExport();
  void pushLog(const LogEntry& entry);

 private:
  void archiveLocked();
  void abortLocked(const char* reason, bool canceled);
  bool recoveryBusyLocked() const;
  uint64_t recoveryIdleSinceMs_ = 0;
  SemaphoreHandle_t mutex_ = nullptr;
  l310::ByteRing output_;
  l310::ByteRing replies_;
  uint8_t* outputMemory_ = nullptr;
  uint8_t* replyMemory_ = nullptr;
  Snapshot value_;
  ApSettings pendingSettings_;
  StationSettings pendingStation_;
  bool stationSettingsPending_ = false;
  bool settingsTaken_ = false;
  bool canceled_ = false;
  bool timeTrusted_ = !kProduction;
  bool quiet_ = false;
  uint64_t confirmationNonce_ = 0;
  uint64_t confirmationDeadlineMs_ = 0;
  uint64_t heldStartedMs_ = 0;
  bool (*printPolicyCheck_)() = nullptr;
};

extern State state;
extern QueueHandle_t serialLogs;
void logf(const char* level, const char* format, ...);
}  // namespace app
