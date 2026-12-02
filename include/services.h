#pragma once

struct cJSON;

namespace app {
struct Printer;
bool startUsbPrinter();
bool startRawServer();
bool startWebServer();
void printDiagnostics();
void printBrowserBurst();
cJSON* usbControllerJson(const Printer& printer);
}  // namespace app
