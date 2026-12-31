#pragma once

#include <stdint.h>
#include <stdio.h>

// LOCAL ADDITION (not in upstream): what the LR2021 knows by itself and the firmware so far
// had to estimate. Read by CustomLR2021Wrapper, shown by `get chip`, `get chip.rx` and
// `get chip.gain`, and used for the coding rate (RxTiming.h) and the unreadable packet
// starts (RxFail.h). Everything here only reads from the chip; nothing changes how it
// receives.
//
//  - Counters (GetLoraRxStats, 0x0229): packets with a readable header, of these with a
//    wrong checksum, and headers that could not be read. 16 bits each, since the chip's
//    reset. Compared on a Wio-LR2021 on 2026-12-31: "packets" = good + failed receptions
//    of the firmware (57 = 42 + 15, 82 = 57 + 25), and SF8 from the side detector is in
//    them. Polling the header-error flag had found 16 of the chip's 42 header errors.
//    The fourth value of the reply (false synchronisations) came back as a copy of the
//    first one and is not used.
//  - Timestamps (SetTimestampSource 0x0216, GetTimestampValue 0x0217): how long ago an
//    event was, in steps of 1/32 us, counted up to the moment of the request. End of the
//    header and end of the packet give the length of the payload. Measured: 163843 us for
//    a packet that takes 163840 us by the formula, 229376 for 229376.
//  - Temperature (GetTemp 0x0125) and supply voltage (GetVbat 0x0124): the chip refuses
//    both while it receives, so they are read when it is in standby anyway: after sending.
//    A node that never sends has no value. The raw reply is the 13-bit value itself (0x1145
//    in a room, 25.5 degrees by the formula; the chip's own conversion said 23.8). The
//    voltage read 2446 mV on a Wio-LR2021 and was not checked with a meter.
//  - Gain step in use right now (register 0xF30154, bits 23..20; not in the datasheet,
//    found by https://github.com/beala/lr2021-re docs/agc-gain.md): 13 = full gain. Less
//    means a signal strong enough to make the receiver turn itself down.
//
// Formats as in Semtech's driver (github.com/Lora-net/usp, lr20xx_driver). Pure logic
// without radio access, host-tested in test/test_multi_sf.
namespace ChipInsight {

struct Counters {
  uint32_t packets = 0, crc = 0, header = 0, reads = 0;

  // b: the 8 bytes of the reply. Returns the header errors that are new since the last call.
  uint32_t update(const uint8_t b[8]) {
    const uint16_t now[3] = {(uint16_t)(b[0] << 8 | b[1]), (uint16_t)(b[2] << 8 | b[3]), (uint16_t)(b[4] << 8 | b[5])};
    uint32_t* const sum[3] = {&packets, &crc, &header};
    uint32_t fresh = 0;
    for (int i = 0; i < 3; i++) {
      const uint16_t d = (uint16_t)(now[i] - _last[i]);        // right across the 16-bit limit, too
      if (reads) *sum[i] += d;
      else *sum[i] = now[i];                                   // what was counted before the first look
      if (i == 2) fresh = reads ? d : now[i];
      _last[i] = now[i];
    }
    reads++;
    return fresh;
  }
  // good, failed: receptions as the firmware counted them
  void format(char* out, size_t size, uint32_t good, uint32_t failed) const {
    if (!reads) { snprintf(out, size, "not read yet"); return; }
    snprintf(out, size, "chip: %lu packets, of these %lu with a wrong checksum; %lu headers not readable. Firmware: %lu good + %lu failed = %lu",
             (unsigned long)packets, (unsigned long)crc, (unsigned long)header, (unsigned long)good, (unsigned long)failed, (unsigned long)(good + failed));
  }

private:
  uint16_t _last[3] = {0, 0, 0};
};

// Time from the end of the header to the end of the packet, in us; 0 = the values do not fit.
// ago_*: steps of 1/32 us since the event, as the chip answered; asked_*: micros() when it was asked.
inline uint32_t payloadMicros(uint32_t ago_header, uint32_t ago_end, uint32_t asked_header, uint32_t asked_end) {
  if (ago_header <= ago_end) return 0;                         // the header's end is not older than the packet's
  const uint32_t us = (ago_header - ago_end) / 32 + (asked_end - asked_header);
  return us >= 1000 && us <= 8000000UL ? us : 0;               // the longest packet at SF12 and 62.5 kHz stays below
}

// reply: the two bytes of GetTemp in raw format. Tenths of a degree; kNone = not a sensible value.
static const int16_t kNone = -32768;
inline int16_t tempTenths(uint8_t hi, uint8_t lo) {
  const uint32_t raw = (uint32_t)(hi << 8 | lo);               // 13 bits
  if (!raw || raw > 8191) return kNone;
  // (raw / 8192 * 1.35 V - 0.7295 V) / -1.7 mV per degree + 25
  const int32_t uv = (int32_t)((uint64_t)raw * 1350000 / 8192) - 729500;   // 64 bits: the product does not fit into 32
  const int32_t t = 250 - uv * 10 / 1700;
  return t < -500 || t > 1300 ? kNone : (int16_t)t;
}

struct Sense {
  int16_t temp = kNone, low = kNone, high = kNone;             // tenths of a degree
  uint16_t mv = 0;                                             // supply of the chip
  uint32_t at_ms = 0, reads = 0, refused = 0;

  bool due(uint32_t ms) const { return !reads || (uint32_t)(ms - at_ms) >= 30000UL; }
  void set(int16_t t, uint16_t millivolts, uint32_t ms) {
    at_ms = ms;
    if (t == kNone) { refused++; return; }
    temp = t; mv = millivolts;
    if (!reads++ || t < low) low = t;
    if (high == kNone || t > high) high = t;
  }
  void format(char* out, size_t size, uint8_t major, uint8_t minor, uint16_t errors, uint32_t ms) const {
    int n = snprintf(out, size, "LR2021 %u.%u, errors %04X", major, minor, errors);
    if (n < 0 || (size_t)n >= size) return;
    if (!reads) { snprintf(out + n, size - n, ", temperature not measured yet (only when the radio is not receiving)"); return; }
    snprintf(out + n, size - n, ", %d.%d C (%d.%d to %d.%d) %lu s ago, supply %u mV", temp / 10, abs10(temp), low / 10, abs10(low), high / 10, abs10(high),
             (unsigned long)((uint32_t)(ms - at_ms) / 1000), mv);
  }
  static int abs10(int16_t t) { return (t < 0 ? -t : t) % 10; }
};

// How often the receiver was found on which gain step, 13 = full gain.
struct Gain {
  static const uint32_t kEveryMs = 100;
  uint32_t seen[14] = {0}, looks = 0;
  uint8_t lowest = 0;                                          // 0 = not looked yet

  bool due(uint32_t ms) const { return (uint32_t)(ms - _at) >= kEveryMs; }
  // reg: register 0xF30154
  void look(uint32_t reg, uint32_t ms) {
    _at = ms;
    const uint8_t step = (reg >> 20) & 0x0F;
    if (step < 1 || step > 13) return;
    seen[step]++; looks++;
    if (!lowest || step < lowest) lowest = step;
  }
  void skip(uint32_t ms) { _at = ms; }
  // Share of the looks below full gain, in hundredths of a percent.
  uint32_t reduced() const { return looks ? (uint32_t)((uint64_t)(looks - seen[13]) * 10000 / looks) : 0; }
  void format(char* out, size_t size) const {
    if (!looks) { snprintf(out, size, "not looked yet"); return; }
    const uint32_t r = reduced();
    int n = snprintf(out, size, "turned down %lu.%02lu %% of %lu looks, lowest step %u of 13;", (unsigned long)(r / 100), (unsigned long)(r % 100), (unsigned long)looks, lowest);
    for (int s = 13; s >= 1 && n > 0 && (size_t)n < size; s--)
      if (seen[s]) n += snprintf(out + n, size - n, " %d: %lu", s, (unsigned long)seen[s]);
  }

private:
  uint32_t _at = 0;
};

// The radio's crystal against the processor's clock. The chip tells how many steps of 1/32 us have
// passed since an event (here: the end of its last transmission). Two looks at the same event, some
// seconds apart, give the chip's time for a stretch the processor has timed as well.
// Result in ppb: positive = the radio's crystal runs faster than the processor's clock.
struct Clock {
  static const uint32_t kEveryMs = 10000, kMaxUs = 120000000, kSlowReadUs = 1000;
  uint64_t ticks = 0, micros = 0;                 // summed over all stretches that counted
  uint32_t stretches = 0, dropped = 0;
  int32_t low = INT32_MAX, high = INT32_MIN;      // slowest and fastest single stretch, ppb

  bool due(uint32_t ms) const { return (uint32_t)(ms - _at_ms) >= kEveryMs; }
  // ago: the chip's answer; asked_us: micros() just before asking; took_us: how long asking took
  void look(uint32_t ago, uint32_t asked_us, uint32_t took_us, uint32_t ms) {
    _at_ms = ms;
    const bool usable = took_us <= kSlowReadUs && ago != 0;
    if (usable && _have && ago > _ago) {          // the same event, no new transmission in between
      const uint32_t dt = asked_us - _asked, dticks = ago - _ago;
      if (dt >= 1000000 && dt <= kMaxUs) {
        const int64_t ppb = ((int64_t)dticks - (int64_t)dt * 32) * 1000000000LL / ((int64_t)dt * 32);
        if (ppb > -200000 && ppb < 200000) {      // 200 ppm: no crystal is that far off, a look went wrong
          ticks += dticks; micros += dt; stretches++;
          if (ppb < low) low = (int32_t)ppb;
          if (ppb > high) high = (int32_t)ppb;
        } else dropped++;
      }
    } else if (!usable) dropped++;
    _have = usable; _ago = ago; _asked = asked_us;
  }
  bool known() const { return micros >= 60000000ULL; }
  int32_t ppb() const { return micros ? (int32_t)(((int64_t)ticks - (int64_t)micros * 32) * 1000000000LL / ((int64_t)micros * 32)) : 0; }
  void format(char* out, size_t size) const {
    if (!known()) { snprintf(out, size, "not measured yet (%lu stretches)", (unsigned long)stretches); return; }
    const int32_t v = ppb();
    snprintf(out, size, "radio crystal %s%ld.%02ld ppm against the processor clock, %lu stretches over %lu s (single ones %ld to %ld ppb), %lu looks dropped",
             v < 0 ? "-" : "+", (long)((v < 0 ? -v : v) / 1000), (long)((v < 0 ? -v : v) % 1000 / 10), (unsigned long)stretches,
             (unsigned long)(micros / 1000000), (long)low, (long)high, (unsigned long)dropped);
  }

private:
  uint32_t _ago = 0, _asked = 0, _at_ms = 0;
  bool _have = false;
};


}  // namespace ChipInsight
