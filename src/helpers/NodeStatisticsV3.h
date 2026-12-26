#pragma once

// Reads statistics saved by the first version of this feature (file version 3, late
// December 2026) into the present layout. Only the Wio-LR2021 Dev Kit ever wrote it:
// once those nodes run a newer build, this file and its use in StatisticsService.cpp
// can go.

#include "NodeStatistics.h"

namespace NodeStatisticsV3 {

static const uint32_t kVersion = 3;
static const int kSfs = 9;                        // SF5..SF12, unknown

struct Node { uint8_t key[8]; char name[32]; int32_t lat, lon; uint32_t first_seen, last_seen, last_direct, adverts, direct;
  uint8_t used, type, has_loc, hops, min_hops, sf; uint16_t sf_mask; int8_t snr4, best_snr4; int16_t rssi; uint8_t spark_n;
  int32_t clock_off; uint8_t has_clock; int8_t spark[12]; };
struct Relay { uint8_t hash[3], hash_size; uint32_t last, packets[kSfs]; int32_t snr4_sum[kSfs]; uint32_t air_ms[kSfs];
  struct Day { uint16_t id, n; int32_t snr4_sum; } days[7]; int8_t best_snr4; };
struct Edge { uint8_t a[3], b[3], hash_size; uint32_t last, packets[kSfs]; };
struct Slot { uint32_t id; uint16_t rx[kSfs]; uint32_t rx_air_ms[kSfs]; int32_t snr4_sum[kSfs]; uint16_t tx, dup, flood;
  uint32_t tx_air_ms; int16_t noise; uint16_t batt_mv, heap_kb; };
struct Hour { uint32_t id; uint16_t rx[kSfs], rep, rep_first, rep_picked; };
struct WeekHour { uint32_t n, rx[kSfs]; };
struct Data {
  uint32_t since, tx, tx_fail, bytes_tx, busiest_hour, busiest_hour_rx;
  NodeStatistics::SfStats sf[kSfs];
  Node nodes[300]; Relay relays[128]; Edge edges[384]; Slot slots[288]; Hour hours[168]; WeekHour week[168];
  NodeStatistics::Repeats rep[kSfs];
  uint32_t floods, crossed;
  NodeStatistics::Cross cross[96];
};
struct FileHeader { uint32_t magic, version, size, number, checksum; };
static_assert(sizeof(Data) == 122112 && sizeof(Node) == 104 && sizeof(Slot) == 116, "layout of version 3");

inline bool valid(const FileHeader& h) { return h.magic == NodeStatistics::kMagic && h.version == kVersion && h.size == sizeof(Data); }
inline bool valid(const FileHeader& h, const Data& d) { return valid(h) && NodeStatistics::fnv((const uint8_t*)&d, sizeof(d)) == h.checksum; }

// c is freshly cleared.
inline void convert(const Data& o, NodeStatistics::Collector& c) {
  using namespace NodeStatistics;
  auto& d = c.d;
  d.since = o.since; d.tx = o.tx; d.tx_fail = o.tx_fail; d.bytes_tx = o.bytes_tx;
  d.busiest_hour = o.busiest_hour; d.busiest_hour_rx = o.busiest_hour_rx; d.floods = o.floods; d.crossed = o.crossed;
  int from[kLanes], n = 0;                        // old SF index counted in each lane
  for (int k = 0; k < kSfs && n < kLanes; k++) {
    if (!o.sf[k].rx && !o.sf[k].tx) continue;
    d.lane_sf[n] = (uint8_t)(k < 8 ? k + 5 : 0);
    d.sf[n] = o.sf[k]; d.rep[n] = o.rep[k];
    from[n++] = k;
  }
#define LANES(to, field) for (int k = 0; k < n; k++) to.field[k] = a.field[from[k]]
  for (int i = 0; i < 300 && i < kMaxNodes; i++) {
    const Node& a = o.nodes[i]; NodeStatistics::Node& b = d.nodes[i];
    memcpy(b.key, a.key, sizeof(b.key)); memcpy(b.name, a.name, sizeof(b.name)); memcpy(b.spark, a.spark, sizeof(b.spark));
    b.lat = a.lat; b.lon = a.lon; b.first_seen = a.first_seen; b.last_seen = a.last_seen; b.last_direct = a.last_direct;
    b.adverts = a.adverts; b.direct = a.direct; b.clock_off = a.clock_off; b.sf_mask = a.sf_mask; b.rssi = a.rssi;
    b.used = a.used != 0; b.has_loc = a.has_loc != 0; b.has_clock = a.has_clock != 0; b.type = a.type & 15;
    b.hops = a.hops; b.min_hops = a.min_hops; b.sf = a.sf; b.snr4 = a.snr4; b.best_snr4 = a.best_snr4; b.spark_n = a.spark_n;
  }
  for (int i = 0; i < 128 && i < kMaxRelays; i++) {
    const Relay& a = o.relays[i]; NodeStatistics::Relay& b = d.relays[i];
    memcpy(b.hash, a.hash, 3); b.hash_size = a.hash_size; b.last = a.last; b.best_snr4 = a.best_snr4;
    LANES(b, packets); LANES(b, snr4_sum); LANES(b, air_ms);
    for (int k = 0; k < 7; k++) { b.days[k].id = a.days[k].id; b.days[k].n = a.days[k].n; b.days[k].snr4_sum = a.days[k].snr4_sum; }
  }
  for (int i = 0; i < 384 && i < kMaxEdges; i++) {
    const Edge& a = o.edges[i]; NodeStatistics::Edge& b = d.edges[i];
    memcpy(b.a, a.a, 3); memcpy(b.b, a.b, 3); b.hash_size = a.hash_size; b.last = a.last;
    LANES(b, packets);
  }
  for (int i = 0; i < 288; i++) {
    const Slot& a = o.slots[i]; NodeStatistics::Slot& b = d.slots[i];
    b.id = a.id; b.tx = a.tx; b.dup = a.dup; b.flood = a.flood; b.tx_air_ms = a.tx_air_ms;
    b.noise = a.noise; b.batt_mv = a.batt_mv; b.heap_kb = a.heap_kb;
    LANES(b, rx); LANES(b, rx_air_ms); LANES(b, snr4_sum);
  }
  for (int i = 0; i < 168; i++) {
    { const Hour& a = o.hours[i]; NodeStatistics::Hour& b = d.hours[i];
      b.id = a.id; b.rep = a.rep; b.rep_first = a.rep_first; b.rep_picked = a.rep_picked; LANES(b, rx); }
    { const WeekHour& a = o.week[i]; NodeStatistics::WeekHour& b = d.week[i]; b.n = a.n; LANES(b, rx); }
  }
#undef LANES
  for (int i = 0; i < 96 && i < kMaxCross; i++) d.cross[i] = o.cross[i];
}

}  // namespace NodeStatisticsV3
