#pragma once

// Spectrum view of the portal's Statistics tab (LOCAL ADDITION, not in upstream;
// overview: NodeStatistics.h). Which frequencies are looked at, and the rows of the
// waterfall. Hardware-free (test/test_spectrum); the radio part is
// RadioLibWrapper::peek(), memory and HTTP are in esp32/SpectrumService.*.
//
// The radio can only be on one frequency at a time. It leaves its own channel for a
// slice of at most a quarter of a packet's preamble and then stays there for at
// least a whole one, so that packets are still noticed by their preamble.

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "NodeStatistics.h"   // Writer

namespace Spectrum {

static const int kMaxPoints = 128;
#ifdef STATISTICS_COMPACT
static const int kRows = 24;
#else
static const int kRows = 64;
#endif
static const int kRowsPerReply = 8;
static const uint32_t kMaxSliceUs = 16000;
static const uint32_t kRowMs = 1500;              // a row is closed then, complete or not

struct Plan {
  uint32_t first, step;      // Hz
  uint32_t home, bw;         // own channel, Hz
  int n;
  bool band;                 // the whole band instead of the surroundings
  bool operator==(const Plan& o) const { return first == o.first && step == o.step && home == o.home && bw == o.bw && n == o.n; }
};

inline Plan plan(bool band, uint32_t home, uint32_t bw) {
  Plan p;
  p.home = home; p.bw = bw; p.band = band;
  if (!band) {
    p.step = bw / 2; p.n = 33;
    p.first = home - 16 * p.step;
    return p;
  }
  static const uint32_t BANDS[][2] = {{433050000, 434790000}, {863000000, 870000000}, {902000000, 928000000}};
  uint32_t lo = home - 3500000, hi = home + 3500000;
  for (auto& b : BANDS) if (home >= b[0] && home <= b[1]) { lo = b[0]; hi = b[1]; }
  p.step = (hi - lo) / (kMaxPoints - 1) + 1;
  if (p.step < bw) p.step = bw;
  p.first = home - (home - lo) / p.step * p.step;           // the own channel is one of the points
  p.n = (int)((hi - p.first) / p.step) + 1;
  if (p.n > kMaxPoints) p.n = kMaxPoints;
  return p;
}

enum Flag : uint8_t { RECEIVED = 1, SENT = 2 };

struct Row {
  uint32_t seq, ms;
  uint8_t lo, hi;            // weakest and strongest level on the own channel, -dBm; 0 = not measured
  uint8_t flags;
  uint8_t busy;              // % of the time a packet was arriving or being sent
  uint8_t v[kMaxPoints];     // -dBm, 0 = not measured
};

inline uint8_t level(int dbm) { return (uint8_t)(dbm > -1 ? 1 : dbm < -255 ? 255 : -dbm); }

// Collects the rows. Every call from one task, or under a lock.
class Scan {
  Row _rows[kRows];
  Row _now;                  // being filled
  uint32_t _seq, _cost_us, _slice_us, _pause_ms, _last_slice, _row_began;
  uint32_t _looks, _busy;    // samples of the own channel in this row
  int _next, _done;          // next point; how many this row has
public:
  Plan p;

  // preamble_ms: of the shortest packets to be received meanwhile
  void begin(const Plan& plan, uint32_t preamble_ms, uint32_t ms, uint32_t seq = 0) {
    memset((void*)this, 0, sizeof(*this));
    p = plan; _seq = seq;
    _slice_us = preamble_ms * 250 < kMaxSliceUs ? preamble_ms * 250 : kMaxSliceUs;
    _pause_ms = preamble_ms;
    _cost_us = 2000;
    _last_slice = _row_began = ms;
  }

  uint32_t seq() const { return _seq; }
  uint32_t cost() const { return _cost_us; }

  // Points to measure now; 0 = stay on the own channel. first: index of the first one.
  int due(uint32_t ms, int* first) const {
    if (_done >= p.n || (uint32_t)(ms - _last_slice) < _pause_ms) return 0;
    int n = (int)(_slice_us / _cost_us) - 1;                // one for the way back
    if (n < 1) n = 1;
    if (n > p.n - _done) n = p.n - _done;
    if (n > p.n - _next) n = p.n - _next;
    *first = _next;
    return n;
  }

  // The slice asked for by due(). ms: when the radio was back on its own channel.
  void measured(const int8_t* dbm, int n, uint32_t took_us, uint32_t ms) {
    for (int i = 0; i < n; i++) _now.v[_next + i] = level(dbm[i]);
    _done += n; _next = (_next + n) % p.n;
    const uint32_t cost = took_us / (uint32_t)(n + 1) + 1;
    _cost_us = cost > _cost_us ? cost : (_cost_us * 7 + cost) / 8;   // up at once, down slowly
    _last_slice = ms;
  }
  void failed(uint32_t ms) { _last_slice = ms; }

  void own(int dbm, uint8_t flags) {
    const uint8_t v = level(dbm);
    if (!_now.lo || v > _now.lo) _now.lo = v;
    if (!_now.hi || v < _now.hi) _now.hi = v;
    flag(flags);
  }
  // Without a level: while sending.
  void flag(uint8_t flags) { _now.flags |= flags; _looks++; if (flags) _busy++; }

  // Closes the row when it is complete, or has taken too long.
  void tick(uint32_t ms) {
    if (_done < p.n && (uint32_t)(ms - _row_began) < kRowMs) return;
    // What went on in the own channel is known for the whole time, not for one moment.
    for (int i = 0; i < p.n && _now.hi; i++) {
      const uint32_t f = p.first + (uint32_t)i * p.step, off = f > p.home ? f - p.home : p.home - f;
      if (off * 2 <= p.bw && (!_now.v[i] || _now.hi < _now.v[i])) _now.v[i] = _now.hi;
    }
    _now.seq = ++_seq; _now.ms = ms;
    _now.busy = _looks ? (uint8_t)(_busy * 100 / _looks) : 0;
    _looks = _busy = 0;
    _rows[_seq % kRows] = _now;
    memset(&_now, 0, sizeof(_now));
    _done = 0; _row_began = ms;   // _next goes on where an incomplete row stopped
  }

  // {"f0":Hz,"step":Hz,"n":points,"home":Hz,"bw":Hz,"band":0|1,"cost":us per point,"seq":newest,
  //  "rows":[[seq,age ms,flags,own lo,own hi,"hex, one byte per point: -dBm",busy %],...]}; rows after since, oldest first
  void json(NodeStatistics::Writer& w, uint32_t since, uint32_t ms) const {
    w.put("{\"f0\":", p.first, ",\"step\":", p.step, ",\"n\":", p.n, ",\"home\":", p.home, ",\"bw\":", p.bw,
          ",\"band\":", (int)p.band, ",\"cost\":", _cost_us, ",\"seq\":", _seq, ",\"rows\":[");
    if (since > _seq) since = 0;
    if (_seq - since > (uint32_t)kRowsPerReply) since = _seq - kRowsPerReply;
    const char* sep = "";
    while (since < _seq) {
      const Row& r = _rows[++since % kRows];
      if (r.seq != since) continue;
      w.put(sep, "[", r.seq, ",", ms - r.ms, ",", r.flags, ",", r.lo, ",", r.hi, ",\"");
      w.hex(r.v, (size_t)p.n); w.put("\",", r.busy, "]");
      sep = ",";
    }
    w.put("]}");
  }
};
static const size_t kReplySize = 256 + kRowsPerReply * (2 * kMaxPoints + 48);

}  // namespace Spectrum
