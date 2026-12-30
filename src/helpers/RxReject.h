#pragma once

#include <stdint.h>
#include <stdio.h>

// Packets the radio delivered without an error, but which the mesh could not take: the bytes do
// not form a MeshCore packet, or no packet buffer was free. They show up as the difference
// between the radio's "received" and the mesh's "flood + direct" counters and were not explained.
// Counting only: nothing about receiving changes.
struct RxReject {
  enum Why : uint8_t { NO_BUFFER = 0, VERSION = 1, PATH_MODE = 2, PATH_CUT = 3, TOO_LONG = 4, kWhys = 5 };
  static const uint8_t kMinSF = 5, kSFs = 8;   // SF5..SF12

  uint32_t n[kWhys] = {};
  uint32_t by_sf[kSFs] = {};
  uint32_t other_sf = 0;                       // SF not known
  struct Last { uint32_t at_ms; int16_t len; int8_t snr; uint8_t why, sf, header, path_len; } last = {};

  // The latest ones with their first bytes and the time since the reception before: enough to see
  // whether they are foreign packets, damaged ones, or bytes mixed up from two receptions close together.
  static const uint8_t kKept = 3, kHead = 12;
  struct Kept { uint32_t gap_ms; int16_t len; int8_t snr; uint8_t why, sf, head[kHead]; } kept[kKept] = {};
  uint8_t kept_n = 0, kept_next = 0;

  static const char* name(uint8_t why) {
    static const char* const k[kWhys] = {"no buffer", "version", "path mode", "path cut", "too long"};
    return why < kWhys ? k[why] : "?";
  }

  uint32_t total() const { uint32_t t = 0; for (uint8_t i = 0; i < kWhys; i++) t += n[i]; return t; }

  void add(uint8_t why, uint8_t sf, const uint8_t* raw, int len, float snr, uint32_t now_ms, uint32_t gap_ms = 0) {
    if (why >= kWhys) return;
    n[why]++;
    if (sf >= kMinSF && sf < kMinSF + kSFs) by_sf[sf - kMinSF]++; else other_sf++;
    last.at_ms = now_ms; last.len = (int16_t)len; last.why = why; last.sf = sf;
    last.snr = (int8_t)(snr < -127 ? -127 : snr > 127 ? 127 : snr);
    last.header = len > 0 ? raw[0] : 0;
    // the path length byte follows the header, or the 4 bytes of transport codes (route types 0 and 3)
    const uint8_t route = last.header & 3;
    const int at = (route == 0 || route == 3) ? 5 : 1;
    last.path_len = len > at ? raw[at] : 0;
    Kept& k = kept[kept_next];
    kept_next = (uint8_t)((kept_next + 1) % kKept);
    if (kept_n < kKept) kept_n++;
    k.gap_ms = gap_ms; k.len = last.len; k.snr = last.snr; k.why = why; k.sf = sf;
    for (uint8_t i = 0; i < kHead; i++) k.head[i] = i < len ? raw[i] : 0;
  }

  // "123: version 100, path cut 23; SF7 120, SF8 3; latest 4 min ago: path cut SF7 len 12 snr -9 hdr 3F path C1"
  void format(char* out, size_t size, uint32_t now_ms) const {
    const uint32_t t = total();
    if (!t) { snprintf(out, size, "none"); return; }
    int p = snprintf(out, size, "%lu:", (unsigned long)t);
    bool first = true;
    for (uint8_t i = 0; i < kWhys && p < (int)size; i++) {
      if (!n[i]) continue;
      p += snprintf(out + p, size - p, "%s %s %lu", first ? "" : ",", name(i), (unsigned long)n[i]);
      first = false;
    }
    first = true;
    for (uint8_t i = 0; i < kSFs && p < (int)size; i++) {
      if (!by_sf[i]) continue;
      p += snprintf(out + p, size - p, "%s SF%u %lu", first ? ";" : ",", (unsigned)(kMinSF + i), (unsigned long)by_sf[i]);
      first = false;
    }
    if (p < (int)size)
      snprintf(out + p, size - p, "; latest %lu min ago: %s SF%u len %d snr %d hdr %02X path %02X",
               (unsigned long)((uint32_t)(now_ms - last.at_ms) / 60000UL), name(last.why), (unsigned)last.sf,
               (int)last.len, (int)last.snr, (unsigned)last.header, (unsigned)last.path_len);
  }

  // newest first: "SF8 24B snr -11 +35ms DB74A1...; SF7 ..."  (+ms = time since the reception before)
  void formatKept(char* out, size_t size) const {
    if (!kept_n) { snprintf(out, size, "none"); return; }
    int p = 0;
    for (uint8_t j = 0; j < kept_n && p < (int)size; j++) {
      const Kept& k = kept[(uint8_t)((kept_next + kKept - 1 - j) % kKept)];
      p += snprintf(out + p, size - p, "%sSF%u %dB snr %d +%lums ", j ? "; " : "", (unsigned)k.sf, (int)k.len, (int)k.snr,
                    (unsigned long)(k.gap_ms > 999999UL ? 999999UL : k.gap_ms));
      const int n = k.len < kHead ? k.len : kHead;
      for (int i = 0; i < n && p + 2 < (int)size; i++) p += snprintf(out + p, size - p, "%02X", (unsigned)k.head[i]);
    }
  }
};
