#ifdef ESP_PLATFORM
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdbool.h>
#include "esp_heap_caps.h"
#include "multi_heap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include "gp_memory_core.h"

static const size_t small_heap_bytes = 256 * 1024;
static const size_t small_allocation_limit = 8192;
static void* small_heap_memory;
static multi_heap_handle_t small_heap;
static bool curve_heap_active;
static portMUX_TYPE small_heap_lock = portMUX_INITIALIZER_UNLOCKED;

bool l310_gp_initialize_memory(void) {
  if (small_heap) return true;
  small_heap_memory = heap_caps_malloc(small_heap_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!small_heap_memory) return false;
  small_heap = multi_heap_register(small_heap_memory, small_heap_bytes);
  if (!small_heap) {
    heap_caps_free(small_heap_memory);
    small_heap_memory = NULL;
    return false;
  }
  multi_heap_set_lock(small_heap, &small_heap_lock);
  return true;
}

static bool in_small_heap(void* memory) {
  const uintptr_t address = (uintptr_t)memory;
  const uintptr_t start = (uintptr_t)small_heap_memory;
  return small_heap_memory && address >= start && address < start + small_heap_bytes;
}

static void allocation_failed(size_t bytes) {
  ets_printf("L310 GP allocation failed bytes=%u freePSRAM=%u largestPSRAM=%u internal=%u\n",
             (unsigned)bytes,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

static size_t allocation_size(size_t bytes) {
  size_t overhead = 0;
#if defined(CONFIG_HEAP_POISONING_LIGHT) || defined(CONFIG_HEAP_POISONING_COMPREHENSIVE)
  overhead = 2 * sizeof(uint32_t) + sizeof(size_t);
#if defined(CONFIG_HEAP_TASK_TRACKING)
  overhead += sizeof(TaskHandle_t);
#endif
#endif
  /* TLSF GoodFit bins include the SDK's poison header and tail. */
  return l310_gp_allocation_size(bytes, overhead);
}

void l310_gp_yield(unsigned index) {
  if ((index & 255u) == 0) vTaskDelay(1);
}

void* l310_gp_malloc(size_t bytes) {
  static unsigned allocations;
  if ((++allocations & 127u) == 0) vTaskDelay(1);
  const size_t padded = allocation_size(bytes);
  /* Persistent XML setup must not occupy the runtime curve scratch heap. */
  if (padded >= 512 * 1024) curve_heap_active = true;
  void* memory = padded && padded <= small_allocation_limit && small_heap && curve_heap_active ?
      multi_heap_malloc(small_heap, padded) : NULL;
  if (!memory && padded) memory = heap_caps_malloc(padded, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!memory && bytes) allocation_failed(bytes);
  return memory;
}

void* l310_gp_calloc(size_t count, size_t bytes) {
  if (count && bytes > SIZE_MAX / count) return NULL;
  void* memory = l310_gp_malloc(count * bytes);
  if (memory) memset(memory, 0, count * bytes);
  return memory;
}

void* l310_gp_realloc(void* memory, size_t bytes) {
  const size_t padded = allocation_size(bytes);
  if (bytes && !padded) {
    allocation_failed(bytes);
    return NULL;
  }
  const bool small = in_small_heap(memory);
  if (small && !padded) {
    multi_heap_free(small_heap, memory);
    return NULL;
  }
  void* resized = small && padded <= small_allocation_limit ?
      multi_heap_realloc(small_heap, memory, padded) : NULL;
  if (!resized && small) {
    resized = heap_caps_malloc(padded, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (resized) {
      const size_t old = multi_heap_get_allocated_size(small_heap, memory);
      memcpy(resized, memory, old < padded ? old : padded);
      multi_heap_free(small_heap, memory);
    }
  } else if (!small) {
    resized = heap_caps_realloc(memory, padded, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  if (!resized && bytes) allocation_failed(bytes);
  return resized;
}

void l310_gp_free(void* memory) {
  const bool small = in_small_heap(memory);
  if (small) multi_heap_free(small_heap, memory);
  else heap_caps_free(memory);
}

char* l310_gp_strdup(const char* text) {
  const size_t bytes = strlen(text) + 1;
  char* copy = l310_gp_malloc(bytes);
  if (copy) memcpy(copy, text, bytes);
  return copy;
}
#endif
