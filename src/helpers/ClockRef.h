#pragma once
// LOCAL ADDITION. How fast does the processor's clock run against network time?
//
// The node asks a time server about once an hour anyway (MQTTBridge::probeNtpServer). Each answer
// gives one pair: the server's time and the processor's own running time at that moment. A line
// through all pairs since boot is the rate of the processor's clock. One answer is good to about
// 10 ms (the path through the network, and the reply is looked for every 10 ms), so the rate gets
// better with the hours: about 20 ms divided by the time span, 0.5 ppm after 11 hours.
//
// With ChipInsight::Clock (radio crystal against the processor's clock) this gives the radio
// crystal against network time, which is how far the node's own radio frequency is off.
// Pure logic: no network, no clock of its own. Written by the network task, read by the main loop.
#include <stdint.h>
#include <stdio.h>
#include <atomic>

class ClockRef {
public:
  static const int64_t kMaxRoundTripUs = 250000;         // slower answers are not used
  static const uint32_t kMinSpanS = 6 * 3600;            // before that the result is too coarse to show

  // server_s, server_frac: the server's send time (Unix seconds and the NTP fraction);
  // sent_us, got_us: the processor's running time when the question left and the answer was read
  void note(uint32_t server_s, uint32_t server_frac, int64_t sent_us, int64_t got_us) {
    const int64_t trip = got_us - sent_us;
    if (trip < 0 || trip > kMaxRoundTripUs) { _slow.fetch_add(1, std::memory_order_relaxed); return; }
    const int64_t local = sent_us + trip / 2;
    const int64_t server = (int64_t)server_s * 1000000LL + (int64_t)(((uint64_t)server_frac * 1000000ULL) >> 32);
    _seq.fetch_add(1, std::memory_order_acq_rel);        // odd: being written
    if (!_n) { _local0 = local; _server0 = server; }
    const double x = (double)(local - _local0) / 1e6;                         // seconds since the first pair
    const double y = (double)((server - _server0) - (local - _local0));       // us the processor fell behind since
    _n++; _sx += x; _sy += y; _sxx += x * x; _sxy += x * y; _span = x;
    _seq.fetch_add(1, std::memory_order_acq_rel);        // even: readable
  }

  struct Rate { bool known; int32_t ppb; uint32_t span_s, pairs, coarse_ppb, slow; };
  // ppb > 0: the processor's clock runs faster than network time. coarse_ppb: how exact, roughly.
  Rate rate() const {
    Rate r = {false, 0, 0, 0, 0, _slow.load(std::memory_order_relaxed)};
    for (int tries = 0; tries < 4; tries++) {
      const uint32_t before = _seq.load(std::memory_order_acquire);
      if (before & 1) continue;
      const uint32_t n = _n; const double sx = _sx, sy = _sy, sxx = _sxx, sxy = _sxy, span = _span;
      if (_seq.load(std::memory_order_acquire) != before) continue;
      r.pairs = n; r.span_s = (uint32_t)span;
      const double den = (double)n * sxx - sx * sx;
      if (n < 2 || den <= 0 || span < 1) return r;
      const double behind_us_per_s = ((double)n * sxy - sx * sy) / den;       // the server gains this much on the processor
      r.ppb = (int32_t)(-behind_us_per_s * 1000.0);
      r.coarse_ppb = (uint32_t)(20000.0 * 1000.0 / span);
      r.known = r.span_s >= kMinSpanS;
      return r;
    }
    return r;
  }

  // radio_ppb: ChipInsight::Clock::ppb(), radio_known: its known(); hz: the node's frequency
  // For the Statistics tab, once both halves are known (6 hours of time answers): how far the node's
  // own frequency is off in Hz, how exact that is in Hz, and over how many hours it was measured.
  bool offset(bool radio_known, int32_t radio_ppb, uint32_t hz, int32_t out[3]) const {
    const Rate r = rate();
    if (!r.known || !radio_known) return false;
    const int64_t khz = hz / 1000;
    out[0] = (int32_t)(((int64_t)r.ppb + radio_ppb) * khz / 1000000);
    out[1] = (int32_t)((int64_t)r.coarse_ppb * khz / 1000000);
    out[2] = (int32_t)(r.span_s / 3600);
    return true;
  }

  void format(char* out, size_t size, bool radio_known, int32_t radio_ppb, uint32_t hz) const {
    const Rate r = rate();
    if (r.span_s < 3000 || !radio_known) {              // one hour between time answers: nothing to say before the second
      snprintf(out, size, "not measured yet (%lu time answers over %lu min, radio/cpu %+ld ppb%s)", (unsigned long)r.pairs, (unsigned long)(r.span_s / 60), (long)radio_ppb, radio_known ? "" : ", not settled");
      return;
    }
    const int64_t all = (int64_t)r.ppb + radio_ppb;                           // radio crystal against network time
    const long off = (long)(all * (int64_t)(hz / 1000) / 1000000);            // Hz at the node's frequency
    snprintf(out, size, "%sradio %+ld Hz off (%+ld ppb: radio/cpu %+ld, cpu/net %+ld), about +-%lu ppb, %lu answers over %lu min, %lu slow",
             r.known ? "" : "too early: ", off, (long)all, (long)radio_ppb, (long)r.ppb, (unsigned long)r.coarse_ppb,
             (unsigned long)r.pairs, (unsigned long)(r.span_s / 60), (unsigned long)r.slow);
  }

private:
  std::atomic<uint32_t> _seq{0}, _slow{0};
  uint32_t _n = 0;
  int64_t _local0 = 0, _server0 = 0;
  double _sx = 0, _sy = 0, _sxx = 0, _sxy = 0, _span = 0;
};

extern ClockRef clockRef;
