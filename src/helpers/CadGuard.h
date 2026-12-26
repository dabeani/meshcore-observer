#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

// LOCAL ADDITION (not in upstream): decides what a "channel busy" from the hardware
// channel activity detection (`cad`) is worth. Used by CustomLR2021Wrapper.
//
// Hardware CAD also sees what the receiver misses: a packet whose start was overheard.
// But on busy or exposed sites it can report "busy" all the time, and MeshCore then
// holds every packet back for 4 s (MeshCore PR #1727, #2916, #3121). Hence:
//
//  - Only the SF the packet will be sent on is scanned. Another SF disturbs it only when
//    it is about 16 dB stronger (Croce et al., IEEE Comm. Letters 2018), and a packet this
//    node is receiving, on any SF, holds the transmission anyway.
//  - "Busy" must be confirmed by a second scan, which sorts out random false alarms.
//  - One wait lasts no longer than the longest packet on that SF. Whatever was on air at
//    the first look has ended by then.
//  - A wait that had to be cut off was not caused by a packet: the threshold for this SF
//    goes up. It comes down again while the channel is found free. This needs no extra
//    scans, during which the node would be deaf.
//
// Pure logic without radio access, host-tested in test/test_multi_sf.
class CadGuard {
public:
  static const uint8_t kMaxRaise = 8;     // detPeak steps on top of the datasheet value
  static const uint8_t kRaise = 2;        // after a wait that was cut off
  static const uint8_t kFreeToLower = 16; // free scans until one step back
  static const uint32_t kGapMs = 1000;    // MeshCore asks again after 360 ms at most

  struct Stats { uint32_t scans, busy, cut; uint8_t raise; };

  // Threshold (detPeak) for a scan of 2 symbols, LR2021 datasheet rev. 2.2, table 6-19.
  uint8_t threshold(uint8_t sf) const {
    static const uint8_t peak[8] = {56, 56, 56, 58, 58, 60, 64, 68};
    return valid(sf) ? peak[sf - 5] + _s[sf - 5].raise : 0;
  }

  // Tells the confirmed result of a scan. true = hold the packet back.
  bool hold(uint8_t sf, bool busy, uint32_t now, uint32_t longest_packet_ms) {
    if (!valid(sf)) return false;
    Stats& s = _s[sf - 5];
    s.scans++;
    if (!busy) {
      _waiting = false;
      if (s.raise == 0) _free[sf - 5] = 0;
      else if (++_free[sf - 5] >= kFreeToLower) { _free[sf - 5] = 0; s.raise--; }
      return false;
    }
    s.busy++;
    _free[sf - 5] = 0;
    // A gap means that something else came in between, e.g. a packet was received.
    if (!_waiting || sf != _sf || now - _last > kGapMs) { _waiting = true; _sf = sf; _since = now; }
    _last = now;
    if (now - _since < longest_packet_ms) return true;
    _waiting = false;
    s.cut++;
    s.raise = s.raise + kRaise > kMaxRaise ? kMaxRaise : s.raise + kRaise;
    return false;
  }

  Stats stats(uint8_t sf) const { return valid(sf) ? _s[sf - 5] : Stats{0, 0, 0, 0}; }

  // "SF7: 120 checks, 14 busy, 1 cut off, +2; SF8: ..." Without scans: "no checks yet".
  void format(char* out, size_t size) const {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < 8; i++) {
      if (!_s[i].scans) continue;
      int k = snprintf(out + n, size - n, "%sSF%d: %lu checks, %lu busy, %lu cut off, +%d", n ? "; " : "", i + 5,
                       (unsigned long)_s[i].scans, (unsigned long)_s[i].busy, (unsigned long)_s[i].cut, _s[i].raise);
      if (k < 0 || (size_t)k >= size - n) { out[n] = 0; break; }   // no half entries
      n += k;
    }
    if (!n) snprintf(out, size, "no checks yet");
  }

private:
  static bool valid(uint8_t sf) { return sf >= 5 && sf <= 12; }

  Stats _s[8] = {};
  uint8_t _free[8] = {0};
  bool _waiting = false;
  uint8_t _sf = 0;
  uint32_t _since = 0, _last = 0;
};
