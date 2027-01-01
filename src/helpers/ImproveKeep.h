#pragma once
// LOCAL ADDITION (not in upstream): what the owner decided about the proposals of the
// Statistics tab's Improve view, kept on the node so that every browser and Home Assistant
// see the same. No hardware in here; test/test_improve_keep.
//
// Two kinds of entry, one per proposal (the tip's short name in webui/statistics.js):
//   PINNED  "keep as it is": the page proposes nothing for it until the owner allows it again.
//   UNDONE  the owner applied a proposal and took it back: the same value is not proposed
//           again. The page lets it expire for stated reasons (30 days, other radio settings,
//           half or twice as many repeaters heard directly); for that the entry carries the
//           time, the number of repeaters and a check number of the radio settings.
// Set with `set improve.keep ID KIND [VALUE [REPEATERS [RADIO]]]`, KIND 0 removes the entry.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace ImproveKeep {

static const int kMax = 24;
static const uint32_t kMagic = 0x3150454B;   // "KEP1"
enum Kind : uint8_t { NONE, PINNED, UNDONE };

struct Entry {
  char id[8];        // a-z, 0-9
  char value[12];    // the value that was tried, as in the command
  uint32_t t;        // node time when it was set
  uint16_t radio;    // check number of frequency, bandwidth, SF and coding rate, from the page
  uint8_t kind, nb;  // nb: repeaters heard directly at that time
};

inline bool validId(const char* s) {
  size_t n = strlen(s);
  if (n < 1 || n > sizeof(Entry::id) - 1) return false;
  for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9'))) return false;
  return true;
}
inline bool validValue(const char* s) {
  if (strlen(s) > sizeof(Entry::value) - 1) return false;
  for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '.' || *s == ',' || *s == '-')) return false;
  return true;
}

struct Store {
  uint32_t magic;
  Entry e[kMax];

  void clear() { memset(this, 0, sizeof(*this)); magic = kMagic; }
  // A file read from flash: anything odd in it and the whole list is dropped.
  bool ok() const {
    if (magic != kMagic) return false;
    for (const Entry& x : e) {
      if (x.kind == NONE) continue;
      if (x.kind > UNDONE || x.id[sizeof(x.id) - 1] || x.value[sizeof(x.value) - 1] || !validId(x.id) || !validValue(x.value)) return false;
    }
    return true;
  }
  int count() const { int n = 0; for (const Entry& x : e) n += x.kind != NONE; return n; }

  // "ID KIND [VALUE [REPEATERS [RADIO]]]". False: not understood, or the list is full of pins.
  bool apply(const char* args, uint32_t now) {
    char id[16] = "", value[16] = "";
    unsigned kind = 0, nb = 0, radio = 0;
    if (strlen(args) > 60) return false;
    int n = sscanf(args, "%15s %u %15s %u %u", id, &kind, value, &nb, &radio);
    if (n < 2 || kind > UNDONE || !validId(id) || !validValue(value) || nb > 255 || radio > 65535) return false;
    Entry* at = NULL;
    for (Entry& x : e) if (x.kind != NONE && strcmp(x.id, id) == 0) at = &x;
    if (kind == NONE) { if (at) memset(at, 0, sizeof(*at)); return true; }
    if (!at) for (Entry& x : e) if (x.kind == NONE) { at = &x; break; }
    if (!at) for (Entry& x : e) if (x.kind == UNDONE && (!at || x.t < at->t)) at = &x;   // full: the oldest undone one goes
    if (!at) return false;
    memset(at, 0, sizeof(*at));
    strcpy(at->id, id); strcpy(at->value, value);
    at->t = now; at->radio = (uint16_t)radio; at->kind = (uint8_t)kind; at->nb = (uint8_t)nb;
    return true;
  }

  // [["txd",2,1798000000,"0.5",3,1234],...]; at most 52 bytes an entry. Returns the length, 0 if it does not fit.
  size_t json(char* out, size_t max) const {
    size_t n = 0;
    if (max < 3) return 0;
    out[n++] = '[';
    for (const Entry& x : e) {
      if (x.kind == NONE) continue;
      int k = snprintf(out + n, max - n, "%s[\"%s\",%u,%lu,\"%s\",%u,%u]", n > 1 ? "," : "", x.id, (unsigned)x.kind, (unsigned long)x.t, x.value, (unsigned)x.nb, (unsigned)x.radio);
      if (k < 0 || (size_t)k + 2 > max - n) return 0;
      n += (size_t)k;
    }
    out[n++] = ']'; out[n] = 0;
    return n;
  }
};

}  // namespace ImproveKeep
