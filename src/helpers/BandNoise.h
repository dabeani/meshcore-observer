#pragma once

// Noise on the radio's second band (LOCAL ADDITION, not in upstream). The LR2021
// receives below 1 GHz and at 2.4 GHz; a node on 868 MHz can leave its channel for a
// few milliseconds and read the level at 2.4 GHz (RadioLibWrapper::peek()). Shown as
// a tile in the Radio view of the Statistics tab, and measured only while that view
// is open. Hardware-free (test/test_spectrum); the radio part is in
// esp32/SpectrumService.*.
//
// One frequency per look, every two seconds. Measured on a Wio-LR2021 on 2027-01-01:
// the radio is away from its channel for 10.6 to 14.3 ms per look, most of it for
// changing the receive path twice. That is a third of the preamble of the shortest
// packets here (SF7 at 62.5 kHz: 33 ms), so a packet that begins meanwhile is still
// found by the rest of its preamble. The three frequencies are the middles of the
// Wi-Fi channels 1, 6 and 11: the lowest of the latest readings is the noise (about
// -118 dBm in 62.5 kHz), the highest tells how strong the traffic there is.
//
// The chip has no front-end calibration for 2.4 GHz and notes that in its error word
// (0x0200). Calibrating would also redo the one of the own channel, so it is left
// out; the wrapper clears the note again when it is the only one.

#include <stdint.h>

namespace BandNoise {

static const int kPoints = 3, kKeep = 6;           // 6 readings = each frequency twice, 12 seconds
static const uint32_t kEveryMs = 2000, kStopAfterMs = 6000;

class Other {
  int8_t _v[kKeep];
  uint8_t _n, _pos, _next;
  uint32_t _last;
  bool _began;
public:
  Other() { clear(); }
  void clear() { _n = _pos = _next = 0; _last = 0; _began = false; }
  static uint32_t hz(int i) { static const uint32_t F[kPoints] = {2412000000UL, 2437000000UL, 2462000000UL}; return F[i % kPoints]; }

  // The frequency to look at now, or 0 when it is not time yet.
  uint32_t due(uint32_t ms) const { return !_began || (uint32_t)(ms - _last) >= kEveryMs ? hz(_next) : 0; }
  void measured(int dbm, uint32_t ms) {
    _v[_pos] = (int8_t)(dbm < -127 ? -127 : dbm > 0 ? 0 : dbm);
    _pos = (uint8_t)((_pos + 1) % kKeep);
    if (_n < kKeep) _n++;
    failed(ms);
  }
  void failed(uint32_t ms) { _next = (uint8_t)((_next + 1) % kPoints); _last = ms; _began = true; }   // the next frequency, next time

  int count() const { return _n; }
  // false until every frequency was read once
  bool values(int& floor, int& peak) const {
    if (_n < kPoints) return false;
    floor = 0; peak = -127;
    for (int i = 0; i < _n; i++) { if (_v[i] < floor) floor = _v[i]; if (_v[i] > peak) peak = _v[i]; }
    return true;
  }
};

}  // namespace BandNoise
