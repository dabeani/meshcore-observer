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
  // The memory holds 228 bytes (registers 0xF30028 and 0xF30030 read 0x6140 and 0xE4 on a
  // Wio-LR2021, as github.com/SAMS0N1TE/lr2021-sdr docs/extended-fifo.md says). Longer
  // packets are counted apart, to see whether they arrive at all.
  static const uint16_t kMemory = 228;
  uint32_t long_good = 0, long_cut = 0;

  // Before a packet is read: false = drop it. held: bytes in the memory.
  bool complete(uint16_t held, uint16_t len) {
    if (len > kMemory) (held < len ? long_cut : long_good)++;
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
    if (n > 0 && (size_t)n < size && long_good + long_cut) n += snprintf(out + n, size - n, "; over %u B: %lu complete, %lu not", kMemory, (unsigned long)long_good, (unsigned long)long_cut);
    if (n > 0 && (size_t)n < size && gain) n += snprintf(out + n, size - n, "; last: gain %u", gain);
    if (n > 0 && (size_t)n < size && has_freq) snprintf(out + n, size - n, ", %+ld Hz", (long)freq_hz);
  }
};
