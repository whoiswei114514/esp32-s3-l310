#include "quiet_hours.h"

#if APP_PRODUCTION
#include "quiet_hours_core.h"
#include "state.h"
#include <Preferences.h>
#include <atomic>
#include <time.h>
#include "cJSON.h"
#include "esp_sntp.h"
#include "esp_timer.h"

namespace app {
namespace quiet_hours {
namespace {
SemaphoreHandle_t mutex = nullptr;
l310::QuietClock clock;
std::atomic<bool> requested{false};
bool started = false;
bool connected = false;
uint64_t lastAttemptMs = 0;
uint64_t lastTickMs = 0;
bool lastBlocked = false;
const char* servers[] = {"ntp.aliyun.com", "ntp.tencent.com", "time.cloudflare.com"};

class Lock {
 public:
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

uint64_t nowMs() { return esp_timer_get_time() / 1000ULL; }

void synchronized(struct timeval* value) {
  if (!value || !mutex) return;
  bool accepted;
  {
    Lock lock;
    accepted = clock.synchronize(value->tv_sec, nowMs());
  }
  logf(accepted ? "INFO" : "WARN", "SNTP time received accepted=%u epoch=%lld",
       accepted, static_cast<long long>(value->tv_sec));
}
}  // namespace

bool begin() {
  mutex = xSemaphoreCreateMutex();
  if (!mutex) return false;
  Preferences prefs;
  if (prefs.begin("l310-week", true)) {
    l310::WeeklySchedule stored;
    if (prefs.getBytesLength("schedule") == sizeof(stored) &&
        prefs.getBytes("schedule", &stored, sizeof(stored)) == sizeof(stored) &&
        stored.valid()) clock.schedule = stored;
    prefs.end();
  }
  state.setPrintPolicyCheck([]() {
    Lock lock;
    return clock.blocked(nowMs());
  });
  sntp_set_time_sync_notification_cb(synchronized);
  sntp_set_sync_interval(60 * 60 * 1000);
  return true;
}

bool save(const l310::WeeklySchedule& next) {
  if (!mutex || !next.valid() || !state.beginStorage()) return false;
  Preferences prefs;
  const bool opened = prefs.begin("l310-week", false);
  const bool saved = opened && prefs.putBytes("schedule", &next, sizeof(next)) == sizeof(next);
  if (opened) prefs.end();
  if (saved) {
    Lock lock;
    clock.schedule = next;
  }
  state.endStorage();
  return saved;
}

bool preview(unsigned& day, unsigned minute, bool& blocked) {
  if (!mutex) return false;
  Lock lock;
  const auto now = nowMs();
  if (!day && !clock.trusted(now)) return false;
  if (!day) day = clock.weekday(now);
  blocked = clock.schedule.contains(day, minute);
  return true;
}

bool requestSync() {
  if (!mutex) return false;
  Lock lock;
  if (!connected || nowMs() - lastAttemptMs < 15000) return false;
  requested.store(true);
  return true;
}

uint64_t trustedUtcMs(uint64_t& uptimeMs) {
  if (!mutex) {
    uptimeMs = nowMs();
    return 0;
  }
  Lock lock;
  uptimeMs = nowMs();
  return clock.trusted(uptimeMs)
      ? static_cast<uint64_t>(clock.syncEpoch) * 1000 + (uptimeMs - clock.syncMs)
      : 0;
}

void tick(bool stationConnected) {
  if (!mutex) return;
  const uint64_t now = nowMs();
  if (now - lastTickMs < 250) return;
  lastTickMs = now;
  bool attempt = false;
  bool trusted;
  bool quiet;
  {
    Lock lock;
    const bool joined = stationConnected && !connected;
    connected = stationConnected;
    trusted = clock.trusted(now);
    quiet = clock.blocked(now);
    attempt = connected && ((!started || joined || requested.exchange(false) ||
        (!trusted && now - lastAttemptMs >= 60000))) &&
        (!started || now - lastAttemptMs >= 15000);
    if (attempt) {
      lastAttemptMs = now;
      started = true;
    }
  }
  if (attempt) {
    if (!esp_sntp_enabled()) {
      esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
      for (unsigned i = 0; i < 3; ++i) esp_sntp_setservername(i, servers[i]);
      esp_sntp_init();
    } else sntp_restart();
    logf("INFO", "Network time synchronization requested; timezone=Asia/Shanghai");
  }
  const bool blocked = quiet;
  state.setPrintPolicy(trusted, quiet);
  if (blocked != lastBlocked) {
    lastBlocked = blocked;
    logf("INFO", "Print time policy blocked=%u trusted=%u quiet=%u", blocked, trusted, quiet);
  }
}

cJSON* json() {
  cJSON* body = cJSON_CreateObject();
  if (!body) return nullptr;
  cJSON_AddStringToObject(body, "timezone", "Asia/Shanghai");
  cJSON_AddStringToObject(body, "queueStorage", "sender");
  cJSON_AddNumberToObject(body, "deviceQueueSlots", 1);
  cJSON_AddNumberToObject(body, "maxHoldMs", static_cast<double>(l310::kHeldLimitMs));
  cJSON_AddNumberToObject(body, "freshnessMs", static_cast<double>(l310::kTimeFreshMs));
  if (!mutex) {
    cJSON_AddBoolToObject(body, "trusted", false);
    cJSON_AddBoolToObject(body, "blocked", false);
    cJSON_AddStringToObject(body, "state", "unavailable");
    return body;
  }
  Lock lock;
  const uint64_t now = nowMs();
  const bool trusted = clock.trusted(now);
  const int64_t epoch = clock.epoch(now);
  const auto& schedule = clock.schedule;
  char display[12];
  auto format = [&](unsigned minute) {
    snprintf(display, sizeof(display), "%02u:%02u", minute / 60, minute % 60);
    return display;
  };
  cJSON_AddStringToObject(body, "quietStart", format(schedule.start));
  cJSON_AddStringToObject(body, "quietEnd", format(schedule.end));
  cJSON_AddNumberToObject(body, "days", schedule.days);
  cJSON_AddBoolToObject(body, "enabled", schedule.enabled);
  const bool quiet = clock.blocked(now);
  cJSON_AddBoolToObject(body, "trusted", trusted);
  cJSON_AddBoolToObject(body, "quiet", quiet);
  cJSON_AddBoolToObject(body, "blocked", quiet);
  cJSON_AddBoolToObject(body, "networkConnected", connected);
  cJSON_AddStringToObject(body, "state", trusted ? "synced" : epoch ? "stale" : "unsynced");
  cJSON_AddNumberToObject(body, "epoch", static_cast<double>(epoch));
  if (epoch) {
    const time_t local = epoch + l310::kChinaOffsetSeconds;
    struct tm info = {};
    gmtime_r(&local, &info);
    char text[32];
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &info);
    cJSON_AddStringToObject(body, "localTime", text);
    cJSON_AddNumberToObject(body, "syncAgeMs", static_cast<double>(now - clock.syncMs));
    cJSON_AddNumberToObject(body, "weekday", clock.weekday(now));
    const int32_t remaining = quiet ? schedule.remaining(clock.weekday(now),
        (epoch + l310::kChinaOffsetSeconds) % 86400) : 0;
    if (remaining < 0) cJSON_AddNullToObject(body, "releaseInSeconds");
    else cJSON_AddNumberToObject(body, "releaseInSeconds", remaining);
  } else cJSON_AddNullToObject(body, "localTime");
  cJSON* list = cJSON_AddArrayToObject(body, "servers");
  for (const char* server : servers) cJSON_AddItemToArray(list, cJSON_CreateString(server));
  return body;
}
}  // namespace quiet_hours
}  // namespace app
#endif
