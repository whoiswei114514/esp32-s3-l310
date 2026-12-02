#pragma once

#include <stddef.h>
#include <stdint.h>

namespace l310 {

// 纯算法模块不依赖 Arduino，可在电脑上测试描述符和大数据缓冲边界。
class ByteRing {
 public:
  void init(uint8_t* data, size_t capacity);
  size_t size() const { return used_; }
  size_t capacity() const { return capacity_; }
  size_t free() const { return capacity_ - used_; }
  size_t write(const uint8_t* source, size_t length);
  size_t peek(uint8_t* target, size_t length) const;
  size_t consume(size_t length);
  size_t read(uint8_t* target, size_t length);
  void clear();

 private:
  uint8_t* data_ = nullptr;
  size_t capacity_ = 0;
  size_t head_ = 0;
  size_t used_ = 0;
};

struct PrinterInterface {
  bool valid = false;
  uint8_t number = 0;
  uint8_t alternate = 0;
  uint8_t protocol = 0;
  uint8_t outAddress = 0;
  uint8_t inAddress = 0;
  uint16_t outMaxPacket = 0;
  uint16_t inMaxPacket = 0;
};

// 只接受 Printer Class 07/01 的原始单向/双向协议，不误选 IEEE 1284.4。
bool findPrinterInterface(const uint8_t* descriptor, size_t length,
                          PrinterInterface& result);

struct PortStatus {
  bool paperEmpty;
  bool selected;
  bool noError;
};
PortStatus decodePortStatus(uint8_t value);

// IEEE 1284 Device ID 前两字节为大端总长度，不是 C 字符串。
size_t decodeDeviceId(const uint8_t* source, size_t actualLength,
                      char* target, size_t capacity, bool& truncated);
bool deviceIdField(const char* source, const char* key,
                   char* target, size_t capacity);

// millis() 溢出时仍能正确计算短于 2^31 ms 的期限。
bool elapsed(uint32_t now, uint32_t then, uint32_t interval);
bool deadlineReached(uint32_t now, uint32_t deadline);
bool maintenanceDue(uint64_t now, uint64_t lastActivity, uint32_t intervalHours,
                    bool enabled, bool active);

}  // namespace l310
