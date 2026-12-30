#pragma once
#include <deque>
#include <mutex>
#include <vector>
#include <cstring>
#include "FreeRTOS.h"
struct TestQueue {
  size_t capacity;
  size_t element;
  std::deque<std::vector<uint8_t>> items;
  std::mutex mutex;
  TestQueue(size_t count, size_t size) : capacity(count), element(size) {}
};
using QueueHandle_t = TestQueue*;
inline QueueHandle_t xQueueCreate(size_t capacity, size_t element) {
  return new TestQueue(capacity, element);
}
inline int xQueueSend(QueueHandle_t queue, const void* source, TickType_t) {
  std::lock_guard<std::mutex> lock(queue->mutex);
  if (queue->items.size() == queue->capacity) return pdFALSE;
  const auto* bytes = static_cast<const uint8_t*>(source);
  queue->items.emplace_back(bytes, bytes + queue->element);
  return pdTRUE;
}
inline int xQueueReceive(QueueHandle_t queue, void* target, TickType_t) {
  std::lock_guard<std::mutex> lock(queue->mutex);
  if (queue->items.empty()) return pdFALSE;
  std::memcpy(target, queue->items.front().data(), queue->element);
  queue->items.pop_front();
  return pdTRUE;
}
