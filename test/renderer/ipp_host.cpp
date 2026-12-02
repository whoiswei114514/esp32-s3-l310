#include "airprint.h"
#include "raster_driver.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cstring>
#include <thread>

namespace {
std::filesystem::path directory;
FILE* output = nullptr;
unsigned sequence = 0;
std::atomic<bool> blocked{false};
std::atomic<bool> canceled{false};
std::atomic<int> failureMode{0};
void status(void*, airprint_status_t* value) {
  value->connected = true;
  value->busy = blocked.load();
}
int open(void*) {
  canceled.store(false);
  const auto path = directory / ("job-" + std::to_string(++sequence) + ".prn");
  output = std::fopen(path.c_str(), "wb");
  return output ? 0 : -1;
}
int write(void*, const uint8_t* bytes, size_t length) {
  if (canceled.load()) return -1;
  if (failureMode.load() == 2 && output && std::ftell(output) >= 4096) return -1;
  if (failureMode.load() == 3) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  return output && std::fwrite(bytes, 1, length, output) == length ? 0 : -1;
}
int close(void*, bool okay) {
  const bool flushed = output && std::fclose(output) == 0;
  output = nullptr;
  return okay && flushed && failureMode.load() != 1 ? 0 : -1;
}
void cancel(void*) { canceled.store(true); }
bool testControl(void*, airprint_http_t* h, const char* method, const char* path) {
  if (std::strcmp(method, "GET")) return false;
  int mode = -1;
  if (!std::strcmp(path, "/test/reset")) mode = 0;
  if (!std::strcmp(path, "/test/fail-close")) mode = 1;
  if (!std::strcmp(path, "/test/fail-write")) mode = 2;
  if (!std::strcmp(path, "/test/slow")) mode = 3;
  if (mode < 0) return false;
  failureMode.store(mode);
  airprint_http_send(h, "200 OK", "text/plain", "OK", 2);
  return true;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const int port = std::atoi(argv[1]);
  if (port < 10000 || port > 65535) return 2;
  directory = argv[2];
  std::filesystem::create_directories(directory);
  static airprint_config_t config{};
  config.name = "L310 host verification";
  config.make_model = "EPSON L310 Series";
  config.uuid = "f12ac7b0-0000-4000-8000-000000000001";
  config.device_id = "MFG:EPSON;MDL:L310 Series;";
  config.port = port;
  config.driver = &l310::rasterDriver;
  config.get_status = status;
  config.job_open = open;
  config.job_write = write;
  config.job_close = close;
  config.job_cancel = cancel;
  config.http_handler = testControl;
  if (airprint_start(&config)) return 1;
  std::printf("HOST IPP 127.0.0.1:%d; writes files only, no USB\n", port);
  std::fflush(stdout);
  for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}
