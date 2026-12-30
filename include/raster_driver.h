#pragma once

#include "printer_driver.h"

namespace l310 {
extern const printer_driver_t rasterDriver;
bool setInk(unsigned c, unsigned m, unsigned y);
void readInk(uint8_t (&ink)[3]);
}
