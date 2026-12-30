#pragma once

#include <stdint.h>
#include <string.h>

// Runs on battery, found in the battery voltage read once a minute: from when the voltage
// left its highest value until the charger came back or the node went off. They show how
// long a charge really lasts on this node, which a voltage alone does not: on the Wio-LR2021
// Dev Kit 3.4 V was reached after 4 of 9 hours.
//
// Saved as it is (NodeStatistics.h). No hardware, so it is tested on the PC.
struct BatteryRun {
  uint32_t start, end;       // end: the latest reading while the run is open
  uint16_t mv_start, mv_end; // the highest value before the run, the lowest in it
  uint8_t how, spare[3];
};

struct BatteryRuns {
  enum How : uint8_t { OPEN = 0, CHARGER = 1, WENT_OFF = 2 };
  static const int kRuns = 6;
  static const uint16_t kMinMv = 2500;       // below: no battery, or no reading
  static const uint16_t kStartDropMv = 100;  // so far below the highest value, twice in a row: on battery
  static const uint16_t kEndRiseMv = 60;     // so far above the lowest value, twice in a row: charger is back
  static const uint16_t kNearMv = 15;        // still "at the highest value"
  static const uint32_t kShortSecs = 600;    // shorter runs are dropped
  static const uint32_t kResumeSecs = 1200;  // a restart within this time does not end a run

  BatteryRun run[kRuns];     // oldest first; start 0 = unused
  uint32_t high_at;          // when the voltage was last at its highest value
  uint16_t high;             // highest value since the last run ended
  uint8_t streak, spare;

  void clear() { memset(this, 0, sizeof(*this)); }

  int count() const { int n = 0; while (n < kRuns && run[n].start) n++; return n; }
  BatteryRun* open() { const int n = count(); return n && run[n - 1].how == OPEN ? &run[n - 1] : NULL; }
  const BatteryRun* open() const { return const_cast<BatteryRuns*>(this)->open(); }

  // Once a minute. first: the first reading since the node started.
  void add(uint32_t now, uint16_t mv, bool first = false) {
    if (!now || mv < kMinMv) return;
    BatteryRun* r = open();
    if (first) {
      // Went off in between, unless it was only a short restart on the same, still falling battery.
      if (r && !(now - r->end < kResumeSecs && mv <= r->mv_end + kEndRiseMv / 2)) { close(r, WENT_OFF); r = NULL; }
      if (!r) { high = 0; }
      streak = 0;
    }
    if (r) {
      if (mv >= r->mv_end + kEndRiseMv) {
        if (++streak >= 2) { close(r, CHARGER); high = mv; high_at = now; streak = 0; }
        return;                                    // end stays at the last reading on battery
      }
      streak = 0;
      r->end = now;
      if (mv < r->mv_end) r->mv_end = mv;
      return;
    }
    if (mv >= high) high = mv;
    if (mv + kNearMv >= high) { high_at = now; streak = 0; return; }
    if (high - mv < kStartDropMv) { streak = 0; return; }
    if (++streak < 2) return;
    streak = 0;
    int n = count();
    if (n == kRuns) { memmove(&run[0], &run[1], sizeof(BatteryRun) * (kRuns - 1)); n--; }
    BatteryRun& x = run[n];
    memset(&x, 0, sizeof(x));
    x.start = high_at; x.end = now; x.mv_start = high; x.mv_end = mv; x.how = OPEN;
  }

private:
  void close(BatteryRun* r, How how) {
    r->how = how;
    if (r->end - r->start < kShortSecs) memset(r, 0, sizeof(*r));    // always the last one in use
  }
};
