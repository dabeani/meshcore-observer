#pragma once

// Checks for a firmware image uploaded through the web portal (POST /api/firmware).
//
// The bytes arrive in chunks and are written straight into the inactive OTA slot,
// so everything here works on a stream: nothing is buffered beyond a short tail
// that lets a tag split across two chunks be seen whole. Pure logic, no ESP-IDF,
// so the decisions are host-tested (test/test_firmware_image_check).
//
// Two tags are looked for in the image, both plain NUL-terminated strings that a
// portal-capable build always carries:
//   "ota-compat:<gen>[+caps]"  (OtaChannel.h) - which state files the build reads
//   "ota-variant:<variant>/<board>" - the variants/<dir> and PlatformIO board it
//                                     was built for (two boards can share a dir)
// A target must read this node's state (gen >= own, caps kept), and should be
// built for the same variant. A missing tag means the image cannot be verified
// (stock MeshCore, or an observer build older than the upload feature); the
// operator may still flash it, but only by asking for it explicitly (force).

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "OtaChannel.h"

#define FW_VARIANT_TAG "ota-variant:"

namespace FirmwareImageCheck {

static const size_t kTail = 96;        // > longest tag + value, so a split tag is seen whole
static const size_t kPiece = 512;      // bytes scanned per step (stack-friendly)
static const size_t kVariantMax = 72;
static const size_t kHeaderLen = 16;

// ESP32 app image header (esp_app_format.h): magic, then chip_id at offset 12.
static const uint8_t kImageMagic = 0xE9;
static const size_t kChipIdOffset = 12;
// A merged image (bootloader + partition table + app at 0x0) carries the
// partition table magic 0xAA 0x50 at 0x8000. Flashed into an app slot it would
// never boot, so it is refused with a pointer to the right file.
static const uint32_t kPartitionTableOffset = 0x8000;
// ...and its app image header at the default factory/ota_0 offset. Requiring
// both keeps a plain app that happens to hold 0xAA 0x50 at 0x8000 flashable.
static const uint32_t kMergedAppOffset = 0x10000;

struct Scan {
  // First bytes of the image and the two bytes at kPartitionTableOffset,
  // collected across chunks: a chunk boundary can fall anywhere, including
  // inside the 16-byte header or between 0x8000 and 0x8001.
  uint8_t head[kHeaderLen] = {0};
  size_t head_len = 0;
  int16_t pt_magic[2] = {-1, -1};
  int16_t merged_app_magic = -1;
  uint8_t tail[kTail];
  size_t have = 0;
  bool compat_found = false;
  OtaCompat compat = {0, 0};
  bool variant_found = false;
  char variant[kVariantMax] = {0};
};

// Find "ota-variant:<name>" with a non-empty value terminated by NUL inside buf.
// Skips the bare FW_VARIANT_TAG search literal (followed directly by NUL).
static inline const char* findVariant(const uint8_t* buf, size_t len) {
  const size_t tag_len = sizeof(FW_VARIANT_TAG) - 1;
  for (size_t i = 0; i + tag_len < len; i++) {
    if (memcmp(buf + i, FW_VARIANT_TAG, tag_len) != 0) continue;
    const uint8_t first = buf[i + tag_len];
    if (first == 0) continue;
    if (memchr(buf + i + tag_len, 0, len - i - tag_len)) return (const char*)buf + i + tag_len;
  }
  return nullptr;
}

static inline bool validVariantName(const char* s) {
  size_t n = 0;
  for (; s[n]; n++) {
    const char c = s[n];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '/';
    if (!ok || n >= kVariantMax - 1) return false;
  }
  return n > 0;
}

static inline void scanWindow(Scan& s, const uint8_t* buf, size_t len) {
  if (!s.compat_found) {
    const char* v = ota_compat_find(buf, len);
    OtaCompat c;
    if (v && ota_compat_parse(v, &c)) {
      s.compat = c;
      s.compat_found = true;
    }
  }
  if (!s.variant_found) {
    const char* v = findVariant(buf, len);
    if (v && validVariantName(v)) {
      strncpy(s.variant, v, sizeof(s.variant) - 1);
      s.variant[sizeof(s.variant) - 1] = 0;
      s.variant_found = true;
    }
  }
}

// Record the header bytes and the partition-table probe bytes from the chunk
// that starts at image offset `index`.
static inline void observe(Scan& s, const uint8_t* data, size_t len, size_t index) {
  for (size_t i = 0; i < len && index + i < kHeaderLen; i++) {
    if (index + i == s.head_len) s.head[s.head_len++] = data[i];
  }
  for (int k = 0; k < 2; k++) {
    const size_t off = kPartitionTableOffset + (size_t)k;
    if (off >= index && off < index + len) s.pt_magic[k] = data[off - index];
  }
  if (kMergedAppOffset >= index && kMergedAppOffset < index + len) {
    s.merged_app_magic = data[kMergedAppOffset - index];
  }
}

static inline bool headerComplete(const Scan& s) { return s.head_len >= kHeaderLen; }

// A merged (full-flash) image: partition-table magic 0xAA 0x50 at 0x8000 and
// an app header at 0x10000. Decided once the byte at 0x10000 has arrived.
static inline bool isMergedImage(const Scan& s) {
  return s.pt_magic[0] == 0xAA && s.pt_magic[1] == 0x50 && s.merged_app_magic == kImageMagic;
}

// Feed the next chunk of the image.
static inline void feed(Scan& s, const uint8_t* data, size_t len) {
  uint8_t work[kTail + kPiece];
  while (len > 0 && !(s.compat_found && s.variant_found)) {
    const size_t n = len < kPiece ? len : kPiece;
    memcpy(work, s.tail, s.have);
    memcpy(work + s.have, data, n);
    const size_t total = s.have + n;
    scanWindow(s, work, total);
    const size_t keep = total < kTail ? total : kTail;
    memcpy(s.tail, work + total - keep, keep);
    s.have = keep;
    data += n;
    len -= n;
  }
}

// Header checks on the first bytes of the upload. own_chip_id is the running
// chip's esp_chip_id_t (CONFIG_IDF_FIRMWARE_CHIP_ID). Returns nullptr when fine.
static inline const char* checkHeader(const uint8_t* first, size_t len, uint16_t own_chip_id) {
  if (len < kChipIdOffset + 2) return "upload too short to be a firmware image";
  if (first[0] != kImageMagic) return "not an ESP32 firmware image (.bin)";
  const uint16_t chip = (uint16_t)(first[kChipIdOffset] | (first[kChipIdOffset + 1] << 8));
  if (chip != own_chip_id) return "image is built for a different ESP32 chip";
  return nullptr;
}

enum class Verdict : uint8_t {
  Ok,                 // tags present, compatible, same variant
  IncompatibleState,  // cannot read this node's state / drops a transport: flash only when forced
  WrongVariant,       // built for another board: flash only when forced
  Unverified,         // a tag is missing: flash only when forced
};

static inline Verdict decide(const Scan& s, const OtaCompat& own, const char* own_variant) {
  if (s.compat_found && !ota_compat_ok(own, s.compat)) return Verdict::IncompatibleState;
  if (!s.compat_found || !s.variant_found || !own_variant || !*own_variant) return Verdict::Unverified;
  if (strcmp(s.variant, own_variant) != 0) return Verdict::WrongVariant;
  return Verdict::Ok;
}

// Anything but Ok needs the operator's explicit confirmation (force). An image
// that is older than this node's state format is allowed too when forced: the
// operator may be deliberately downgrading and will reconfigure, which is no
// different from flashing an untagged stock image.
static inline bool mayFlash(Verdict v, bool force) {
  return v == Verdict::Ok || force;
}

}  // namespace FirmwareImageCheck
