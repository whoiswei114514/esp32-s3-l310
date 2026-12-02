#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace l310 {
struct OtaIdentity {
  char product[16];
  uint32_t slotBytes;
  uint32_t storageAddress;
  uint32_t storageBytes;
  uint32_t secondSlotAddress;
};
static_assert(sizeof(OtaIdentity) == 32, "OTA product descriptor must be 32 bytes");

constexpr size_t kOtaIdentityOffset = 24 + 8 + 256;
constexpr size_t kOtaPrefixBytes = kOtaIdentityOffset + sizeof(OtaIdentity);
constexpr uint32_t kOtaSlotBytes = 0x300000;
constexpr uint32_t kOtaStorageAddress = 0x310000;
constexpr uint32_t kOtaStorageBytes = 0x9F0000;
constexpr uint32_t kOtaSecondSlotAddress = 0xD00000;
constexpr char kOtaProduct[16] = "L310-S3-OTA1";

inline uint32_t otaLe32(const uint8_t* bytes) {
  return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) |
      (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
}

inline bool validOtaPrefix(const uint8_t* bytes, size_t available, size_t imageBytes) {
  if (!bytes || available < kOtaPrefixBytes || imageBytes <= kOtaPrefixBytes ||
      imageBytes > kOtaSlotBytes || bytes[0] != 0xe9 ||
      !bytes[1] || bytes[1] > 16 || bytes[12] != 9 || bytes[13] != 0 ||
      bytes[23] != 1 || otaLe32(bytes + 32) != 0xabcd5432) return false;
  const uint32_t segmentBytes = otaLe32(bytes + 28);
  if (segmentBytes < 256 + sizeof(OtaIdentity) || segmentBytes > imageBytes - 32) return false;
  const uint8_t* identity = bytes + kOtaIdentityOffset;
  return memcmp(identity, kOtaProduct, sizeof(kOtaProduct)) == 0 &&
      otaLe32(identity + 16) == kOtaSlotBytes &&
      otaLe32(identity + 20) == kOtaStorageAddress &&
      otaLe32(identity + 24) == kOtaStorageBytes &&
      otaLe32(identity + 28) == kOtaSecondSlotAddress;
}

inline bool otaPasswordsEqual(const char* supplied, const char* expected) {
  if (!supplied || !expected) return false;
  const size_t a = strnlen(supplied, 64), b = strnlen(expected, 64);
  if (a >= 64 || b >= 64) return false;
  uint32_t different = uint32_t(a ^ b);
  for (size_t i = 0; i < 64; ++i) {
    const uint8_t x = i < a ? uint8_t(supplied[i]) : 0;
    const uint8_t y = i < b ? uint8_t(expected[i]) : 0;
    different |= x ^ y;
  }
  return different == 0 && b >= 8;
}
}  // namespace l310
