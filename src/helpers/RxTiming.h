#pragma once

#include <stdint.h>
#include <stdio.h>
#include <helpers/MultiSF.h>

// LOCAL ADDITION (not in upstream): which coding rate was a received packet sent with?
// Measured from how long it lasted; used for the airtime and shown by `get rx.cr`.
//
// Behind the header, which always uses 4/8, the packet consists of n blocks of 5 to 8
// symbols: 5 for coding rate 4/5, 8 for 4/8. n follows from the length and the SF. So
// (end of the packet - end of the header) / (n symbols) is the coding rate. The end comes
// from the interrupt. The end of the header is polled; if the main loop looked too rarely
// to tell two coding rates apart, the packet counts as unclear.
//
// Works with every LoRa radio. The LR2021 also reports a coding rate itself (packet status,
// byte 0), but on 2026-12-29 it said 4/5 for 91 packets of which 62 lasted as long as 4/8.
//
// Pure logic without radio access, host-tested in test/test_multi_sf.
class RxTiming {
public:
  static const uint32_t kPollUs = 2000;
  struct Last { uint8_t cr, sf; int16_t rssi; };      // cr in tenths, 50 = 4/5

  uint32_t seen[8][4] = {{0}}, unclear[8] = {0};      // per SF 5 to 12, per coding rate 4/5 to 4/8

  bool due(uint32_t now) const { return now - _polled >= kPollUs; }

  // header: the radio has received the header of a packet that has not ended yet
  void poll(uint32_t now, bool header) {
    if (header && !_header) { _from = _polled; _to = now; }
    _header = header;
    _polled = now;
  }

  // From a radio that measures it itself (ChipInsight.h): us from the end of the header to the end of
  // the packet that has just ended; 0 = unknown. Then the next measure() needs no polling.
  void exact(uint32_t payload_us) { _exact = payload_us; }

  // The packet has ended: its coding rate in tenths, 50 = 4/5. 0 = the header's end is not known well enough.
  uint8_t measure(uint32_t end, uint8_t sf, float bw, int len) {
    const bool header = _header;
    _header = false;
    if (sf < 5 || sf > 12 || len <= 0) return 0;
    uint8_t tenths = 0;
    // n symbols in us: what one step of the coding rate adds
    const uint32_t step = (MultiSF::airtimeMs(sf, bw, 8, 16, len) - MultiSF::airtimeMs(sf, bw, 5, 16, len)) * 1000UL / 3;
    const uint32_t exact = _exact;
    _exact = 0;
    if (step && (exact || (header && _to - _from <= step / 3))) {
      const uint32_t took = exact ? exact : end - (_from + (_to - _from) / 2);
      const uint32_t t = (uint32_t)((uint64_t)took * 10 / step);
      if (t < 200) tenths = (uint8_t)t;
    }
    return tenths;
  }

  // The same, and counts it. 0 = unclear.
  uint8_t done(uint32_t end, uint8_t sf, float bw, int len, int rssi) {
    const uint8_t tenths = measure(end, sf, bw, len);
    _rate = 0;
    if (sf < 5 || sf > 12 || len <= 0) return 0;
    uint8_t cr = 0;
    for (uint8_t c = 5; c <= 8; c++) if (tenths + 3 >= c * 10 && tenths <= c * 10 + 3) cr = c;
    if (cr) seen[sf - 5][cr - 5]++; else unclear[sf - 5]++;
    _rate = cr ? cr : usual(sf);
    _last[_n++ % kLast] = Last{tenths, sf, (int16_t)rssi};
    return cr;
  }

  // Of the last packet; if it was unclear, the usual one on its SF. 0 = unknown.
  uint8_t rate() const { return _rate; }

  // The most common coding rate on this SF, once 20 packets were measured. 0 = unknown.
  uint8_t usual(uint8_t sf) const {
    if (sf < 5 || sf > 12) return 0;
    const uint32_t* s = seen[sf - 5];
    int best = 0;
    for (int i = 1; i < 4; i++) if (s[i] > s[best]) best = i;
    return s[0] + s[1] + s[2] + s[3] >= 20 ? (uint8_t)(best + 5) : 0;
  }

  void format(char* out, size_t size) const {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < 8; i++) {
      const uint32_t* s = seen[i];
      if (!(s[0] + s[1] + s[2] + s[3] + unclear[i]) || n >= size) continue;
      n += snprintf(out + n, size - n, "%sSF%d: 4/5 %lu, 4/6 %lu, 4/7 %lu, 4/8 %lu, unclear %lu", n ? "; " : "", i + 5,
                    (unsigned long)s[0], (unsigned long)s[1], (unsigned long)s[2], (unsigned long)s[3], (unsigned long)unclear[i]);
    }
    if (!n) snprintf(out, size, "nothing received yet");
  }
  // The latest packets, newest first: coding rate as measured, SF, signal.
  void formatLast(char* out, size_t size) const {
    size_t n = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < kLast && i < _n && n < size; i++) {
      const Last& l = _last[(_n - 1 - i) % kLast];
      n += snprintf(out + n, size - n, "%s4/%u.%u SF%u %d", n ? ", " : "", l.cr / 10, l.cr % 10, l.sf, l.rssi);
    }
    if (!n) snprintf(out, size, "nothing received yet");
  }

private:
  static const uint32_t kLast = 8;
  uint32_t _polled = 0, _from = 0, _to = 0, _n = 0, _exact = 0;
  bool _header = false;
  uint8_t _rate = 0;
  Last _last[kLast] = {};
};
