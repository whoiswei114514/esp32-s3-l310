#pragma once

#include <stdint.h>

namespace l310 {
inline bool ipv4SubnetsOverlap(uint32_t left, uint32_t leftMask,
                               uint32_t right, uint32_t rightMask) {
  const uint32_t common = leftMask & rightMask;
  return (left & common) == (right & common);
}

inline uint32_t provisioningApAddress(uint32_t station, uint32_t stationMask) {
  const uint32_t candidates[] = {0xc0a80401, 0xac1e0401, 0x0a4d0401};
  for (const uint32_t candidate : candidates) {
    if (!station || !stationMask ||
        !ipv4SubnetsOverlap(candidate, 0xffffff00, station, stationMask)) return candidate;
  }
  return 0;
}

inline uint32_t stationRetryDelay(unsigned failures) {
  if (failures > 5) failures = 5;
  const uint32_t delay = 2000u << failures;
  return delay > 60000 ? 60000 : delay;
}
}  // namespace l310
