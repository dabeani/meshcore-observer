#pragma once

#include <stdint.h>

// LOCAL ADDITION (not in upstream): battery voltage from many readings over some 10 ms.
//
// With no battery connected, a charger chip charges only its output capacitor: it stops, the
// load drains the capacitor, it starts again. On a Heltec V3 this gives a sawtooth between
// 3.7 and 4.7 V, about every 4 ms, and a single reading is anywhere on it (measured on
// 2026-12-29). A battery holds the voltage still. So: many readings far from the average
// mean "no battery"; single ones are only noise.
//
// Pure logic, host-tested in test/test_node_statistics.
class BattWindow {
public:
  static const int kSamples = 100;
  bool full() const { return _n >= kSamples; }
  void add(uint16_t raw) { if (!full()) _v[_n++] = raw; }

  // The average, or 0 = no battery.
  uint16_t result() const {
    if (!_n) return 0;
    uint32_t sum = 0;
    for (int i = 0; i < _n; i++) sum += _v[i];
    const uint32_t mean = sum / _n;
    int far = 0;
    for (int i = 0; i < _n; i++) if ((_v[i] > mean ? _v[i] - mean : mean - _v[i]) * 20 > mean) far++;   // by more than 5 %
    return far * 4 > _n ? 0 : (uint16_t)mean;
  }

private:
  uint16_t _v[kSamples];
  int _n = 0;
};
