#pragma once
#include "state.h"
#include <cstring>

inline app::Printer testPrinter() {
  app::Printer p;
  p.connected = p.hostReady = p.ready = true;
  p.vid = 0x04b8;
  p.pid = 0x007b;
  p.interface = {true, 0, 0, 2, 0x04, 0x83, 64, 64};
  std::strcpy(p.model, "L310 Series");
  return p;
}
