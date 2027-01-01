#pragma once

// Statistics collector behind the portal's "Statistics" tab (LOCAL ADDITION, not
// in upstream). Enabled by -D WITH_STATISTICS=1. The parts:
//   src/helpers/NodeStatistics.h               this file: what is counted, pure logic
//   src/helpers/esp32/StatisticsService.h/.cpp memory, locking, saving, HTTP routes
//   webui/statistics.js                        the tab itself
//   scripts/generate_statistics_ui.py          packs statistics.js into the firmware
// Hooks in upstream files: grep -rn "WITH_STATISTICS\|statistics.js" src examples webui variants
//
// Hardware-free (test/test_node_statistics). Times are UTC epoch seconds; before
// the clock is set they are stored as 0 and nothing is written to the time charts.
//
// Everything received is counted per spreading factor (Multi SF nodes hear up to
// four at once). Totals are never stored next to it: "all SFs" is the sum. An SF
// gets one of kLanes places in every record when it is first heard; Totals::lane_sf
// says which.
//
// The records from NodeSplit on hold per SF what older records only have for all
// SFs together. They are separate so that files saved before stay readable, and each
// carries the ID of the record it belongs to: a slot that was reused does not match.
//
// Memory is the scarce thing on these chips, so nothing here makes a copy of the
// collection: JsonReader and FileWriter produce their output record by record.

#include "BatteryRuns.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "MultiSF.h"
#include "RxTiming.h"
#include "RxFail.h"

namespace NodeStatistics {

static const uint32_t kMagic = 0x5453434D;      // "MCST"
static const uint32_t kVersion = 4;             // of the saved file, see FileWriter
static const uint32_t kMinValidTime = 1767225600UL;  // 2026-01-01; earlier = clock not set yet

// Two sizes. STATISTICS_COMPACT is for boards without PSRAM, where this shares the
// internal RAM with WiFi and TLS: same content, shorter lists.
#ifdef STATISTICS_COMPACT
static const int kLanes = 2;
static const int kMaxNodes = 100;
static const int kMaxRelays = 64;
static const int kMaxEdges = 128;
static const int kEvents = 96;
static const int kFlows = 32;                   // recent flood packets kept with all their copies
static const int kCopyBytes = 4096;             // for the copies of all of them
static const int kMaxCross = 8;
static const bool kSplit = false;               // no room, and these boards receive a single SF
#else
static const int kLanes = 5;                    // four at once, one for an earlier setting or "unknown"
static const int kMaxNodes = 300;
static const int kMaxRelays = 256;
static const int kMaxEdges = 768;
static const int kEvents = 128;
static const int kFlows = 64;
static const int kCopyBytes = 16384;
static const int kMaxCross = 96;
static const bool kSplit = true;
#endif
static const int kSlotSecs = 300;
static const int kSlots = 288;                  // 24 h in 5-minute steps
static const int kHours = 168;                  // 7 days in 1-hour steps
static const int kWeek = 168;
static const int kSpark = 12;
static const int kEventPath = 16;
#ifndef STATISTICS_COPIES
#define STATISTICS_COPIES 24
#endif
static const int kCopies = STATISTICS_COPIES;   // kept per flood packet
static const int kChanges = 8;
static const int kDays = 7;                     // per relay, and of Fate
static const size_t kItem = 1400;               // longest piece of JSON written in one go
static const uint32_t kPoints = 840;             // per crossing packet, shared by its suspects (divides by 1..8)
static const uint32_t kEventsPerReply = kEvents < 100 ? kEvents : 100;
static const uint8_t kFreeLane = 0xFF;
static const int32_t kNoFreq = INT32_MIN;       // frequency error not known
static const int kGains = 14;                   // steps of the receiver's gain, 1 to 13; 0 = not known
static_assert(kLanes >= 2, "see Collector::lane()");

using MultiSF::airtimeMs;

struct Node {
  uint8_t key[8];            // public key prefix; its first bytes are the node's path hash
  char name[32];
  int32_t lat, lon;          // degrees * 1e6, valid with has_loc
  uint32_t first_seen, last_seen;
  uint32_t last_direct;      // last advert heard without a relay
  uint32_t adverts, direct;
  int32_t clock_off;         // seconds the clock in its last advert was ahead of ours, valid with has_clock
  uint16_t sf_mask;          // bit n = heard on SFn, bit 0 = SF unknown
  int16_t rssi;              // direct adverts only
  uint8_t used : 1, has_loc : 1, has_clock : 1, type : 4;
  uint8_t hops, min_hops;
  uint8_t sf;                // of the last advert
  int8_t snr4, best_snr4;    // dB * 4, direct adverts only
  uint8_t spark_n;
  int8_t spark[kSpark];      // latest direct SNRs (dB * 4), oldest first
};

// The node that handed a flood packet to us: the last hash of the packet's path.
struct Relay {
  uint8_t hash[3], hash_size;   // size 0 = free
  uint32_t last;
  uint32_t packets[kLanes];
  int32_t snr4_sum[kLanes];
  uint32_t air_ms[kLanes];
  struct Day { uint16_t id, n; int32_t snr4_sum; } days[kDays];   // id = epoch / 86400
  int8_t best_snr4;
};

// The last two hops of a flood path: who fed the relay that reached us. Earlier
// hops are not kept: paths of 30 relays would flush the table within minutes.
struct Edge {
  uint8_t a[3], b[3], hash_size;
  uint32_t last;
  uint32_t packets[kLanes];
};

struct Slot {
  uint32_t id;               // epoch / kSlotSecs
  uint32_t rx_air_ms[kLanes];
  int32_t snr4_sum[kLanes];
  uint32_t tx_air_ms;
  uint16_t rx[kLanes];
  uint16_t tx, dup, flood;
  int16_t noise;             // dBm, 0 = not sampled
  uint16_t batt_mv;
  uint16_t heap_kb;
};

struct Hour {                // id = epoch / 3600
  uint32_t id;
  uint16_t rx[kLanes];
  uint16_t rep, rep_first, rep_picked;            // as in Repeats
};

struct WeekHour { uint32_t n, rx[kLanes]; };        // one UTC hour of the week, over n weeks; index 0 = Monday 00:00

// What became of the flood packets this node repeated, and of its own.
struct Repeats {
  uint32_t total;
  uint32_t first;            // no other copy was heard before ours went out
  uint32_t picked;           // a later copy came through us: somebody carried ours on
  uint32_t wait_ms;          // sum, from hearing the packet to sending it
  uint32_t own, own_picked;
};

// Settings that decide when and how well this node repeats. When one changes, Repeats is
// kept as it was, so that before and after can be compared.
enum Setting : uint8_t { TX_DELAY, RX_DELAY, CAD, INT_THRESH, TX_POWER, RX_GAIN, TUNING, kSettings };   // delays * 100; TUNING: any other number per frequency, BW and SF
struct Settings { uint8_t known, unused; int16_t v[kSettings]; };
struct Change { uint32_t t; uint8_t what, unused; int16_t was, is; Repeats before[kLanes]; };

// A packet heard on two SFs was carried across by somebody. kind 1 = the relay
// `hash` was where the path may have changed SF, 2 = the sender itself sends on
// both, 0 = unclear. One packet usually leaves several suspects; the one who does
// it collects the most points over time.
struct Cross {
  uint8_t kind, hash_size, hash[3], sf_a, sf_b;   // from a to b
  uint32_t count, points, last;
};

// What was decided about received flood packets that could have been repeated: one
// count per reason, per UTC day. The first reason that applies counts.
enum Decision : uint8_t { REPEATED, REPEAT_OFF, MAX_HOPS, MAX_UNSCOPED, MAX_ADVERT, REGION, LOOP, UNKNOWN_SF, kDecisions };
struct Fate { uint16_t id, unused; uint32_t n[kDecisions]; };   // id = epoch / 86400

struct SfStats {
  uint32_t rx, dup, flood, bytes, air_ms, last;
  int32_t snr4_sum;
  uint32_t by_type[16], by_hops[17];              // hops 16 = 16 or more; floods only
  uint32_t snr_hist[20];                          // -20..+18 dB, 2 dB steps
  int16_t weakest_snr4, strongest_snr4;           // valid with rx > 0
  uint32_t weakest_at, strongest_at;
  uint32_t max_hops, max_hops_at;
  uint32_t air_by_type[16];
  uint32_t tx;
};

struct Totals {
  uint32_t since;            // start of the collection
  uint32_t tx, tx_fail, bytes_tx;
  uint32_t busiest_hour, busiest_hour_rx;         // all SFs together
  uint32_t floods, crossed;  // different flood packets heard; those heard on more than one SF
  uint8_t lane_sf[kLanes];   // SF counted in each lane, 0 = unknown, kFreeLane = free
};

// ---- per SF, see kSplit ----
// Nodes and relays only get a record once they were heard on a second SF: until then
// everything known about them belongs to the one SF.
struct NodeSf {
  uint32_t first, last, last_direct, adverts, direct;
  int16_t rssi;
  uint8_t hops, spark_n;
  int8_t snr4, best_snr4;    // valid with direct > 0
  int8_t spark[kSpark];
};
struct NodeSplit { uint8_t key[8]; NodeSf sf[kLanes]; };
struct RelaySf {
  uint32_t last;             // 0 = not heard since the record began
  int32_t snr4_sum[kDays];   // of the days in Relay::days
  uint16_t n[kDays];
  int8_t best_snr4;
};
struct RelaySplit { uint8_t hash[3], hash_size; RelaySf sf[kLanes]; };
struct SlotSplit { uint32_t id, tx_air_ms[kLanes]; uint16_t tx[kLanes]; };
struct HourSplit { uint32_t id; uint16_t rep[kLanes], first[kLanes], picked[kLanes]; };
struct FateSplit { uint32_t id, n[kLanes][kDecisions]; };
struct TotalSplit {
  uint32_t since;            // start of these counts
  uint32_t floods[kLanes];   // different flood packets heard on this SF
  uint32_t crossed[kLanes];  // those of them heard on another SF as well
  Repeats before[kLanes];    // Repeats at `since`
};
// What only some radios report (LR2021): how far a sender is off our frequency, averaged,
// and the gain the receiver chose. n = 0: nothing known.
struct FreqError {
  int32_t hz16;              // Hz * 16
  uint32_t n;
  void add(int32_t hz) {
    if (hz < -100000 || hz > 100000) return;
    if (n != UINT32_MAX) n++;
    hz16 += (hz * 16 - hz16) / (int32_t)(n < 32 ? n : 32);     // follows slow changes, e.g. with the temperature
  }
};
struct NodeFreq { uint8_t key[8]; FreqError e; };              // from adverts heard directly
struct RelayFreq { uint8_t hash[3], hash_size; FreqError e; };
struct GainCount { uint32_t since, n[kLanes][kGains]; };
// Receptions that failed (see RxFail.h), beside Slot and Hour. A record exists for every
// period in which they were counted, also when there were none.
// WEAK: damaged, signal below what the SF needs. DISTURBED: damaged although strong enough.
enum Failure : uint8_t { WEAK, DISTURBED, BROKEN_OFF, REJECTED, kFailures };
struct SlotFail { uint32_t id; uint8_t n[kLanes][kFailures]; };
struct HourFail { uint32_t id; uint16_t n[kLanes][kFailures]; };
// Packet starts the radio could not read (RxFail::pollUnread), per 5 minutes and per hour. Not per SF:
// the radio does not know it. A record exists for every period in which they were counted.
struct Unread { uint32_t id, n; };
template <int N> struct SplitSize { static const int n = kSplit ? N : 1; };

struct Data : Totals {       // what is saved
  SfStats sf[kLanes];
  Repeats rep[kLanes];
  Node nodes[kMaxNodes];
  Relay relays[kMaxRelays];
  Edge edges[kMaxEdges];
  Slot slots[kSlots];
  Hour hours[kHours];
  WeekHour week[kWeek];
  Cross cross[kMaxCross];
  Fate fate[kDays];
  Change changes[kChanges];  // newest first
  Settings settings;         // as last seen
  NodeSplit node_sf[SplitSize<kMaxNodes>::n];        // same index as the record they belong to
  RelaySplit relay_sf[SplitSize<kMaxRelays>::n];
  SlotSplit slot_sf[SplitSize<kSlots>::n];
  HourSplit hour_sf[SplitSize<kHours>::n];
  FateSplit fate_sf[SplitSize<kDays>::n];
  TotalSplit split;
  NodeFreq node_freq[SplitSize<kMaxNodes>::n];       // index and ID as above
  RelayFreq relay_freq[SplitSize<kMaxRelays>::n];
  GainCount gain;
  SlotFail slot_fail[kSlots];                        // same index as the slot or hour
  HourFail hour_fail[kHours];
  Unread slot_unread[kSlots];
  Unread hour_unread[kHours];
  BatteryRuns batt;                                  // runs on battery, see BatteryRuns.h
};

struct Event {
  uint32_t seq, t, hash;
  uint8_t key[4];            // advert sender, 0 = unknown
  uint8_t type : 4, tx : 1, flood : 1;
  uint8_t dup : 2;           // 1 = heard before, 2 = sent by this node and repeated by others
  uint8_t hops, hash_size, sf, path_n;
  int8_t snr4;
  int16_t rssi;
  uint16_t len;
  uint8_t gain;              // 0 = not known
  int32_t freq_hz;
  uint8_t path[kEventPath];  // the last path_n hashes of a flood path
};

// A flood packet and what we did with it. Its copies are in CopyRing. Not saved.
struct Flow {
  struct Rep { uint32_t ms; uint8_t sf, hops, picked; };   // our transmissions
  uint32_t id, hash, t, t0_ms;                    // id 0 = free
  uint32_t first;            // where its copies begin in the ring
  uint16_t copies, len;      // copies heard; the first n are kept
  uint16_t sf_mask;          // bit n = heard on SFn
  uint8_t key[4];            // advert sender, 0 = unknown
  uint8_t type : 4, own : 1, crossed : 1;
  uint8_t lost : 1;          // the ring had no room left for its first copies
  uint8_t hash_size, n, n_rep;
  Rep rep[4];
};

struct Copy { uint32_t ms; const uint8_t* path; int8_t snr4; uint8_t sf, hops; };  // ms after the first copy

// The copies of all recent flood packets one after the other, each only as long as
// its path: a fixed place for the longest possible path would take ten times as much.
class CopyRing {
  struct Head { uint32_t ms; uint16_t flow; int8_t snr4; uint8_t sf, hops, bytes; };
  static const uint32_t kHead = 10;
  static const uint8_t kSkip = 0xFF;              // bytes: nothing more before the end of the ring
  uint8_t _b[kCopyBytes];
  uint32_t _first, _end;                          // positions, counted on without wrapping

  void head(uint32_t pos, Head& h) const { memcpy(&h, _b + pos % kCopyBytes, kHead); }
  // Moves pos to the next record at or after it; false at the end.
  bool find(uint32_t& pos, Head& h) const {
    while (pos != _end) {
      const uint32_t left = kCopyBytes - pos % kCopyBytes;
      if (left >= kHead) { head(pos, h); if (h.bytes != kSkip) return true; }
      pos += left;
    }
    return false;
  }
public:
  uint32_t end() const { return _end; }           // where the next copy goes
  // The next copy of a flow at or after pos; pos then stands behind it.
  bool next(uint32_t& pos, uint32_t flow, Copy& c) const {
    if ((int32_t)(pos - _first) < 0) pos = _first;
    Head h;
    while (find(pos, h)) {
      const uint8_t* path = _b + pos % kCopyBytes + kHead;
      pos += kHead + h.bytes;
      if (h.flow != (uint16_t)flow) continue;
      c.ms = h.ms; c.path = path; c.snr4 = h.snr4; c.sf = h.sf; c.hops = h.hops;
      return true;
    }
    return false;
  }
  // Calls gone(flow) for every copy that had to make room.
  template <typename F> void add(uint32_t flow, const Copy& c, uint8_t bytes, F gone) {
    const uint32_t need = kHead + bytes, left = kCopyBytes - _end % kCopyBytes;
    const uint32_t take = need <= left ? need : left + need;
    Head h;
    while (_end + take - _first > (uint32_t)kCopyBytes) {
      if (!find(_first, h)) break;                // only the unused rest before the end was left
      gone(h.flow);
      _first += kHead + h.bytes;
    }
    if (need > left) {
      if (left >= kHead) { memset(&h, 0, sizeof(h)); h.bytes = kSkip; memcpy(_b + _end % kCopyBytes, &h, kHead); }
      if (_first == _end) _first += left;
      _end += left;
    }
    h.ms = c.ms; h.flow = (uint16_t)flow; h.snr4 = c.snr4; h.sf = c.sf; h.hops = c.hops; h.bytes = bytes;
    memcpy(_b + _end % kCopyBytes, &h, kHead);
    memcpy(_b + _end % kCopyBytes + kHead, c.path, bytes);
    _end += need;
  }
};

struct Packet {              // what the hooks report
  bool tx;
  uint8_t type; bool flood;
  uint8_t hash_size, hops; const uint8_t* path;
  const uint8_t* payload; uint16_t payload_len;
  uint16_t len;
  int8_t snr4; int16_t rssi; uint8_t sf;
  uint32_t ms;               // millis()
  uint32_t air_ms;           // time on air at its SF
  uint8_t gain = 0;          // step the receiver chose, 1 to 13; 0 = not known
  int32_t freq_hz = kNoFreq; // how far the sender is off
};

// The middle one of the last three values: a single wrong reading of the battery (seen on
// a Heltec V3: 4.77 V between readings of 4.0 V) disappears.
struct MedianOf3 {
  uint16_t v[3]; uint8_t n;
  uint16_t add(uint16_t x) {
    v[0] = v[1]; v[1] = v[2]; v[2] = x;
    if (n < 3) n++;
    if (n < 3) return x;
    const uint16_t lo = v[0] < v[1] ? v[0] : v[1], hi = v[0] < v[1] ? v[1] : v[0];
    return x < lo ? lo : x > hi ? hi : x;
  }
};

struct Sample { int16_t noise; uint16_t batt_mv, heap_kb; uint32_t tx_air_ms; };

inline uint32_t fnv(const uint8_t* p, size_t n, uint32_t h = 2166136261UL) {
  while (n--) { h ^= *p++; h *= 16777619UL; }
  return h;
}

struct Fix { int64_t num; int64_t den; int digits; };   // num / den with that many decimals

// Bounded JSON text writer. After an overflow ok() is false and the text is unusable.
// Own number formatting: printf needs several times as long on these chips, most of
// all for floating point, which they calculate in software.
class Writer {
  char* _b; size_t _cap, _n; bool _ok;
  void c(char ch) { if (_n < _cap) _b[_n++] = ch; else _ok = false; }
  void digits(uint64_t v, int min) {
    char t[20]; int n = 0;
    uint32_t low = (uint32_t)v;
    if (v >> 32) { do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); }
    else do { t[n++] = (char)('0' + low % 10); low /= 10; } while (low);
    while (n < min) t[n++] = '0';
    while (n) c(t[--n]);
  }
  void one(const char* s) { while (*s) c(*s++); }
  void one(char* s) { one((const char*)s); }
  void one(const Fix& f) {
    int64_t scale = 1;
    for (int i = 0; i < f.digits; i++) scale *= 10;
    uint64_t v = (uint64_t)((f.num < 0 ? -f.num : f.num) * scale + f.den / 2) / (uint64_t)f.den;
    if (f.num < 0 && v) c('-');
    digits(v / (uint64_t)scale, 1);
    if (f.digits) { c('.'); digits(v % (uint64_t)scale, f.digits); }
  }
  template <typename T> void one(T v) {
    if (v < 0) { c('-'); digits((uint64_t)(-(int64_t)v), 1); } else digits((uint64_t)v, 1);
  }
public:
  Writer(char* b, size_t cap) : _b(b), _cap(cap), _n(0), _ok(true) {}
  bool ok() const { return _ok; }
  size_t size() const { return _n; }
  // Text as it is, numbers in decimal.
  template <typename... A> void put(const A&... a) { int x[] = {0, (one(a), 0)...}; (void)x; }
  void hex(const uint8_t* p, size_t n) {
    static const char d[] = "0123456789abcdef";
    for (; n--; p++) { c(d[*p >> 4]); c(d[*p & 15]); }
  }
  // Node names arrive over the air: escape everything JSON gives a meaning to.
  // Bytes that are not complete UTF-8 are left out: names arrive by radio and are cut
  // to fit, which can split a character (an emoji is 4 bytes).
  void str(const char* s) {
    c('"');
    for (; *s; s++) {
      uint8_t ch = (uint8_t)*s;
      if (ch == '"' || ch == '\\') { c('\\'); c((char)ch); }
      else if (ch < 0x20 || ch == 0x7f) { one("\\u00"); hex(&ch, 1); }
      else if (ch < 0x80) c((char)ch);
      else {
        const int more = ch >= 0xC2 && ch <= 0xDF ? 1 : ch >= 0xE0 && ch <= 0xEF ? 2 : ch >= 0xF0 && ch <= 0xF4 ? 3 : -1;
        int i = 1;
        while (i <= more && ((uint8_t)s[i] & 0xC0) == 0x80) i++;   // stops at the end of the text too
        if (more < 0 || i <= more) continue;
        for (int k = 0; k <= more; k++) c(s[k]);
        s += more;
      }
    }
    c('"');
  }
  template <typename T> void list(const T* v, int n) {
    c('[');
    for (int i = 0; i < n; i++) { if (i) c(','); one(v[i]); }
    c(']');
  }
};

// How easily a password is guessed: 0 = blank or a factory default, 1 = weak, 2 = fine.
inline int ratePassword(const char* s) {
  static const char* const DEFAULTS[] = {"", "password", "hello", "admin", "guest"};
  for (const char* d : DEFAULTS) if (strcmp(s, d) == 0) return 0;
  const size_t n = strlen(s);
  bool letters = false, others = false;
  for (const char* p = s; *p; p++) if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) letters = true; else others = true;
  return n < 8 || (!(letters && others) && n < 12) ? 1 : 2;
}

enum Part : uint8_t { LIVE, NODES, HISTORY, FLOWS };

inline Part partOf(const char* name) {
  return strcmp(name, "nodes") == 0 ? NODES : strcmp(name, "history") == 0 ? HISTORY : strcmp(name, "flows") == 0 ? FLOWS : LIVE;
}

// Where a reply stands between two calls of Collector::json().
struct Cursor {
  Part part;
  uint32_t now;              // time of the request
  uint32_t since;            // LIVE: number of the last event known; NODES, HISTORY: only what changed since then
  uint8_t section;
  bool more;                 // an entry was written in this list: the next one needs a comma
  uint32_t i, end, pos;
  uint8_t n;
};

class Collector {
  bool _batt_first = true;   // the next battery reading is the first since the start
public:
  Data d;
  Event events[kEvents];
  Flow flows[kFlows];
  CopyRing copies;
  uint32_t flow_seq;
  uint32_t folds;            // counts changes of what a lane stands for, see lane()
  uint8_t self[3];           // start of this node's key; set after clear()
  uint32_t seq;              // number of the newest event; restarts with the node

  void clear() {
    memset((void*)this, 0, sizeof(*this));
    memset(d.lane_sf, kFreeLane, sizeof(d.lane_sf));
    _batt_first = true;
    own_freq[0] = INT32_MIN; chip_temp[0] = noise_band2[0] = INT16_MIN;   // "not known", which the memset above has just wiped
  }

  static uint32_t validTime(uint32_t now) { return now >= kMinValidTime ? now : 0; }

  void onPacket(uint32_t now, const Packet& p) {
    now = validTime(now);
    if (now && !d.since) d.since = now;
    if (now && !d.split.since) { d.split.since = now; memcpy(d.split.before, d.rep, sizeof(d.rep)); }
    uint8_t type = p.type & 15;
    uint32_t hash = fnv(p.payload, p.payload_len, fnv(&type, 1));
    uint8_t dup = 0;
    if (!p.tx) {
      for (int i = 0; i < kEvents; i++) {
        if (!events[i].seq || events[i].hash != hash) continue;
        // Forwarded packets were received first, own ones were not.
        bool own = events[i].tx && events[i].hops == 0;
        dup = own || events[i].dup == 2 ? 2 : 1;
        if (dup == 2) break;
      }
    }

    Event& e = events[seq % kEvents];
    memset(&e, 0, sizeof(e));
    e.seq = ++seq; e.t = now; e.hash = hash;
    e.tx = p.tx; e.type = type; e.flood = p.flood; e.hops = p.hops;
    e.hash_size = p.hash_size; e.sf = p.sf; e.dup = dup;
    e.snr4 = p.snr4; e.rssi = p.rssi; e.len = p.len; e.gain = p.gain; e.freq_hz = p.freq_hz;

    Slot* s = now ? slot(now) : NULL;
    if (p.flood && p.hash_size >= 1 && p.hash_size <= 3) flow(now, hash, p);
    const int k = lane(p.sf);
    if (p.tx) {
      d.sf[k].tx++;
      d.tx++; d.bytes_tx += p.len;
      if (s) bump(s->tx);
      if (s && kSplit) { SlotSplit& x = slotSplit(s); bump(x.tx[k]); x.tx_air_ms[k] += p.air_ms; }
      return;
    }

    SfStats& f = d.sf[k];
    if (!f.rx || p.snr4 < f.weakest_snr4) { f.weakest_snr4 = p.snr4; f.weakest_at = now; }
    if (!f.rx || p.snr4 > f.strongest_snr4) { f.strongest_snr4 = p.snr4; f.strongest_at = now; }
    f.rx++; f.bytes += p.len; f.air_ms += p.air_ms; f.snr4_sum += p.snr4;
    if (now) f.last = now;
    f.by_type[type]++; f.air_by_type[type] += p.air_ms;
    if (dup) f.dup++;
    if (p.gain && p.gain < kGains) { if (!d.gain.since) d.gain.since = now; d.gain.n[k][p.gain]++; }
    int bin = (p.snr4 + 80) / 8;      // -20 dB = 0
    f.snr_hist[bin < 0 ? 0 : bin > 19 ? 19 : bin]++;

    if (p.flood) {      // a direct packet's path lists the hops still to come, not those travelled
      f.flood++;
      f.by_hops[p.hops > 16 ? 16 : p.hops]++;
      if (p.hops > f.max_hops) { f.max_hops = p.hops; f.max_hops_at = now; }
      if (p.hash_size >= 1 && p.hash_size <= 3 && p.hops) recordPath(now, p, e, k);
    }

    if (s) {
      bump(s->rx[k]);
      if (dup) bump(s->dup);
      if (p.flood) bump(s->flood);
      s->snr4_sum[k] += p.snr4;
      s->rx_air_ms[k] += p.air_ms;
      Hour& h = hour(now);
      bump(h.rx[k]);
      d.week[weekHour(now)].rx[k]++;
      uint32_t sum = 0;
      for (int i = 0; i < kLanes; i++) sum += h.rx[i];
      if (sum > d.busiest_hour_rx) { d.busiest_hour_rx = sum; d.busiest_hour = h.id * 3600; }
    }
  }

  void onTxFail() { d.tx_fail++; }

  void onRxFail(uint32_t now, const RxFail::Entry& e) {
    now = validTime(now);
    if (!now) return;
    const int limit4 = -10 * (e.sf - 4);           // dB * 4: -7.5 dB on SF7, 2.5 dB less per step
    const Failure f = e.kind == RxFail::EMPTY ? BROKEN_OFF : e.kind == RxFail::REJECTED ? REJECTED
                      : e.sf >= 5 && e.snr4 < limit4 ? WEAK : DISTURBED;
    const int k = lane(e.sf);
    bump(failRecord(d.slot_fail, now / kSlotSecs).n[k][f]);
    bump(failRecord(d.hour_fail, now / 3600).n[k][f]);
  }
  void onRxUnread(uint32_t now, uint32_t n) {
    now = validTime(now);
    if (!now) return;
    failRecord(d.slot_unread, now / kSlotSecs).n += n;
    failRecord(d.hour_unread, now / 3600).n += n;
  }
  // Since boot, not saved:
  uint32_t forced = 0;     // sent although the channel did not become free
  int32_t own_freq[3] = {INT32_MIN, 0, 0};    // the node's own frequency error (ClockRef.h): Hz, how exact in Hz, hours measured; INT32_MIN = not known
  int16_t noise_now = 0; uint32_t noise_khz = 0;   // the noise floor of this moment on the own channel, dBm; 0 = not measured
  int16_t noise_band2[2] = {INT16_MIN, 0};         // the radio's second band (BandNoise.h): lowest and highest level, dBm; INT16_MIN = not measured
  int16_t chip_temp[3] = {INT16_MIN, 0, 0};   // of the radio chip, tenths of a degree: now, lowest, highest since the restart; INT16_MIN = not known
  uint32_t rejected[5] = {};   // received without an error but unusable, by reason (RxReject.h); since the restart
  RxTiming timing;         // coding rates of the received packets

  void onSettings(uint32_t now, const int16_t* v) {
    now = validTime(now);
    if (!now) return;                              // seen again once the clock is set
    for (int i = 0; i < kSettings; i++) {
      if (d.settings.known && d.settings.v[i] != v[i]) {
        memmove(&d.changes[1], &d.changes[0], sizeof(Change) * (kChanges - 1));
        Change& x = d.changes[0];
        x.t = now; x.what = (uint8_t)i; x.unused = 0; x.was = d.settings.v[i]; x.is = v[i];
        memcpy(x.before, d.rep, sizeof(x.before));
      }
      d.settings.v[i] = v[i];
    }
    d.settings.known = 1;
  }

  void onDecision(uint32_t now, Decision why, uint8_t sf) {
    now = validTime(now);
    if (!now || why >= kDecisions) return;
    const uint16_t id = (uint16_t)(now / 86400);
    Fate& f = d.fate[id % kDays];
    if (f.id != id) { memset(&f, 0, sizeof(f)); f.id = id; }
    f.n[why]++;
    if (kSplit) {
      FateSplit& x = d.fate_sf[id % kDays];
      if (x.id != id) { memset(&x, 0, sizeof(x)); x.id = id; }
      x.n[lane(sf)][why]++;
    }
  }

  // A verified advert. Signal values come from the event recorded for the same
  // payload: floods are processed later, when the radio has moved on.
  // sf: the one it was received on, 0 = not known.
  void onAdvert(uint32_t now, const uint8_t* pub_key, uint8_t type, const char* name,
                bool has_loc, int32_t lat, int32_t lon, uint8_t hops, bool shared,
                const uint8_t* payload, uint16_t payload_len, uint8_t sf = 0) {
    now = validTime(now);
    Node& n = node(pub_key);
    if (!n.used) {
      memset(&n, 0, sizeof(n));
      memcpy(n.key, pub_key, sizeof(n.key));
      n.used = 1; n.first_seen = now; n.min_hops = 0xFF;
      n.best_snr4 = INT8_MIN;
    }
    const Node before = n;
    if (!n.first_seen) n.first_seen = now;
    if (now) n.last_seen = now;
    n.adverts++;
    n.type = type;
    if (name && name[0]) { strncpy(n.name, name, sizeof(n.name) - 1); n.name[sizeof(n.name) - 1] = 0; }
    if (has_loc && (lat || lon) && lat >= -90000000 && lat <= 90000000 && lon >= -180000000 && lon <= 180000000) {
      n.has_loc = 1; n.lat = lat; n.lon = lon;
    }
    uint8_t adv = 4;    // PAYLOAD_TYPE_ADVERT
    uint32_t hash = fnv(payload, payload_len, fnv(&adv, 1));
    Event* first = NULL;
    for (int i = 0; i < kEvents; i++) {
      Event& e = events[i];
      if (!e.seq || e.tx || e.hash != hash) continue;
      memcpy(e.key, pub_key, 4);
      if (e.hops != hops) continue;
      const bool better = first && sf && e.sf == sf && first->sf != sf, worse = first && sf && e.sf != sf && first->sf == sf;
      if (!first || better || (!worse && e.seq < first->seq)) first = &e;
    }
    for (int i = 0; i < kFlows; i++) if (flows[i].id && flows[i].hash == hash) memcpy(flows[i].key, pub_key, 4);
    if (shared) return;     // re-sent by someone else: says nothing about distance or signal
    if (now && payload_len >= 36) {      // key, then the sender's clock
      uint32_t theirs = payload[32] | (uint32_t)payload[33] << 8 | (uint32_t)payload[34] << 16 | (uint32_t)payload[35] << 24;
      n.clock_off = (int32_t)(theirs - now); n.has_clock = 1;
    }
    n.hops = hops;
    if (hops < n.min_hops) n.min_hops = hops;
    if (first) { n.sf = first->sf; n.sf_mask |= (uint16_t)(1u << (first->sf <= 12 ? first->sf : 0)); }
    if (hops == 0 && first) {
      n.direct++;
      if (now) n.last_direct = now;
      n.snr4 = first->snr4; n.rssi = first->rssi;
      if (n.snr4 > n.best_snr4) n.best_snr4 = n.snr4;
      if (n.spark_n == kSpark) { memmove(n.spark, n.spark + 1, kSpark - 1); n.spark_n--; }
      n.spark[n.spark_n++] = n.snr4;
      if (kSplit && first->freq_hz != kNoFreq) {
        NodeFreq& x = d.node_freq[&n - d.nodes];
        if (memcmp(x.key, n.key, sizeof(x.key)) != 0) { memset(&x, 0, sizeof(x)); memcpy(x.key, n.key, sizeof(x.key)); }
        x.e.add(first->freq_hz);
      }
    }
    if (kSplit && first) splitNode(now, before, n, hops);
  }

  // Once a minute. The airtime is what was added since the previous sample.
  void onSample(uint32_t now, const Sample& v) {
    now = validTime(now);
    if (!now) return;
    if (!d.since) d.since = now;
    Slot* s = slot(now);
    s->noise = v.noise; s->batt_mv = v.batt_mv; s->heap_kb = v.heap_kb;
    s->tx_air_ms += v.tx_air_ms;
    hour(now);
    failRecord(d.slot_fail, now / kSlotSecs); failRecord(d.hour_fail, now / 3600);
    failRecord(d.slot_unread, now / kSlotSecs); failRecord(d.hour_unread, now / 3600);
    d.batt.add(now, v.batt_mv, _batt_first); _batt_first = false;
  }
  bool onBattery() const { return d.batt.open() != NULL; }

  // ---- JSON for /api/statistics ----

  static Cursor begin(Part part, uint32_t now, uint32_t since) {
    Cursor c;
    memset(&c, 0, sizeof(c));
    c.part = part; c.now = validTime(now); c.since = since;
    return c;
  }

  // Writes the next piece of a reply, at most kItem bytes; false when all is written.
  // The collection may change between two calls: every piece is right by itself.
  bool json(Cursor& c, Writer& w) const {
    switch (c.part) {
      case NODES: return nodesJson(c, w);
      case HISTORY: return historyJson(c, w);
      case FLOWS: return flowsJson(c, w);
      default: return liveJson(c, w);
    }
  }

private:
  static bool nextSection(Cursor& c) { c.section++; c.i = 0; c.more = false; return true; }
  static const char* comma(Cursor& c) { const char* s = c.more ? "," : ""; c.more = true; return s; }

  int laneOf(uint8_t sf) const {
    for (int k = 0; k < kLanes; k++) if (d.lane_sf[k] == sf) return k;
    return -1;
  }
  // Calls f(lane, sf) for the lanes in use: SF5 to SF12, then 0 = unknown.
  template <typename F> void eachSf(F f) const {
    for (int i = 5; i <= 13; i++) { const uint8_t sf = (uint8_t)(i % 13); const int k = laneOf(sf); if (k >= 0) f(k, sf); }
  }

  void timingJson(Writer& w) const {       // [[sf, packets with 4/5, 4/6, 4/7, 4/8, unclear] ...]
    w.put("[");
    bool first = true;
    for (int i = 0; i < 8; i++) {
      const uint32_t* s = timing.seen[i];
      if (!(s[0] + s[1] + s[2] + s[3])) continue;
      w.put(first ? "[" : ",[", i + 5, ",", s[0], ",", s[1], ",", s[2], ",", s[3], ",", timing.unclear[i], "]");
      first = false;
    }
    w.put("]");
  }

  bool liveJson(Cursor& c, Writer& w) const {
    switch (c.section) {
      case 0:
        c.end = seq;         // what arrives while this reply is on its way belongs to the next one
        w.put("{\"now\":", c.now, ",\"seq\":", seq, ",\"since\":", d.since, ",\"tx\":", d.tx, ",\"tx_fail\":", d.tx_fail,
              ",\"bytes_tx\":", d.bytes_tx, ",\"forced\":", forced,
              ",\"rejected\":[", rejected[0], ",", rejected[1], ",", rejected[2], ",", rejected[3], ",", rejected[4], "],\"cr\":"); timingJson(w);
        if (chip_temp[0] != INT16_MIN) w.put(",\"chip_temp\":[", Fix{chip_temp[0], 10, 1}, ",", Fix{chip_temp[1], 10, 1}, ",", Fix{chip_temp[2], 10, 1}, "]");
        if (noise_now) w.put(",\"noise_now\":[", noise_now, ",", noise_khz, "]");
        if (noise_band2[0] != INT16_MIN) w.put(",\"noise_band2\":[", noise_band2[0], ",", noise_band2[1], "]");
        if (own_freq[0] != INT32_MIN) w.put(",\"own_freq\":[", own_freq[0], ",", own_freq[1], ",", own_freq[2], "]");
        w.put(",\"hour\":", d.busiest_hour, ",\"hour_rx\":", d.busiest_hour_rx, ",\"sfs\":[");
        return nextSection(c);
      case 1:                // "sf":0 = unknown
        while (c.i < 9) {
          const uint8_t sf = (uint8_t)((5 + c.i++) % 13);
          const int k = laneOf(sf);
          if (k < 0 || !d.sf[k].rx) continue;
          const SfStats& f = d.sf[k];
          w.put(comma(c), "{\"sf\":", sf, ",\"rx\":", f.rx, ",\"dup\":", f.dup, ",\"flood\":", f.flood, ",\"tx\":", f.tx,
                ",\"bytes\":", f.bytes, ",\"air\":", f.air_ms, ",\"last\":", f.last, ",\"snr\":", Fix{f.snr4_sum, 4 * (int64_t)f.rx, 2});
          w.put(",\"weak\":", Fix{f.weakest_snr4, 4, 2}, ",\"weak_at\":", f.weakest_at, ",\"strong\":", Fix{f.strongest_snr4, 4, 2},
                ",\"strong_at\":", f.strongest_at, ",\"mh\":", f.max_hops, ",\"mh_at\":", f.max_hops_at);
          w.put(",\"types\":"); w.list(f.by_type, 16);
          w.put(",\"tair\":"); w.list(f.air_by_type, 16);
          w.put(",\"hops\":"); w.list(f.by_hops, 17);
          w.put(",\"hist\":"); w.list(f.snr_hist, 20);
          w.put("}");
          return true;
        }
        return nextSection(c);
      case 2: {              // rep: [sf,repeated,first,carried on,average wait ms,own sent,own carried on]
        w.put("],\"self\":\""); w.hex(self, 3);
        w.put("\",\"floods\":", d.floods, ",\"crossed\":", d.crossed, ",\"rep\":[");
        const char* sep = "";
        eachSf([&](int k, uint8_t sf) {
          const Repeats& r = d.rep[k];
          if (!r.total && !r.own) return;
          w.put(sep, "[", sf, ",", r.total, ",", r.first, ",", r.picked, ",", r.total ? r.wait_ms / r.total : 0, ",", r.own, ",", r.own_picked, "]");
          sep = ",";
        });
        w.put("],\"fate\":["); sep = "";       // [day,count per Decision ...]
        for (const Fate& x : d.fate) {
          if (!x.id || x.id + kDays <= c.now / 86400) continue;
          w.put(sep, "[", x.id); sep = ",";
          for (uint32_t v : x.n) w.put(",", v);
          w.put("]");
        }
        w.put("],\"changes\":[");
        return nextSection(c);
      }
      case 3:                // [time,Setting,was,is,[[sf,repeated,first,carried on,wait ms in all] before it ...]], newest first
        while (c.i < (uint32_t)kChanges) {
          const Change& x = d.changes[c.i++];
          if (!x.t) continue;
          w.put(comma(c), "[", x.t, ",", x.what, ",", x.was, ",", x.is, ",[");
          const char* sep = "";
          eachSf([&](int k, uint8_t sf) {
            const Repeats& r = x.before[k];
            if (!r.total) return;
            w.put(sep, "[", sf, ",", r.total, ",", r.first, ",", r.picked, ",", r.wait_ms, "]"); sep = ",";
          });
          w.put("]]");
          return true;
        }
        w.put("],\"cross\":[");
        return nextSection(c);
      case 4:                // [kind,relay,from SF,to SF,packets,last,share of the evidence in packets]
        while (c.i < (uint32_t)kMaxCross) {
          const Cross& x = d.cross[c.i++];
          if (!x.count) continue;
          w.put(comma(c), "[", x.kind, ",\""); w.hex(x.hash, x.hash_size);
          w.put("\",", x.sf_a, ",", x.sf_b, ",", x.count, ",", x.last, ",", Fix{x.points, kPoints, 1}, "]");
          return true;
        }
        w.put("],\"split\":", d.split.since, ",\"by\":[");
        return nextSection(c);
      case 5: {              // since "split": [sf,floods,crossed,repeated,first,carried on]
        const char* sep = "";
        if (kSplit) eachSf([&](int k, uint8_t sf) {
          const Repeats& r = d.rep[k]; const Repeats& b = d.split.before[k];
          w.put(sep, "[", sf, ",", d.split.floods[k], ",", d.split.crossed[k], ",", r.total - b.total, ",", r.first - b.first, ",", r.picked - b.picked, "]");
          sep = ",";
        });
        w.put("],\"fates\":[");
        return nextSection(c);
      }
      case 6:                // [day,sf,count per Decision ...]
        while (kSplit && c.i < (uint32_t)(kDays * 9)) {
          const FateSplit& x = d.fate_sf[c.i / 9];
          const uint8_t sf = (uint8_t)((5 + c.i++ % 9) % 13);
          const int k = laneOf(sf);
          if (k < 0 || !x.id || x.id + kDays <= c.now / 86400) continue;
          uint32_t all = 0;
          for (uint32_t v : x.n[k]) all |= v;
          if (!all) continue;
          w.put(comma(c), "[", x.id, ",", sf);
          for (uint32_t v : x.n[k]) w.put(",", v);
          w.put("]");
          return true;
        }
        w.put("],\"gain_since\":", d.gain.since, ",\"gain\":["); {      // [sf,packets with gain step 1 ... 13]
          const char* sep = "";
          eachSf([&](int k, uint8_t sf) {
            uint32_t all = 0;
            for (uint32_t v : d.gain.n[k]) all |= v;
            if (!all) return;
            w.put(sep, "[", sf); sep = ",";
            for (int i = 1; i < kGains; i++) w.put(",", d.gain.n[k][i]);
            w.put("]");
          });
        }
        w.put("],\"events\":[");
        nextSection(c);
        c.i = c.since > c.end ? 0 : c.since;      // ahead of us: the node restarted
        if (c.end - c.i > kEventsPerReply) c.i = c.end - kEventsPerReply;
        return true;
      case 7:                // [seq,time,tx,type,flood,hops,sf,snr,rssi,len,dup,sender,hash size,path(,gain step,Hz off)]
        while (c.i < c.end) {
          const Event& e = events[c.i % kEvents];
          if (e.seq != ++c.i) continue;           // overwritten meanwhile
          w.put(comma(c), "[", e.seq, ",", e.t, ",", (int)e.tx, ",", (int)e.type, ",", (int)e.flood, ",", e.hops, ",", e.sf, ",",
                Fix{e.snr4, 4, 2}, ",", e.rssi, ",", e.len, ",", (int)e.dup, ",\"");
          if (e.key[0] | e.key[1] | e.key[2] | e.key[3]) w.hex(e.key, 4);
          w.put("\",", e.hash_size, ",\"");
          w.hex(e.path, (size_t)e.path_n * e.hash_size);
          w.put("\"");
          if (e.gain) { w.put(",", e.gain, ","); if (e.freq_hz == kNoFreq) w.put("null"); else w.put(e.freq_hz); }
          w.put("]");
          return true;
        }
        w.put("]}");
        return nextSection(c);
      default: return false;
    }
  }

  bool nodesJson(Cursor& c, Writer& w) const {
    switch (c.section) {
      case 0:
        w.put("{\"now\":", c.now, ",\"max\":", kMaxNodes, ",\"nodes\":[");
        return nextSection(c);
      case 1:
        while (c.i < (uint32_t)kMaxNodes) {
          const Node& n = d.nodes[c.i++];
          if (!n.used || (n.last_seen && n.last_seen < c.since)) continue;
          w.put(comma(c), "{\"k\":\""); w.hex(n.key, sizeof(n.key));
          w.put("\",\"n\":"); w.str(n.name);
          w.put(",\"t\":", (int)n.type, ",\"f\":", n.first_seen, ",\"l\":", n.last_seen, ",\"c\":", n.adverts, ",\"h\":", n.hops,
                ",\"sf\":", n.sf, ",\"sm\":", n.sf_mask);
          if (n.min_hops != 0xFF) w.put(",\"mh\":", n.min_hops);
          if (n.has_loc) w.put(",\"lat\":", Fix{n.lat, 1000000, 6}, ",\"lon\":", Fix{n.lon, 1000000, 6});
          if (n.has_clock) w.put(",\"ck\":", n.clock_off);
          if (n.direct) {
            w.put(",\"d\":", n.direct, ",\"ld\":", n.last_direct, ",\"snr\":", Fix{n.snr4, 4, 2}, ",\"best\":", Fix{n.best_snr4, 4, 2},
                  ",\"rssi\":", n.rssi, ",\"sp\":");
            w.list(n.spark, n.spark_n);
          }
          const FreqError* q = freqOf(n);
          if (q) w.put(",\"fo\":[", q->n, ",", Fix{q->hz16, 16, 0}, "]");      // adverts measured, average Hz off
          const NodeSplit* x = splitOf(n);
          if (x) {           // "s": per SF, of nodes heard on several: [sf,first,last,adverts,relays,direct,last direct,snr,best,rssi,[latest snr*4 ...]]
            const char* sep = ",\"s\":[";
            eachSf([&](int k, uint8_t sf) {
              const NodeSf& v = x->sf[k];
              if (!v.adverts) return;
              w.put(sep, "[", sf, ",", v.first, ",", v.last, ",", v.adverts, ",", v.hops, ",", v.direct, ",", v.last_direct, ",",
                    Fix{v.snr4, 4, 2}, ",", Fix{v.best_snr4, 4, 2}, ",", v.rssi, ",");
              w.list(v.spark, v.spark_n);
              w.put("]"); sep = ",";
            });
            if (*sep == ',' && !sep[1]) w.put("]");
          }
          w.put("}");
          return true;
        }
        w.put("],\"relays\":[");
        return nextSection(c);
      case 2:                // [hash,[[sf,packets,average snr,airtime ms],...],best snr,last,[[day,packets,average snr],...]]
                             // and when heard on several SFs: [[sf,best snr,last,[[day,packets,average snr],...]],...]
                             // (empty otherwise, if the frequency error follows: [packets measured, average Hz off])
        while (c.i < (uint32_t)kMaxRelays) {
          const Relay& r = d.relays[c.i++];
          if (!r.hash_size || (r.last && r.last < c.since)) continue;
          w.put(comma(c), "[\""); w.hex(r.hash, r.hash_size); w.put("\",[");
          const char* sep = "";
          eachSf([&](int k, uint8_t sf) {
            if (!r.packets[k]) return;
            w.put(sep, "[", sf, ",", r.packets[k], ",", Fix{r.snr4_sum[k], 4 * (int64_t)r.packets[k], 2}, ",", r.air_ms[k], "]"); sep = ",";
          });
          w.put("],", Fix{r.best_snr4, 4, 2}, ",", r.last, ",["); sep = "";
          for (const Relay::Day& a : r.days) {
            if (a.n) { w.put(sep, "[", a.id, ",", a.n, ",", Fix{a.snr4_sum, 4 * (int64_t)a.n, 1}, "]"); sep = ","; }
          }
          w.put("]");
          const RelaySplit* x = splitOf(r);
          if (x) {
            w.put(",["); sep = "";
            eachSf([&](int k, uint8_t sf) {
              const RelaySf& v = x->sf[k];
              if (!v.last) return;
              w.put(sep, "[", sf, ",", Fix{v.best_snr4, 4, 2}, ",", v.last, ",[");
              const char* s2 = "";
              for (int i = 0; i < kDays; i++)
                if (v.n[i]) { w.put(s2, "[", r.days[i].id, ",", v.n[i], ",", Fix{v.snr4_sum[i], 4 * (int64_t)v.n[i], 1}, "]"); s2 = ","; }
              w.put("]]"); sep = ",";
            });
            w.put("]");
          }
          const FreqError* q = freqOf(r);
          if (q) w.put(x ? ",[" : ",[],[", q->n, ",", Fix{q->hz16, 16, 0}, "]");
          w.put("]");
          return true;
        }
        w.put("],\"edges\":[");
        return nextSection(c);
      case 3:                // [from,to,[[sf,packets],...],last]
        while (c.i < (uint32_t)kMaxEdges) {
          const Edge& e = d.edges[c.i++];
          if (!e.hash_size || (e.last && e.last < c.since)) continue;
          w.put(comma(c), "[\""); w.hex(e.a, e.hash_size); w.put("\",\""); w.hex(e.b, e.hash_size); w.put("\",");
          perSf(w, e.packets);
          w.put(",", e.last, "]");
          return true;
        }
        w.put("]}");
        return nextSection(c);
      default: return false;
    }
  }

  template <typename T> void perSf(Writer& w, const T* v) const {     // [[sf,number],...]
    const char* sep = "";
    w.put("[");
    eachSf([&](int k, uint8_t sf) { if (v[k]) { w.put(sep, "[", sf, ",", v[k], "]"); sep = ","; } });
    w.put("]");
  }

  // Counts c.i up over the last n periods; true with the id of the next one to look at.
  static bool period(Cursor& c, uint32_t n, uint32_t secs, uint32_t* id) {
    const uint32_t last = c.now / secs;
    while (c.now && c.i < n) {
      *id = last - (n - 1 - c.i++);
      if ((*id + 1) * secs > c.since) return true;
    }
    return false;
  }

  bool historyJson(Cursor& c, Writer& w) const {
    uint32_t id;
    switch (c.section) {
      case 0:
        w.put("{\"now\":", c.now, ",\"step\":", kSlotSecs, ",\"slots\":[");
        return nextSection(c);
      case 1:                // [time,tx,dup,flood,tx airtime ms,noise,battery mV,heap KB,[[sf,rx,rx airtime ms,average snr],...],[[sf,tx,tx airtime ms],...]]
                             // the last one is missing in 5 minutes counted before it existed
        while (period(c, kSlots, kSlotSecs, &id)) {
          const Slot& s = d.slots[id % kSlots];
          if (s.id != id) continue;
          w.put(comma(c), "[", id * kSlotSecs, ",", s.tx, ",", s.dup, ",", s.flood, ",", s.tx_air_ms, ",");
          if (s.batt_mv || s.noise) w.put(s.noise, ",", s.batt_mv, ",", s.heap_kb, ",["); else w.put("null,null,null,[");
          const char* sep = "";
          eachSf([&](int k, uint8_t sf) {
            if (!s.rx[k]) return;
            w.put(sep, "[", sf, ",", s.rx[k], ",", s.rx_air_ms[k], ",", Fix{s.snr4_sum[k], 4 * (int64_t)s.rx[k], 1}, "]"); sep = ",";
          });
          w.put("]");
          const SlotSplit& x = d.slot_sf[kSplit ? id % kSlots : 0];
          if (kSplit && x.id == id) {
            w.put(",["); sep = "";
            eachSf([&](int k, uint8_t sf) { if (x.tx[k]) { w.put(sep, "[", sf, ",", x.tx[k], ",", x.tx_air_ms[k], "]"); sep = ","; } });
            w.put("]");
          }
          w.put("]");
          return true;
        }
        w.put("],\"hours\":[");
        return nextSection(c);
      case 2:                // [time,[[sf,rx],...],repeated,first,carried on,[[sf,repeated,first,carried on],...]]
        while (period(c, kHours, 3600, &id)) {
          const Hour& h = d.hours[id % kHours];
          if (h.id != id) continue;
          w.put(comma(c), "[", id * 3600, ","); perSf(w, h.rx);
          w.put(",", h.rep, ",", h.rep_first, ",", h.rep_picked);
          const HourSplit& x = d.hour_sf[kSplit ? id % kHours : 0];
          if (kSplit && x.id == id) {
            const char* sep = ",[";
            eachSf([&](int k, uint8_t sf) { if (x.rep[k] || x.picked[k]) { w.put(sep, "[", sf, ",", x.rep[k], ",", x.first[k], ",", x.picked[k], "]"); sep = ","; } });
            w.put(sep[1] ? ",[]" : "]");
          }
          w.put("]");
          return true;
        }
        w.put("],\"week\":[");
        return nextSection(c);
      case 3:                // [UTC hour of the week, weeks, [[sf,rx],...]]
        while (c.i < (uint32_t)kWeek) {
          const WeekHour& h = d.week[c.i++];
          const uint32_t ago = ((uint32_t)weekHour(c.now) + kWeek - (c.i - 1)) % kWeek;   // hours since it was last counted
          if (!h.n || (c.since && c.now / 3600 - ago < c.since / 3600)) continue;
          w.put(comma(c), "[", c.i - 1, ",", h.n, ","); perSf(w, h.rx); w.put("]");
          return true;
        }
        w.put("],\"fail\":[");
        return nextSection(c);
      case 4:                // failed receptions, 5 minutes: [time,[[sf,too weak,disturbed,broken off,rejected],...]]
        if (failJson(c, w, d.slot_fail, kSlotSecs)) return true;
        w.put("],\"fail_hours\":[");
        return nextSection(c);
      case 5:                // the same per hour
        if (failJson(c, w, d.hour_fail, 3600)) return true;
        w.put("],\"unread\":[");
        return nextSection(c);
      case 6:                // packet starts that could not be read, 5 minutes: [time,count]
        if (unreadJson(c, w, d.slot_unread, kSlotSecs)) return true;
        w.put("],\"unread_hours\":[");
        return nextSection(c);
      case 7:                // the same per hour
        if (unreadJson(c, w, d.hour_unread, 3600)) return true;
        w.put("],\"batt_runs\":[");
        return nextSection(c);
      case 8:                // runs on battery: [start,end,mV at the start,lowest mV,how it ended: 0 still running, 1 charger, 2 went off]
        if ((int)c.i < d.batt.count()) {
          const BatteryRun& r = d.batt.run[c.i++];
          w.put(comma(c), "[", r.start, ",", r.end, ",", r.mv_start, ",", r.mv_end, ",", (int)r.how, "]");
          return true;
        }
        w.put("]}");
        return nextSection(c);
      default: return false;
    }
  }
  template <int N> bool unreadJson(Cursor& c, Writer& w, const Unread (&a)[N], uint32_t secs) const {
    uint32_t id;
    while (period(c, N, secs, &id)) {
      const Unread& x = a[id % N];
      if (x.id != id) continue;
      w.put(comma(c), "[", id * secs, ",", x.n, "]");
      return true;
    }
    return false;
  }
  template <typename T, int N> bool failJson(Cursor& c, Writer& w, const T (&a)[N], uint32_t secs) const {
    uint32_t id;
    while (period(c, N, secs, &id)) {
      const T& x = a[id % N];
      if (x.id != id) continue;
      w.put(comma(c), "[", id * secs, ",[");
      const char* sep = "";
      eachSf([&](int k, uint8_t sf) {
        uint32_t all = 0;
        for (int i = 0; i < kFailures; i++) all += x.n[k][i];
        if (!all) return;
        w.put(sep, "[", sf); sep = ",";
        for (int i = 0; i < kFailures; i++) w.put(",", x.n[k][i]);
        w.put("]");
      });
      w.put("]]");
      return true;
    }
    return false;
  }

  const Flow* flowById(uint32_t id) const {
    const Flow& f = flows[(id - 1) % kFlows];
    return f.id == id ? &f : NULL;
  }

  // Recent flood packets, newest first:
  // [id,time,type,len,own,sender,hash size,copies heard,[[sf,ms,hops],...] sent by us,[[ms,sf,snr,path],...]]
  bool flowsJson(Cursor& c, Writer& w) const {
    switch (c.section) {
      case 0:
        w.put("{\"flows\":[");
        nextSection(c);
        c.end = flow_seq;
        return true;
      case 1:                // c.i = packets done
        while (c.i < (uint32_t)kFlows && c.i < c.end) {
          const Flow* f = flowById(c.end - c.i);
          if (!f || f->lost) { c.i++; continue; }
          w.put(comma(c), "[", f->id, ",", f->t, ",", (int)f->type, ",", f->len, ",", (int)f->own, ",\"");
          if (f->key[0] | f->key[1] | f->key[2] | f->key[3]) w.hex(f->key, 4);
          w.put("\",", f->hash_size, ",", f->copies, ",[");
          for (int k = 0; k < f->n_rep; k++) w.put(k ? "," : "", "[", f->rep[k].sf, ",", f->rep[k].ms, ",", f->rep[k].hops, "]");
          w.put("],[");
          c.section = 2; c.pos = f->first; c.n = 0;
          return true;
        }
        w.put("]}");
        c.section = 3;
        return true;
      case 2: {              // its copies, one per call
        const uint32_t id = c.end - c.i;
        const Flow* f = flowById(id);
        Copy x;
        if (f && copies.next(c.pos, id, x)) {
          w.put(c.n ? ",[" : "[", x.ms, ",", x.sf, ",", Fix{x.snr4, 4, 2}, ",\"");
          w.hex(x.path, (size_t)x.hops * f->hash_size);
          w.put("\"]");
          c.n = 1;
          return true;
        }
        w.put("]]");
        c.i++; c.section = 1;
        return true;
      }
      default: return false;
    }
  }

public:
  // ---- saved file, see FileWriter ----
  struct Section { void* at; uint16_t size, count; };

  static const int kSections = 27;
  // The lanes' meaning (10) last: a lane that comes into use while saving is then empty
  // in the records written before, never the other way round.
  static int sectionAt(int place) { return place < 10 ? place : place < kSections ? place + 1 : 10; }
  Section section(int id) {
    switch (id) {
      case 1: return sec(d.nodes); case 2: return sec(d.relays); case 3: return sec(d.edges);
      case 4: return sec(d.slots); case 5: return sec(d.hours); case 6: return sec(d.week);
      case 7: return sec(d.cross); case 8: return sec(d.rep); case 9: return sec(d.sf);
      case 10: return Section{(Totals*)&d, (uint16_t)sizeof(Totals), 1};
      case 11: return sec(d.fate); case 12: return sec(d.changes);
      case 13: return Section{&d.settings, (uint16_t)sizeof(Settings), 1};
      case 14: return sec(d.node_sf); case 15: return sec(d.relay_sf); case 16: return sec(d.slot_sf);
      case 17: return sec(d.hour_sf); case 18: return sec(d.fate_sf);
      case 19: return Section{&d.split, (uint16_t)sizeof(TotalSplit), 1};
      case 20: return sec(d.node_freq); case 21: return sec(d.relay_freq);
      case 22: return Section{&d.gain, (uint16_t)sizeof(GainCount), 1};
      case 23: return sec(d.slot_fail); case 24: return sec(d.hour_fail);
      case 25: return sec(d.slot_unread); case 26: return sec(d.hour_unread);
      case 27: return Section{&d.batt, (uint16_t)sizeof(BatteryRuns), 1};
      default: return Section{NULL, 0, 0};
    }
  }
  bool inUse(int id, int i) const {
    switch (id) {
      case 1: return d.nodes[i].used; case 2: return d.relays[i].hash_size; case 3: return d.edges[i].hash_size;
      case 4: return d.slots[i].id; case 5: return d.hours[i].id; case 6: return d.week[i].n;
      case 7: return d.cross[i].count; case 11: return d.fate[i].id; case 12: return d.changes[i].t;
      case 14: return splitOf(d.nodes[i]) != NULL; case 15: return splitOf(d.relays[i]) != NULL;
      case 16: return d.slot_sf[i].id; case 17: return d.hour_sf[i].id; case 18: return d.fate_sf[i].id;
      case 20: return freqOf(d.nodes[i]) != NULL; case 21: return freqOf(d.relays[i]) != NULL;
      case 23: return d.slot_fail[i].id; case 24: return d.hour_fail[i].id;
      case 25: return d.slot_unread[i].id; case 26: return d.hour_unread[i].id; default: return true;
    }
  }

private:
  template <typename T, int N> static Section sec(T (&a)[N]) { return Section{a, (uint16_t)sizeof(T), (uint16_t)N}; }
private:
  // Lane of an SF. If none is free, what was heard on the SF silent for the longest
  // time joins "unknown": more SFs than lanes only come together after the node's
  // own setting was changed several times.
  int lane(uint8_t sf) {
    if (sf < 5 || sf > 12) sf = 0;
    int zero = laneOf(0), k = laneOf(sf);
    if (k < 0) k = laneOf(kFreeLane);
    while (k < 0) {
      int v = -1;
      for (int i = 0; i < kLanes; i++) if (i != zero && (v < 0 || d.sf[i].last < d.sf[v].last)) v = i;
      folds++;
      if (zero >= 0) { fold(v, zero); k = v; }
      else { d.lane_sf[v] = 0; zero = v; if (sf == 0) k = v; }
    }
    d.lane_sf[k] = sf;
    return k;
  }

  static void add(uint32_t& a, uint32_t b) { a += b; }
  static void add(uint8_t& a, uint8_t b) { a = (uint8_t)(a + b > 0xFF ? 0xFF : a + b); }
  static void add(int32_t& a, int32_t b) { a += b; }
  static void add(uint16_t& a, uint16_t b) { a = (uint16_t)(a + b > 0xFFFF ? 0xFFFF : a + b); }
  template <typename T> static void move(T* v, int from, int to) { add(v[to], v[from]); v[from] = 0; }

  static void join(Repeats* v, int from, int to) {
    Repeats& r = v[to]; const Repeats& q = v[from];
    r.total += q.total; r.first += q.first; r.picked += q.picked; r.wait_ms += q.wait_ms; r.own += q.own; r.own_picked += q.own_picked;
    memset(&v[from], 0, sizeof(Repeats));
  }

  void fold(int from, int to) {
    SfStats& a = d.sf[to]; const SfStats& b = d.sf[from];
    if (b.rx && (!a.rx || b.weakest_snr4 < a.weakest_snr4)) { a.weakest_snr4 = b.weakest_snr4; a.weakest_at = b.weakest_at; }
    if (b.rx && (!a.rx || b.strongest_snr4 > a.strongest_snr4)) { a.strongest_snr4 = b.strongest_snr4; a.strongest_at = b.strongest_at; }
    if (b.max_hops > a.max_hops) { a.max_hops = b.max_hops; a.max_hops_at = b.max_hops_at; }
    if (b.last > a.last) a.last = b.last;
    a.rx += b.rx; a.dup += b.dup; a.flood += b.flood; a.bytes += b.bytes; a.air_ms += b.air_ms; a.tx += b.tx; a.snr4_sum += b.snr4_sum;
    for (int i = 0; i < 16; i++) { a.by_type[i] += b.by_type[i]; a.air_by_type[i] += b.air_by_type[i]; }
    for (int i = 0; i < 17; i++) a.by_hops[i] += b.by_hops[i];
    for (int i = 0; i < 20; i++) a.snr_hist[i] += b.snr_hist[i];
    memset(&d.sf[from], 0, sizeof(SfStats));
    join(d.rep, from, to);
    for (Change& x : d.changes) join(x.before, from, to);
    for (Relay& x : d.relays) { move(x.packets, from, to); move(x.snr4_sum, from, to); move(x.air_ms, from, to); }
    for (Edge& x : d.edges) move(x.packets, from, to);
    for (Slot& x : d.slots) { move(x.rx, from, to); move(x.rx_air_ms, from, to); move(x.snr4_sum, from, to); }
    for (Hour& x : d.hours) move(x.rx, from, to);
    for (WeekHour& x : d.week) move(x.rx, from, to);
    for (NodeSplit& x : d.node_sf) join(x.sf, from, to);
    for (RelaySplit& x : d.relay_sf) join(x.sf, from, to);
    for (SlotSplit& x : d.slot_sf) { move(x.tx, from, to); move(x.tx_air_ms, from, to); }
    for (HourSplit& x : d.hour_sf) { move(x.rep, from, to); move(x.first, from, to); move(x.picked, from, to); }
    for (FateSplit& x : d.fate_sf) for (int i = 0; i < kDecisions; i++) { x.n[to][i] += x.n[from][i]; x.n[from][i] = 0; }
    for (int i = 0; i < kGains; i++) { d.gain.n[to][i] += d.gain.n[from][i]; d.gain.n[from][i] = 0; }
    for (SlotFail& x : d.slot_fail) for (int i = 0; i < kFailures; i++) { add(x.n[to][i], x.n[from][i]); x.n[from][i] = 0; }
    for (HourFail& x : d.hour_fail) for (int i = 0; i < kFailures; i++) { add(x.n[to][i], x.n[from][i]); x.n[from][i] = 0; }
    move(d.split.floods, from, to); move(d.split.crossed, from, to); join(d.split.before, from, to);
  }

  static void join(NodeSf* v, int from, int to) {
    NodeSf& a = v[to]; NodeSf b = v[from];
    if (!b.adverts) return;
    if (a.adverts) {
      NodeSf& late = b.last > a.last ? b : a; const NodeSf& other = b.last > a.last ? a : b;
      const bool heard = late.direct;
      if (other.first && other.first < late.first) late.first = other.first;
      if (!heard && other.direct) {
        late.snr4 = other.snr4; late.best_snr4 = other.best_snr4; late.rssi = other.rssi; late.last_direct = other.last_direct;
        late.spark_n = other.spark_n; memcpy(late.spark, other.spark, sizeof(late.spark));
      }
      if (heard && other.direct && other.best_snr4 > late.best_snr4) late.best_snr4 = other.best_snr4;
      late.adverts += other.adverts; late.direct += other.direct;
      if (&late == &b) a = b;
    } else a = b;
    memset(&v[from], 0, sizeof(NodeSf));
  }
  static void join(RelaySf* v, int from, int to) {
    RelaySf& a = v[to]; const RelaySf& b = v[from];
    if (!b.last) return;
    if (!a.last || b.best_snr4 > a.best_snr4) a.best_snr4 = b.best_snr4;
    if (b.last > a.last) a.last = b.last;
    for (int i = 0; i < kDays; i++) { add(a.n[i], b.n[i]); a.snr4_sum[i] += b.snr4_sum[i]; }
    memset(&v[from], 0, sizeof(RelaySf));
  }

  // The record per SF that belongs to n or r, NULL = there is none.
  const NodeSplit* splitOf(const Node& n) const {
    if (!kSplit || !n.used) return NULL;
    const NodeSplit& x = d.node_sf[&n - d.nodes];
    return memcmp(x.key, n.key, sizeof(x.key)) == 0 ? &x : NULL;
  }
  const RelaySplit* splitOf(const Relay& r) const {
    if (!kSplit || !r.hash_size) return NULL;
    const RelaySplit& x = d.relay_sf[&r - d.relays];
    return x.hash_size == r.hash_size && memcmp(x.hash, r.hash, r.hash_size) == 0 ? &x : NULL;
  }
  const FreqError* freqOf(const Node& n) const {
    if (!kSplit || !n.used) return NULL;
    const NodeFreq& x = d.node_freq[&n - d.nodes];
    return x.e.n && memcmp(x.key, n.key, sizeof(x.key)) == 0 ? &x.e : NULL;
  }
  const FreqError* freqOf(const Relay& r) const {
    if (!kSplit || !r.hash_size) return NULL;
    const RelayFreq& x = d.relay_freq[&r - d.relays];
    return x.e.n && x.hash_size == r.hash_size && memcmp(x.hash, r.hash, r.hash_size) == 0 ? &x.e : NULL;
  }
  template <typename T, int N> static T& failRecord(T (&a)[N], uint32_t id) {
    T& x = a[id % N];
    if (x.id != id) { memset(&x, 0, sizeof(x)); x.id = id; }
    return x;
  }
  SlotSplit& slotSplit(const Slot* s) {
    SlotSplit& x = d.slot_sf[s - d.slots];
    if (x.id != s->id) { memset(&x, 0, sizeof(x)); x.id = s->id; }
    return x;
  }
  HourSplit& hourSplit(const Hour& h) {
    HourSplit& x = d.hour_sf[&h - d.hours];
    if (x.id != h.id) { memset(&x, 0, sizeof(x)); x.id = h.id; }
    return x;
  }

  // An advert of n was counted; before = n without it, n.sf = the SF of the advert.
  void splitNode(uint32_t now, const Node& before, const Node& n, uint8_t hops) {
    const uint16_t bit = (uint16_t)(1u << (n.sf <= 12 ? n.sf : 0)), others = before.sf_mask & (uint16_t)~bit;
    const bool have = splitOf(n) != NULL;
    if (!others && !have) return;
    const int k = lane(n.sf);
    NodeSplit& x = d.node_sf[&n - d.nodes];
    if (!have) {
      memset(&x, 0, sizeof(x));
      memcpy(x.key, n.key, sizeof(x.key));
      if (before.sf_mask == others && !(others & (others - 1))) {     // so far on one other SF only: all of it belongs there
        uint8_t sf = 0;
        while (!(others >> sf & 1)) sf++;
        const int j = laneOf(sf);
        if (j >= 0) {
          NodeSf& v = x.sf[j];
          v.first = before.first_seen; v.last = before.last_seen; v.last_direct = before.last_direct;
          v.adverts = before.adverts; v.direct = before.direct; v.rssi = before.rssi; v.hops = before.hops;
          v.snr4 = before.snr4; v.best_snr4 = before.best_snr4; v.spark_n = before.spark_n; memcpy(v.spark, before.spark, sizeof(v.spark));
        }
      }
    }
    NodeSf& v = x.sf[k];
    if (!v.first) v.first = now;
    if (now) v.last = now;
    v.adverts++; v.hops = hops;
    if (hops) return;
    if (!v.direct++ || n.snr4 > v.best_snr4) v.best_snr4 = n.snr4;
    if (now) v.last_direct = now;
    v.snr4 = n.snr4; v.rssi = n.rssi;
    if (v.spark_n == kSpark) { memmove(v.spark, v.spark + 1, kSpark - 1); v.spark_n--; }
    v.spark[v.spark_n++] = n.snr4;
  }

  // Before a packet of r on lane k is counted: its record per SF, NULL = heard on one SF only.
  RelaySplit* splitRelay(const Relay& r, int k) {
    int j = -1, n = 0;
    for (int i = 0; i < kLanes; i++) if (i != k && r.packets[i]) { j = i; n++; }
    RelaySplit& x = d.relay_sf[&r - d.relays];
    if (splitOf(r)) return &x;
    if (!n) return NULL;
    memset(&x, 0, sizeof(x));
    memcpy(x.hash, r.hash, 3); x.hash_size = r.hash_size;
    if (n == 1 && !r.packets[k]) {
      RelaySf& v = x.sf[j];
      v.last = r.last; v.best_snr4 = r.best_snr4;
      for (int i = 0; i < kDays; i++) { v.n[i] = r.days[i].n; v.snr4_sum[i] = r.days[i].snr4_sum; }
    }
    return &x;
  }

  static void bump(uint16_t& v) { if (v != 0xFFFF) v++; }
  static void bump(uint8_t& v) { if (v != 0xFF) v++; }

  Slot* slot(uint32_t now) {
    uint32_t id = now / kSlotSecs;
    Slot& s = d.slots[id % kSlots];
    if (s.id != id) { memset(&s, 0, sizeof(s)); s.id = id; }
    return &s;
  }

  static int weekHour(uint32_t now) { return (int)((now / 3600 + 72) % 168); }   // 1970-01-01 was a Thursday

  Hour& hour(uint32_t now) {
    Hour& h = d.hours[(now / 3600) % kHours];
    if (h.id != now / 3600) {
      memset(&h, 0, sizeof(h)); h.id = now / 3600;
      d.week[weekHour(now)].n++;
    }
    return h;
  }

  void flow(uint32_t now, uint32_t hash, const Packet& p) {
    const int bytes = p.hops * p.hash_size;
    if (bytes > 64) return;
    Flow* f = NULL;
    for (int i = 0; i < kFlows && !f; i++) if (flows[i].id && flows[i].hash == hash) f = &flows[i];
    const bool own = p.tx && p.hops == 0;
    if (!f) {
      if (p.tx && !own) return;          // the packet we repeat has left the list
      f = &flows[flow_seq % kFlows];
      memset(f, 0, sizeof(*f));
      f->id = ++flow_seq; f->hash = hash; f->t = now; f->t0_ms = p.ms; f->own = own; f->first = copies.end();
      f->type = p.type & 15; f->hash_size = p.hash_size; f->len = p.len;
      if (!own) d.floods++;
    }
    if (f->hash_size != p.hash_size) return;
    const uint32_t ms = p.ms - f->t0_ms;

    if (p.tx) {
      if (f->n_rep == 4) return;
      Repeats& r = d.rep[lane(p.sf)];
      f->rep[f->n_rep++] = Flow::Rep{ms, p.sf, p.hops, 0};
      if (own) { r.own++; return; }
      if (f->lost) return;
      int before = 0; uint32_t heard = 0;
      Copy c;
      for (uint32_t pos = f->first; copies.next(pos, f->id, c);) if (c.sf == p.sf && !before++) heard = c.ms;
      r.total++; r.wait_ms += ms - heard;
      if (before <= 1) r.first++;
      if (now) {
        Hour& h = hour(now); bump(h.rep); if (before <= 1) bump(h.rep_first);
        if (kSplit) { HourSplit& x = hourSplit(h); const int k = lane(p.sf); bump(x.rep[k]); if (before <= 1) bump(x.first[k]); }
      }
      return;
    }

    for (int i = 0; i < f->n_rep; i++) {  // did this copy come through us?
      Flow::Rep& r = f->rep[i];
      const int at = r.hops - 1;          // where the path carries our hash
      if (r.picked || r.sf != p.sf) continue;
      // hops 0: we made the packet. An own packet that came back on another SF is repeated there like any other.
      if (r.hops == 0 ? p.hops == 0 : p.hops <= r.hops || memcmp(p.path + at * p.hash_size, self, p.hash_size) != 0) continue;
      r.picked = 1;
      if (r.hops == 0) { d.rep[lane(p.sf)].own_picked++; continue; }
      d.rep[lane(p.sf)].picked++;
      if (now) { Hour& h = hour(now); bump(h.rep_picked); if (kSplit) bump(hourSplit(h).picked[lane(p.sf)]); }
    }
    const uint16_t bit = p.sf >= 1 && p.sf <= 12 ? (uint16_t)(1u << p.sf) : 0;
    if (!f->own && !f->crossed && bit && (f->sf_mask & ~bit)) crossing(now, *f, p);
    if (kSplit && !f->own && bit && !(f->sf_mask & bit)) {     // new on this SF
      const uint16_t m = f->sf_mask;
      const int k = lane(p.sf);
      d.split.floods[k]++;
      if (m) d.split.crossed[k]++;
      if (m && !(m & (m - 1))) {          // the SF it was on alone until now counts too
        uint8_t sf = 0;
        while (!(m >> sf & 1)) sf++;
        const int j = laneOf(sf);
        if (j >= 0) d.split.crossed[j]++;
      }
    }
    f->sf_mask |= bit;
    if (f->copies != 0xFFFF) f->copies++;
    if (f->n < kCopies && !f->lost) {
      f->n++;
      copies.add(f->id, Copy{ms, p.path, p.snr4, p.sf, p.hops}, (uint8_t)bytes, [this](uint16_t id) {
        for (Flow& x : flows) if (x.id && (uint16_t)x.id == id) x.lost = 1;
      });
    }
  }

  // Compares the path with that of the copy heard on another SF that shares the longest start.
  void crossing(uint32_t now, Flow& f, const Packet& p) {
    const uint8_t hs = p.hash_size;
    Copy found, c;
    const Copy* other = NULL;
    int same = -1;
    for (uint32_t pos = f.first; copies.next(pos, f.id, c);) {
      if (!c.sf || c.sf == p.sf) continue;
      int k = 0;
      while (k < c.hops && k < p.hops && memcmp(c.path + k * hs, p.path + k * hs, hs) == 0) k++;
      if (k > same) { same = k; found = c; other = &found; }
    }
    if (!other) return;
    f.crossed = 1; d.crossed++;
    if (same == p.hops && same == other->hops) {         // the same last station on both SFs
      if (same) suspect(now, 1, p.path + (same - 1) * hs, hs, other->sf, p.sf, kPoints);
      else suspect(now, 2, NULL, 0, other->sf, p.sf, kPoints);
      return;
    }
    // Somebody behind the common start changed the SF. Relays we hear ourselves are
    // known to send on one SF; that narrows it down.
    const bool shorter = p.hops == same;                 // then the change is on the other path
    const uint8_t* path = shorter ? other->path : p.path;
    const int n = shorter ? other->hops : p.hops;
    const uint8_t to = shorter ? other->sf : p.sf, from = shorter ? p.sf : other->sf;
    int a = same;
    if (a > 0 && !sendsOn(path + (a - 1) * hs, hs)) a--; // the last common one may send on both
    int b = a;
    for (; b < n - 1; b++) {
      const uint8_t sf = sendsOn(path + b * hs, hs);
      if (sf == to) break;
      if (sf == from) a = b + 1;
    }
    if (hs == 1 || b - a >= 8) { suspect(now, 0, NULL, 0, from, to, kPoints); return; }
    for (int i = a; i <= b; i++) suspect(now, 1, path + i * hs, hs, from, to, kPoints / (uint32_t)(b - a + 1));
  }

  // The SF a relay was (nearly) always heard on by this node, 0 = never heard or on several.
  uint8_t sendsOn(const uint8_t* hash, uint8_t hs) const {
    uint32_t n[kLanes] = {0}, all = 0;
    for (int i = 0; i < kMaxRelays; i++) {
      const Relay& r = d.relays[i];
      if (r.hash_size < 2 || memcmp(r.hash, hash, r.hash_size < hs ? r.hash_size : hs) != 0) continue;
      for (int k = 0; k < kLanes; k++) if (d.lane_sf[k]) { n[k] += r.packets[k]; all += r.packets[k]; }
    }
    for (int k = 0; all && k < kLanes; k++) if (n[k] * 10 >= all * 9) return d.lane_sf[k];
    return 0;
  }

  void suspect(uint32_t now, uint8_t kind, const uint8_t* relay, uint8_t hs, uint8_t from, uint8_t to, uint32_t points) {
    Cross* v = &d.cross[0];
    for (int i = 0; i < kMaxCross; i++) {
      Cross& c = d.cross[i];
      if (c.count && c.kind == kind && c.sf_a == from && c.sf_b == to && c.hash_size == hs
          && (!hs || memcmp(c.hash, relay, hs) == 0)) { c.count++; c.points += points; c.last = now; return; }
      if (v->count && (!c.count || c.points < v->points || (c.points == v->points && c.last < v->last))) v = &c;
    }
    memset(v, 0, sizeof(*v));
    v->kind = kind; v->sf_a = from; v->sf_b = to; v->count = 1; v->points = points; v->last = now;
    v->hash_size = hs;
    if (hs) memcpy(v->hash, relay, hs);
  }

  // The node's entry, a free one, or the one not heard for the longest time.
  Node& node(const uint8_t* key) {
    Node* victim = &d.nodes[0];
    for (int i = 0; i < kMaxNodes; i++) {
      Node& n = d.nodes[i];
      if (n.used && memcmp(n.key, key, sizeof(n.key)) == 0) return n;
      if (victim->used && (!n.used || n.last_seen < victim->last_seen)) victim = &n;
    }
    victim->used = 0;
    return *victim;
  }

  void recordPath(uint32_t now, const Packet& p, Event& e, int sf) {
    const uint8_t hs = p.hash_size;
    int keep = kEventPath / hs;
    if (keep > p.hops) keep = p.hops;
    e.path_n = (uint8_t)keep;
    memcpy(e.path, p.path + (p.hops - keep) * hs, (size_t)keep * hs);

    const uint8_t* last = p.path + (p.hops - 1) * hs;
    Relay* r = &d.relays[0];
    for (int i = 0; i < kMaxRelays; i++) {
      Relay& c = d.relays[i];
      if (c.hash_size == hs && memcmp(c.hash, last, hs) == 0) { r = &c; break; }
      if (r->hash_size && (!c.hash_size || c.last < r->last)) r = &c;
    }
    if (r->hash_size != hs || memcmp(r->hash, last, hs) != 0) {
      memset(r, 0, sizeof(*r));
      memcpy(r->hash, last, hs); r->hash_size = hs; r->best_snr4 = INT8_MIN;
    }
    if (kSplit && p.freq_hz != kNoFreq) {
      RelayFreq& q = d.relay_freq[r - d.relays];
      if (q.hash_size != hs || memcmp(q.hash, last, hs) != 0) { memset(&q, 0, sizeof(q)); memcpy(q.hash, last, hs); q.hash_size = hs; }
      q.e.add(p.freq_hz);
    }
    RelaySplit* x = kSplit ? splitRelay(*r, sf) : NULL;
    r->packets[sf]++; r->last = now; r->snr4_sum[sf] += p.snr4; r->air_ms[sf] += p.air_ms;
    if (now) {
      Relay::Day& a = r->days[now / 86400 % kDays];
      if (a.id != (uint16_t)(now / 86400)) {
        memset(&a, 0, sizeof(a)); a.id = (uint16_t)(now / 86400);
        if (x) for (RelaySf& v : x->sf) { v.n[now / 86400 % kDays] = 0; v.snr4_sum[now / 86400 % kDays] = 0; }
      }
      if (a.n != 0xFFFF) {
        a.n++; a.snr4_sum += p.snr4;
        if (x) { x->sf[sf].n[now / 86400 % kDays]++; x->sf[sf].snr4_sum[now / 86400 % kDays] += p.snr4; }
      }
      if (x) {
        RelaySf& v = x->sf[sf];
        if (!v.last || p.snr4 > v.best_snr4) v.best_snr4 = p.snr4;
        v.last = now;
      }
    }
    if (p.snr4 > r->best_snr4) r->best_snr4 = p.snr4;

    if (p.hops >= 2) edge(now, last - hs, last, hs, sf);
  }

  void edge(uint32_t now, const uint8_t* a, const uint8_t* b, uint8_t hs, int sf) {
    Edge* v = &d.edges[0];
    for (int i = 0; i < kMaxEdges; i++) {
      Edge& c = d.edges[i];
      if (c.hash_size == hs && memcmp(c.a, a, hs) == 0 && memcmp(c.b, b, hs) == 0) { c.packets[sf]++; c.last = now; return; }
      if (v->hash_size && (!c.hash_size || c.last < v->last)) v = &c;
    }
    memset(v, 0, sizeof(*v));
    memcpy(v->a, a, hs); memcpy(v->b, b, hs);
    v->hash_size = hs; v->packets[sf] = 1; v->last = now;
  }
};

// A reply in portions of any size, without ever holding all of it.
class JsonReader {
  Cursor _c;
  char _item[kItem];
  size_t _len, _pos;
  bool _done, _ok;
public:
  JsonReader(Part part, uint32_t now, uint32_t since) : _c(Collector::begin(part, now, since)), _len(0), _pos(0), _done(false), _ok(true) {}
  bool ok() const { return _ok; }                 // false: a piece did not fit, the reply is cut off

  // Fills out with up to max bytes; 0 = finished. Lock is held for one piece at a time.
  template <typename Lock> size_t read(const Collector& c, char* out, size_t max) {
    size_t n = 0;
    while (n < max) {
      if (_pos < _len) {     // rest of a piece that did not fit
        size_t part = _len - _pos < max - n ? _len - _pos : max - n;
        memcpy(out + n, _item + _pos, part);
        _pos += part; n += part;
        continue;
      }
      if (_done) break;
      const bool direct = max - n >= kItem;
      Writer w(direct ? out + n : _item, kItem);
      { Lock lock; _done = !c.json(_c, w); }
      if (!w.ok()) { _ok = false; _done = true; break; }
      if (direct) n += w.size(); else { _pos = 0; _len = w.size(); }
    }
    return n;
  }
};

// ---- saved file ----
// header; per section: SectionHead, then for each record in use its index (uint16)
// and the record, kNoMore; kNoMore section; checksum of everything before it.
// Tables may get another size later. A changed record gets another size or section number.
struct FileHeader { uint32_t magic, version, number; };
struct SectionHead { uint16_t id, size; };
static const uint16_t kNoMore = 0xFFFF;

// Hands the file out in portions of whole records, so that saving neither needs a
// second copy of the collection nor stops the node.
class FileWriter {
  uint32_t _number, _sum, _folds;
  int _section, _i;          // place in the file: 0 = header, kSections + 1 = checksum
  bool _open;
public:
  static const size_t kMinRoom = 512;             // fits any single step
  FileWriter(const Collector& c, uint32_t number) : _number(number), _sum(fnv(NULL, 0)), _folds(c.folds), _section(0), _i(0), _open(false) {}
  // The lanes were rearranged while saving: records before and after do not match.
  bool stale(const Collector& c) const { return c.folds != _folds; }

  size_t read(Collector& c, uint8_t* out, size_t max) {
    size_t n = 0;
    auto put = [&](const void* p, size_t len) { memcpy(out + n, p, len); n += len; };
    if (_section == 0) {
      FileHeader h = {kMagic, kVersion, _number};
      put(&h, sizeof(h)); _section = 1;
    }
    while (_section <= Collector::kSections) {
      const int id = Collector::sectionAt(_section);
      const Collector::Section s = c.section(id);
      if (max - n < s.size + 2 * sizeof(SectionHead)) break;
      if (!_open) { SectionHead h = {(uint16_t)id, s.size}; put(&h, sizeof(h)); _open = true; }
      while (_i < s.count && !c.inUse(id, _i)) _i++;
      if (_i < s.count) {
        const uint16_t index = (uint16_t)_i;
        put(&index, 2); put((const uint8_t*)s.at + _i++ * s.size, s.size);
      } else {
        put(&kNoMore, 2);
        _section++; _i = 0; _open = false;
      }
    }
    if (_section == Collector::kSections + 1 && max - n >= 6) {
      put(&kNoMore, 2);
      _sum = fnv(out, n, _sum);
      put(&_sum, 4);
      _section++;
      return n;
    }
    _sum = fnv(out, n, _sum);
    return n;                // 0 = finished
  }
};
static_assert(sizeof(SfStats) + 2 * sizeof(SectionHead) <= FileWriter::kMinRoom, "kMinRoom");
static_assert(sizeof(RelaySplit) + 2 * sizeof(SectionHead) <= FileWriter::kMinRoom && sizeof(NodeSplit) + 2 * sizeof(SectionHead) <= FileWriter::kMinRoom, "kMinRoom");

// Reads a file through R: bool read(void* to, size_t n). With into == NULL it only
// checks the file; load it only after that, from the start again.
template <typename R> bool readFile(R& in, uint32_t* number, Collector* into) {
  uint32_t sum = fnv(NULL, 0), saved;
  uint8_t rec[FileWriter::kMinRoom];
  auto get = [&](void* to, size_t n) { if (!in.read(to, n)) return false; sum = fnv((const uint8_t*)to, n, sum); return true; };
  FileHeader h;
  if (!get(&h, sizeof(h)) || h.magic != kMagic || h.version != kVersion) return false;
  for (;;) {
    SectionHead s = {kNoMore, 0};
    if (!get(&s.id, 2)) return false;
    if (s.id == kNoMore) break;
    if (!get(&s.size, 2) || s.size > sizeof(rec)) return false;
    for (;;) {
      uint16_t i;
      if (!get(&i, 2)) return false;
      if (i == kNoMore) break;
      if (!get(rec, s.size)) return false;
      if (!into) continue;
      const Collector::Section t = into->section(s.id);
      if (t.size == s.size && i < t.count) memcpy((uint8_t*)t.at + i * s.size, rec, s.size);
    }
  }
  const uint32_t mine = sum;
  if (!in.read(&saved, 4) || saved != mine) return false;
  *number = h.number;
  return true;
}

}  // namespace NodeStatistics
