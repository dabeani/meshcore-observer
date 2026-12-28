#pragma once

#include <stdint.h>
#include <stdio.h>

// LOCAL ADDITION (not in upstream): is what the LR2021 hands over really the packet?
// Used by CustomLR2021 / CustomLR2021Wrapper, shown by `get rx.stats`.
//
// The chip collects received bytes in a memory (RX FIFO) that is read by the length in
// the packet's header. Two things can go wrong, and the checksum notices neither, since
// the chip checks it before the bytes get there:
//  - A reception was broken off (sending, `cad`, spectrum). Its bytes stay in front of
//    the next packet, which is then read shifted. Hence the memory is emptied before
//    every start of receiving; `left` counts how often that was needed.
//  - It holds less than the header says. Reading on returns the same byte again and
//    again. Such a packet is dropped and counted in `cut`. Seen on a Wio-LR2021 at a busy
//    site: for every fifth packet on the main SF7 the chip reported "received" without
//    an error, but the memory was empty and stayed so. All were very weak (SNR -5 to
//    -10 dB) with a frequency error of up to a quarter of the bandwidth.
// `same` counts packets that arrived complete but consist of one repeated byte: those
// were really sent like that, by a node with a fault.
// Measured by https://github.com/beala/lr2021-re (docs/dualband-bench.md, no. 9).
//
// Pure logic without radio access, host-tested in test/test_multi_sf.
struct RxCheck {
  uint32_t good = 0, cut = 0, more = 0, same = 0, left = 0;
  uint32_t cr[2][4] = {{0}};      // packets per coding rate 4/5 to 4/8, on the main SF and on the extra ones

  // The chip's number for a coding rate -> 5 to 8, 0 = unknown. 5 to 7 are the long
  // interleaved ones (4/5, 4/6, 4/8), which take the same time on air within a few percent.
  uint8_t codingRate(uint8_t raw, bool extra) {
    const uint8_t r = raw >= 1 && raw <= 4 ? raw + 4 : raw == 5 || raw == 6 ? raw : raw == 7 ? 8 : 0;
    if (r) cr[extra][r - 5]++;
    return r;
  }
  void formatCR(char* out, size_t size) const {
    snprintf(out, size, "main SF: 4/5 %lu, 4/6 %lu, 4/7 %lu, 4/8 %lu; extra SFs: 4/5 %lu, 4/6 %lu, 4/7 %lu, 4/8 %lu",
             (unsigned long)cr[0][0], (unsigned long)cr[0][1], (unsigned long)cr[0][2], (unsigned long)cr[0][3],
             (unsigned long)cr[1][0], (unsigned long)cr[1][1], (unsigned long)cr[1][2], (unsigned long)cr[1][3]);
  }

  // Before a packet is read: false = drop it. held: bytes in the memory.
  bool complete(uint16_t held, uint16_t len) {
    if (held < len) { cut++; return false; }
    if (held > len) more++;                    // the next packet is already arriving
    else good++;
    return true;
  }
  void started(uint16_t held) { if (held) left++; }
  void content(const uint8_t* p, int len) {
    if (len < 16) return;
    for (int i = 1; i < len; i++) if (p[i] != p[0]) return;
    same++;
  }
  void format(char* out, size_t size, uint8_t gain, bool has_freq, int32_t freq_hz) const {
    int n = snprintf(out, size, "%lu complete, %lu without all data, %lu with more behind, %lu of one byte only, %lu leftovers removed",
                     (unsigned long)good, (unsigned long)cut, (unsigned long)more, (unsigned long)same, (unsigned long)left);
    if (n > 0 && (size_t)n < size && gain) n += snprintf(out + n, size - n, "; last: gain %u", gain);
    if (n > 0 && (size_t)n < size && has_freq) snprintf(out + n, size - n, ", %+ld Hz", (long)freq_hz);
  }
};
