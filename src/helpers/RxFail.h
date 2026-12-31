#pragma once

#include <stdint.h>
#include <stdio.h>

// LOCAL ADDITION (not in upstream): receptions that failed, for the Statistics tab and
// `get rx.fail`. The radio reports a packet only once it could read its header; what was
// too weak or disturbed before that is only counted, see pollUnread().
//
// The radio driver notes them, the main loop fetches them with take() after each reception.
// Pure logic without radio access, host-tested in test/test_multi_sf.
class RxFail {
public:
  // DAMAGED: the checksum is wrong. EMPTY: the chip broke off behind the header and kept no
  // data (see RxCheck.h). REJECTED: no error in the content, but the chip's "header valid"
  // flag was gone, or the packet has no checksum: dropped by the driver.
  enum Kind : uint8_t { DAMAGED, EMPTY, REJECTED, kKinds };
  struct Entry {
    Kind kind;
    uint8_t sf;                // 0 = unknown
    uint8_t cr;                // measured, in tenths: 50 = 4/5, 0 = not measured. Far from a whole number: the SF or length is wrong
    int8_t snr4;               // dB * 4
    int16_t rssi;
    uint16_t len;
  };

  void add(const Entry& e) { _ring[_n++ % kRing] = e; }
  // The oldest one not fetched yet; false = none. Only the latest kRing are kept.
  bool take(Entry& e) {
    if (_n - _taken > kRing) _taken = _n - kRing;
    if (_taken == _n) return false;
    e = _ring[_taken++ % kRing];
    return true;
  }
  uint32_t count() const { return _n; }

  // Packet starts (headers) the radio could not read. Nothing more is known about them, also
  // not their SF. flag: the radio's "header error" as it is polled. It stays set until the
  // driver clears it or the next packet ends, so several in a row count once: a lower bound.
  // Some of them are noise taken for a packet, not packets.
  void pollUnread(bool flag) { if (flag && !_flag) _unread++; _flag = flag; }
  // The same from a radio that counts them itself (ChipInsight.h): every one, not a lower bound.
  void addUnread(uint32_t n) { _unread += n; }
  uint32_t unread() const { return _unread; }
  uint32_t takeUnread() { const uint32_t n = _unread - _unread_taken; _unread_taken = _unread; return n; }

  // "1234: SF8 crc 4/8.0 61B -119 -8.5, ...": how many since boot, then the latest, newest first, as many as fit.
  void formatLast(char* out, size_t size) const {
    static const char* const NAMES[kKinds] = {"crc", "empty", "rejected"};
    size_t n = (size_t)snprintf(out, size, "%lu", (unsigned long)_n);
    for (uint32_t i = 0; i < kRing && i < _n; i++) {
      const Entry& e = _ring[(_n - 1 - i) % kRing];
      const int s = e.snr4 < 0 ? -e.snr4 : e.snr4;
      char one[48];
      const int l = snprintf(one, sizeof(one), "%s SF%u %s 4/%u.%u %uB %d %s%d.%d", i ? "," : ":", e.sf, NAMES[e.kind < kKinds ? e.kind : 0],
                             e.cr / 10, e.cr % 10, e.len, e.rssi, e.snr4 < 0 ? "-" : "", s / 4, s % 4 * 10 / 4);
      if (n + (size_t)l >= size) break;
      for (int k = 0; k <= l; k++) out[n + k] = one[k];
      n += (size_t)l;
    }
  }

private:
  static const uint32_t kRing = 8;
  uint32_t _n = 0, _taken = 0, _unread = 0, _unread_taken = 0;
  bool _flag = false;
  Entry _ring[kRing] = {};
};
