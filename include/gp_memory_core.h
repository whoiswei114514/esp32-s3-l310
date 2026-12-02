#pragma once

#include <stddef.h>
#include <stdint.h>

static inline size_t l310_gp_allocation_size(size_t bytes, size_t overhead) {
  if (bytes < 32768) return bytes;
  if (bytes > SIZE_MAX - overhead) return 0;
  const size_t raw = bytes + overhead;
  size_t quantum = 1024;
  while (quantum <= raw / 64) quantum *= 2;
  if (raw > SIZE_MAX - (quantum - 1)) return 0;
  return ((raw + quantum - 1) & ~(quantum - 1)) - overhead;
}
