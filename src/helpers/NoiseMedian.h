#pragma once

#include <stdint.h>

// The radio's noise floor is the mean of 64 signal readings taken within a few seconds. A
// packet that begins among them lifts a single value by many dB, so one value read every five
// minutes shows jumps that are not noise. This collects the values of a period and gives their
// median, which a minority of lifted values cannot move.
class NoiseMedian {
  static const int kLow = -130, kBins = 72;        // -130 .. -59 dBm, values outside are clamped
  uint8_t _n[kBins];
  uint16_t _count;

public:
  NoiseMedian() { clear(); }

  void clear() {
    for (int i = 0; i < kBins; i++) _n[i] = 0;
    _count = 0;
  }

  void add(int dbm) {
    if (dbm == 0) return;                          // 0 = the radio has no value yet
    int i = dbm - kLow;
    if (i < 0) i = 0;
    if (i >= kBins) i = kBins - 1;
    if (_n[i] == 255) return;
    _n[i]++; _count++;
  }

  uint16_t count() const { return _count; }

  int median() const {                             // 0 = nothing collected
    uint16_t below = 0;
    for (int i = 0; i < kBins; i++) {
      below += _n[i];
      if (below && below * 2 >= _count) return kLow + i;
    }
    return 0;
  }

  int take() {
    const int m = median();
    clear();
    return m;
  }
};
