#pragma once
#include <stdint.h>
#include <stdio.h>
#include <new>

extern uint64_t testClockMs;
inline uint32_t millis() { return static_cast<uint32_t>(testClockMs); }
