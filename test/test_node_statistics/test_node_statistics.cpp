#include <gtest/gtest.h>
#include <ArduinoJson.h>
#include <memory>
#include <string>
#include <vector>

#include "helpers/BattWindow.h"
#include "helpers/NodeStatistics.h"

using namespace NodeStatistics;
static const uint32_t T = 1798761600;   // 2027-01-01 00:00 UTC

struct NoLock {};

struct Fixture : ::testing::Test {
  std::unique_ptr<Collector> c{new Collector};
  uint32_t ms = 0;
  void SetUp() override { c->clear(); c->self[0] = 0xEE; c->self[1] = 0xE1; }
  void rx(uint32_t t, std::vector<uint8_t> payload, std::vector<uint8_t> path = {}, int snr4 = 20,
          uint8_t type = 5, bool flood = true, uint8_t sf = 8, uint8_t hs = 1) {
    Packet p{false, type, flood, hs, (uint8_t)(path.size() / hs), path.data(), payload.data(),
             (uint16_t)payload.size(), 40, (int8_t)snr4, -90, sf, ms, 100};
    c->onPacket(t, p);
  }
  void tx(uint32_t t, std::vector<uint8_t> payload, std::vector<uint8_t> path = {}, uint8_t sf = 8, uint8_t type = 5) {
    Packet p{true, type, true, 1, (uint8_t)path.size(), path.data(), payload.data(), (uint16_t)payload.size(), 40, 0, 0, sf, ms, 90};
    c->onPacket(t, p);
  }
  void advert(uint32_t t, uint8_t id, uint8_t hops, const char* name, uint8_t type = 2, bool loc = true, bool shared = false) {
    uint8_t key[32] = {id, 1, 2, 3, 4, 5, 6, 7};
    std::vector<uint8_t> payload{id, (uint8_t)t, (uint8_t)(t >> 8)};
    rx(t, payload, std::vector<uint8_t>(hops, 0xAA), 12, 4);
    c->onAdvert(t, key, type, name, loc, 47260000, 11390000, hops, shared, payload.data(), payload.size());
  }
  // An advert of node id, received on sf.
  void onSf(uint32_t t, uint8_t id, uint8_t sf, uint8_t hops, int snr4) {
    uint8_t key[32] = {id, 1, 2, 3, 4, 5, 6, 7};
    std::vector<uint8_t> payload{id, (uint8_t)t, (uint8_t)(t >> 8)};
    rx(t, payload, std::vector<uint8_t>(hops, 0xAA), snr4, 4, true, sf);
    c->onAdvert(t, key, 2, "n", false, 0, 0, hops, false, payload.data(), payload.size(), sf);
  }
  // chunk: how much the web server has room for at a time.
  std::string text(Part part, uint32_t now = T, uint32_t since = 0, size_t chunk = 1000) {
    JsonReader r(part, now, since);
    std::vector<char> b(chunk); std::string all;
    while (size_t n = r.read<NoLock>(*c, b.data(), chunk)) all.append(b.data(), n);
    EXPECT_TRUE(r.ok());
    return all;
  }
  JsonDocument json(Part part, uint32_t now = T, uint32_t since = 0) {
    JsonDocument doc;
    EXPECT_EQ(DeserializationError::Ok, deserializeJson(doc, text(part, now, since)).code());
    return doc;
  }
};

struct Memory {
  std::string s; size_t at = 0;
  bool read(void* to, size_t n) { if (at + n > s.size()) return false; memcpy(to, s.data() + at, n); at += n; return true; }
};

TEST_F(Fixture, CountsPacketsDuplicatesAndPaths) {
  rx(T, {1, 2, 3}, {0x99, 0x10, 0x20});     // only the last leg 10 > 20 is kept
  rx(T + 1, {1, 2, 3}, {0x10, 0x30}, -40, 5, true, 9);   // same packet over another relay
  rx(T + 2, {9}, {0x77}, 8, 2, false);                   // direct: its path is still to come
  auto j = json(LIVE, T + 2);
  ASSERT_EQ(2u, j["sfs"].size());          // each SF on its own; "all" is their sum
  auto a = j["sfs"][0], b = j["sfs"][1];
  EXPECT_EQ(8, a["sf"]); EXPECT_EQ(2, a["rx"]); EXPECT_EQ(0, a["dup"]); EXPECT_EQ(1, a["flood"]);
  EXPECT_EQ(9, b["sf"]); EXPECT_EQ(1, b["rx"]); EXPECT_EQ(1, b["dup"]); EXPECT_EQ(100, b["air"]);
  EXPECT_EQ(1, a["types"][5]); EXPECT_EQ(1, a["types"][2]); EXPECT_EQ(1, b["types"][5]);
  EXPECT_EQ(1, a["hops"][3]); EXPECT_EQ(1, b["hops"][2]);
  EXPECT_FLOAT_EQ(-10, b["weak"]); EXPECT_FLOAT_EQ(3.5, a["snr"]);
  EXPECT_EQ(3u, j["events"].size());
  EXPECT_STREQ("1030", j["events"][1][13]);
  EXPECT_STREQ("", j["events"][2][13]);
  EXPECT_EQ(1u, json(LIVE, T, 2)["events"].size());     // only what is new
  EXPECT_EQ(3u, json(LIVE, T, 999)["events"].size());   // node restarted: start over
  auto n = json(NODES);
  ASSERT_EQ(2u, n["relays"].size()); ASSERT_EQ(2u, n["edges"].size());
  EXPECT_EQ(8, n["relays"][0][1][0][0]); EXPECT_EQ(9, n["relays"][1][1][0][0]);
  EXPECT_FLOAT_EQ(-10, n["relays"][1][1][0][2]); EXPECT_EQ(9, n["edges"][1][2][0][0]);
}

TEST_F(Fixture, NodeRemembersEverySfItWasHeardOn) {
  for (uint8_t sf : {8, 10}) {
    uint8_t key[32] = {5}, pl[1] = {sf};
    rx(T, {sf}, {}, 4, 4, true, sf);
    c->onAdvert(T, key, 1, "n", false, 0, 0, 0, false, pl, 1);
  }
  EXPECT_EQ((1 << 8) | (1 << 10), json(NODES)["nodes"][0]["sm"].as<int>());
}

TEST_F(Fixture, RecognisesOwnPacketsRepeatedByOthers) {
  uint8_t pl[] = {7, 7};
  Packet own{true, 4, true, 1, 0, nullptr, pl, 2, 40, 0, 0, 7, 0, 0};
  c->onPacket(T, own);
  rx(T + 1, {7, 7}, {0x10}, 4, 4);
  rx(T + 2, {7, 7}, {0x10, 0x20}, 4, 4);
  auto j = json(LIVE);
  EXPECT_EQ(2, j["events"][1][10]); EXPECT_EQ(2, j["events"][2][10]);
}

TEST_F(Fixture, UnknownSfIsCountedToo) {
  rx(T, {1}, {}, 4, 5, true, 0);
  EXPECT_EQ(0, json(LIVE)["sfs"][0]["sf"].as<int>());
  EXPECT_EQ(1, json(LIVE)["sfs"][0]["rx"].as<int>());
}

TEST(Airtime, MatchesTheLoRaFormula) {
  // Semtech's calculator: SF7, 125 kHz, CR 4/5, preamble 8, 10 bytes = 41.2 ms
  EXPECT_EQ(41u, airtimeMs(7, 125, 5, 8, 10));
  // SF12, 125 kHz (low data rate optimisation), 10 bytes = 991.2 ms
  EXPECT_EQ(991u, airtimeMs(12, 125, 5, 8, 10));
  EXPECT_EQ(0u, airtimeMs(0, 125, 5, 8, 10));
}

TEST_F(Fixture, NodesKeepSignalOnlyFromDirectAdverts) {
  advert(T, 0x42, 0, "A \"quoted\"\\\n name");
  advert(T + 60, 0x42, 3, "A2", 2, false);
  advert(T + 70, 0x43, 0, "Shared", 1, true, true);
  auto doc = json(NODES); auto n = doc["nodes"];
  ASSERT_EQ(2u, n.size());
  EXPECT_STREQ("A2", n[0]["n"]);
  EXPECT_EQ(2, n[0]["c"]); EXPECT_EQ(1, n[0]["d"]); EXPECT_EQ(0, n[0]["mh"]); EXPECT_EQ(3, n[0]["h"]);
  EXPECT_FLOAT_EQ(3, n[0]["snr"]); EXPECT_FLOAT_EQ(47.26, n[0]["lat"]);
  EXPECT_TRUE(n[1]["d"].isNull()); EXPECT_TRUE(n[1]["mh"].isNull());
  EXPECT_STREQ("42010203", json(LIVE)["events"][0][11].as<std::string>().c_str());
}

TEST_F(Fixture, EscapesNames) {
  advert(T, 1, 0, "a\"b\\c\n\x01");
  EXPECT_STREQ("a\"b\\c\n\x01", json(NODES)["nodes"][0]["n"].as<std::string>().c_str());
}

TEST_F(Fixture, FullTableReplacesTheLongestUnheard) {
  for (int i = 0; i < kMaxNodes + 1; i++) {
    uint8_t key[32] = {(uint8_t)i, (uint8_t)(i >> 8), 1};
    c->onAdvert(T + i, key, 2, "n", false, 0, 0, 1, false, key, 3);
  }
  auto doc = json(NODES); auto n = doc["nodes"];
  ASSERT_EQ((size_t)kMaxNodes, n.size());
  for (JsonObject o : n.as<JsonArray>()) EXPECT_STRNE("0000010000000000", o["k"]);
}

TEST_F(Fixture, WithoutAClockNothingEntersTheTimeCharts) {
  advert(1000, 1, 0, "early");
  auto h = json(HISTORY, 1000);
  EXPECT_EQ(0u, h["slots"].size());
  EXPECT_EQ(0, json(NODES)["nodes"][0]["l"]);
  advert(T, 1, 0, "early");
  EXPECT_EQ(T, json(NODES)["nodes"][0]["f"].as<uint32_t>());
}

TEST_F(Fixture, HistoryRollsOver) {
  rx(T, {1}); rx(T + 299, {2}, {}, 20, 5, true, 9); rx(T + 300, {3});
  c->onSample(T, Sample{-110, 4100, 200, 500});
  auto h = json(HISTORY, T + 300);
  ASSERT_EQ(2u, h["slots"].size());
  auto s0 = h["slots"][0];
  ASSERT_EQ(2u, s0[8].size());
  EXPECT_EQ(9, s0[8][1][0]); EXPECT_EQ(1, s0[8][1][1]); EXPECT_EQ(100, s0[8][1][2]); EXPECT_FLOAT_EQ(5, s0[8][1][3]);
  EXPECT_EQ(500, s0[4]); EXPECT_EQ(-110, s0[5]);
  EXPECT_TRUE(h["slots"][1][5].isNull());
  EXPECT_EQ(2, h["hours"][0][1][0][1]); EXPECT_EQ(1, h["hours"][0][1][1][1]);
  uint32_t later = T + 86400;
  rx(later, {4});
  auto j2 = json(HISTORY, later);
  ASSERT_EQ(2u, j2["slots"].size());      // T has left the window, T + 300 and the new one remain
  EXPECT_EQ(1, j2["slots"][1][8][0][1]);
}

TEST_F(Fixture, WorstCaseFits) {
  for (int i = 0; i < kMaxNodes; i++) {
    uint8_t key[32] = {(uint8_t)i, (uint8_t)(i >> 8), 1};
    c->onAdvert(T, key, 2, "\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01",
                true, -47260000, -111390000, 1, false, key, 3);
    for (int k = 0; k < kSpark; k++) c->d.nodes[i].spark[k] = -100;
    c->d.nodes[i].spark_n = kSpark; c->d.nodes[i].direct = c->d.nodes[i].adverts = 0xFFFFFFFF;
  }
  // Every counter at its widest, in every lane: no piece may exceed kItem.
  for (int i = 0; i < kLanes; i++) c->d.lane_sf[i] = (uint8_t)(12 - i);
  const uint32_t M = 0xFFFFFFFF;
  for (auto& f : c->d.sf) {
    f.rx = f.dup = f.flood = f.bytes = f.air_ms = f.last = f.weakest_at = f.strongest_at = f.max_hops = f.max_hops_at = M;
    f.tx = M; for (auto& v : f.air_by_type) v = M;
    for (auto& v : f.by_type) v = M;
    for (auto& v : f.by_hops) v = M;
    for (auto& v : f.snr_hist) v = M;
  }
  for (auto& r : c->d.relays) { r.hash_size = 3; r.last = M; for (auto& v : r.packets) v = M; for (auto& v : r.air_ms) v = M;
    for (auto& a : r.days) { a.id = a.n = 0xFFFF; a.snr4_sum = -80 * 65535; } }
  for (auto& x : c->d.rep) x.total = x.first = x.picked = x.wait_ms = x.own = x.own_picked = M;
  for (auto& x : c->d.changes) { x.t = M; x.what = 6; x.was = x.is = INT16_MIN; for (auto& r : x.before) r.total = r.first = r.picked = r.wait_ms = M; }
  for (auto& x : c->d.cross) { x.kind = 1; x.hash_size = 3; x.sf_a = x.sf_b = 12; x.count = x.last = x.points = M; }
  for (auto& x : c->d.week) { x.n = M; for (auto& v : x.rx) v = M; }
  for (auto& n : c->d.nodes) { n.has_clock = 1; n.clock_off = INT32_MIN; }
  for (auto& e : c->d.edges) { e.hash_size = 3; e.last = M; for (auto& v : e.packets) v = M; }
  for (int i = 0; i < kSlots; i++) {
    Slot& s = c->d.slots[(T / kSlotSecs - i) % kSlots];
    s.id = T / kSlotSecs - i; s.tx = s.dup = s.flood = s.batt_mv = s.heap_kb = 0xFFFF; s.tx_air_ms = M; s.noise = -120;
    for (int k = 0; k < kLanes; k++) { s.rx[k] = 0xFFFF; s.rx_air_ms[k] = 999999; s.snr4_sum[k] = -80 * 65535; }
  }
  for (int i = 0; i < kHours; i++) {
    Hour& h = c->d.hours[(T / 3600 - i) % kHours];
    h.id = T / 3600 - i; h.rep = h.rep_first = h.rep_picked = 0xFFFF; for (auto& v : h.rx) v = 0xFFFF;
  }
  if (kSplit) {
  for (int i = 0; i < kMaxNodes; i++) {
    NodeSplit& x = c->d.node_sf[i]; memcpy(x.key, c->d.nodes[i].key, 8);
    for (auto& v : x.sf) { v.first = v.last = v.last_direct = v.adverts = v.direct = M; v.rssi = -120; v.hops = 64; v.snr4 = v.best_snr4 = -79; v.spark_n = kSpark; for (auto& q : v.spark) q = -100; }
  }
  for (int i = 0; i < kMaxRelays; i++) {
    RelaySplit& x = c->d.relay_sf[i]; memcpy(x.hash, c->d.relays[i].hash, 3); x.hash_size = 3;
    for (auto& v : x.sf) { v.last = M; v.best_snr4 = -79; for (int k = 0; k < kDays; k++) { v.n[k] = 0xFFFF; v.snr4_sum[k] = -80 * 65535; } }
  }
  for (int i = 0; i < kMaxNodes; i++) { NodeFreq& x = c->d.node_freq[i]; memcpy(x.key, c->d.nodes[i].key, 8); x.e = FreqError{-1600000, M}; }
  for (int i = 0; i < kMaxRelays; i++) { RelayFreq& x = c->d.relay_freq[i]; memcpy(x.hash, c->d.relays[i].hash, 3); x.hash_size = 3; x.e = FreqError{-1600000, M}; }
  for (auto& a : c->d.gain.n) for (auto& v : a) v = M;
  for (int i = 0; i < kSlots; i++) { SlotSplit& x = c->d.slot_sf[i]; x.id = c->d.slots[i].id; for (int k = 0; k < kLanes; k++) { x.tx[k] = 0xFFFF; x.tx_air_ms[k] = 999999; } }
  for (int i = 0; i < kHours; i++) { HourSplit& x = c->d.hour_sf[i]; x.id = c->d.hours[i].id; for (int k = 0; k < kLanes; k++) x.rep[k] = x.first[k] = x.picked[k] = 0xFFFF; }
  for (int i = 0; i < kDays; i++) { FateSplit& x = c->d.fate_sf[i]; x.id = T / 86400 - i; for (auto& a : x.n) for (auto& v : a) v = M; }
  }
  for (int i = 0; i < kSlots; i++) { SlotFail& x = c->d.slot_fail[(T / kSlotSecs - i) % kSlots]; memset(&x, 0xFF, sizeof(x)); x.id = T / kSlotSecs - i; }
  for (int i = 0; i < kHours; i++) { HourFail& x = c->d.hour_fail[(T / 3600 - i) % kHours]; memset(&x, 0xFF, sizeof(x)); x.id = T / 3600 - i; }
  for (int i = 0; i < kSlots; i++) c->d.slot_unread[(T / kSlotSecs - i) % kSlots] = Unread{T / kSlotSecs - i, M};
  for (int i = 0; i < kHours; i++) c->d.hour_unread[(T / 3600 - i) % kHours] = Unread{T / 3600 - i, M};
  for (int k = 0; k < kLanes; k++) c->d.split.floods[k] = c->d.split.crossed[k] = M;
  for (int i = 0; i < kEvents; i++) rx(T, {(uint8_t)i, 7}, std::vector<uint8_t>(48, 0xAB), -76, 15, true, 12, 3);
  for (auto& f : c->flows) if (f.id) { f.t = M; f.copies = f.len = 0xFFFF; f.n_rep = 4; f.key[0] = 1; for (auto& r : f.rep) { r.ms = M; r.sf = 12; r.hops = 64; } }
  for (Part part : {LIVE, NODES, HISTORY, FLOWS}) {
    Cursor cur = Collector::begin(part, T, 0);
    char b[kItem]; size_t longest = 0, all = 0;
    for (bool more = true; more;) {
      Writer w(b, sizeof(b));
      more = c->json(cur, w);
      ASSERT_TRUE(w.ok());
      all += w.size(); if (w.size() > longest) longest = w.size();
    }
    printf("part %d worst case: %u in pieces of up to %u\n", part, (unsigned)all, (unsigned)longest);
    json(part);
  }
  printf("Collector %u bytes\n", (unsigned)sizeof(Collector));
}

TEST(WriterTest, ReportsOverflowAndRounds) {
  char b[8];
  Writer small(b, sizeof(b)); small.put("12345", 678); EXPECT_TRUE(small.ok());
  small.put(9); EXPECT_FALSE(small.ok());
  char t[200]; Writer w(t, sizeof(t));
  w.put(Fix{-1, 4, 2}, " ", Fix{-10, 1, 2}, " ", Fix{-47260001, 1000000, 6}, " ", Fix{2, 3, 1}, " ", Fix{-1, 1000, 1}, " ", 0xFFFFFFFFu, " ", INT32_MIN, " ", (int8_t)-5);
  EXPECT_STREQ("-0.25 -10.00 -47.260001 0.7 0.0 4294967295 -2147483648 -5", std::string(t, w.size()).c_str());
}

TEST(Text, LeavesOutHalfCharacters) {
  auto json = [](const char* text) { char t[80]; Writer w(t, sizeof(t)); w.str(text); return std::string(t, w.size()); };
  EXPECT_EQ("\"Caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x93\xA1\"", json("Caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x93\xA1"));   // 2, 3 and 4 bytes stay
  EXPECT_EQ("\"Node \"", json("Node \xF0\x9F\x93"));          // emoji cut at the end
  EXPECT_EQ("\"Node \"", json("Node \xF0"));
  EXPECT_EQ("\"ab\"", json("a\xE2\x82" "b"));                  // cut in the middle
  EXPECT_EQ("\"ab\"", json("a\x80\xBF\xC0\xFF" "b"));        // bytes that never start a character
  EXPECT_EQ("\"a\\\"b\\u0001\"", json("a\"b\x01"));       // as before
}

TEST_F(Fixture, FollowsWhatBecomesOfRepeats) {
  rx(T, {1}, {0x10}); ms = 700;
  tx(T, {1}, {0x10, 0xEE}); ms = 900;                       // first, after 700 ms
  rx(T, {1}, {0x10, 0x20}); rx(T, {1}, {0x10, 0xEE, 0x30}); // the second one came through us
  rx(T, {1}, {0x10, 0xEE, 0x31});                           // counted once per packet
  rx(T, {2}, {0x10}); rx(T, {2}, {0x11}); ms = 1000;
  tx(T, {2}, {0x10, 0xEE});                                 // others were faster; nobody carries it on
  rx(T, {2}, {0x10, 0x20, 0xEE});                           // our hash, but not where we put it
  tx(T, {3}, {}, 8, 4); rx(T, {3}, {0x10}, 4, 4);           // own packet, repeated by 10
  auto j = json(LIVE); auto r = j["rep"][0];
  EXPECT_EQ(8, r[0]); EXPECT_EQ(2, r[1]); EXPECT_EQ(1, r[2]); EXPECT_EQ(1, r[3]); EXPECT_EQ(400, r[4]);
  EXPECT_EQ(1, r[5]); EXPECT_EQ(1, r[6]);
  EXPECT_EQ(2, j["floods"]); EXPECT_EQ(3, j["sfs"][0]["tx"]);
  auto jh = json(HISTORY); auto h = jh["hours"][0];
  EXPECT_EQ(2, h[2]); EXPECT_EQ(1, h[3]); EXPECT_EQ(1, h[4]);
  auto jf = json(FLOWS); auto f = jf["flows"];
  ASSERT_EQ(3u, f.size());
  EXPECT_EQ(1, f[0][4]);                                    // newest first: the own one
  EXPECT_EQ(4, f[2][7]); EXPECT_EQ(4u, f[2][9].size());
  EXPECT_STREQ("10ee30", f[2][9][2][3]); EXPECT_EQ(900, f[2][9][2][0]); EXPECT_EQ(700, f[2][8][0][1]);
}

// Another node carries our packet to an SF we did not send it on: there it is repeated like
// any other packet and must not count as an own one that came back.
TEST_F(Fixture, OwnPacketsThatReturnOnAnotherSf) {
  tx(T, {1}, {}, 8, 2);
  rx(T, {1}, {0x10}, 4, 2, true, 7); tx(T, {1}, {0x10, 0xEE}, 7, 2);
  rx(T, {1}, {0x10, 0x20}, 4, 2, true, 7);                  // not through us
  auto j = json(LIVE); auto r = j["rep"];
  ASSERT_EQ(2u, r.size());
  EXPECT_EQ(7, r[0][0]); EXPECT_EQ(1, r[0][1]); EXPECT_EQ(0, r[0][3]); EXPECT_EQ(0, r[0][5]); EXPECT_EQ(0, r[0][6]);
  EXPECT_EQ(8, r[1][0]); EXPECT_EQ(1, r[1][5]); EXPECT_EQ(0, r[1][6]);
  rx(T, {1}, {0x10, 0xEE, 0x30}, 4, 2, true, 7); rx(T, {1}, {0x40}, 4, 2, true, 8);
  auto k = json(LIVE); r = k["rep"];
  EXPECT_EQ(1, r[0][3]); EXPECT_EQ(0, r[0][6]); EXPECT_EQ(1, r[1][6]);
}

TEST(MedianOf3, IgnoresASingleWrongReading) {
  MedianOf3 m = {};
  EXPECT_EQ(4000, m.add(4000)); EXPECT_EQ(4010, m.add(4010)); EXPECT_EQ(4010, m.add(4768)); EXPECT_EQ(4010, m.add(4005)); EXPECT_EQ(4020, m.add(4020));
}

TEST_F(Fixture, FindsWhoCarriesPacketsToAnotherSf) {
  typedef std::vector<uint8_t> P;
  auto both = [&](uint8_t id, P a, P b) { rx(T, {id}, a, 4, 5, true, 7, 2); rx(T, {id}, b, 4, 5, true, 8, 2); };
  both(1, {1, 1, 2, 2}, {1, 1, 2, 2});                    // 0202 sends on both
  rx(T, {1}, {1, 1, 2, 2, 3, 3}, 4, 5, true, 8, 2);       // counted once
  both(2, {}, {});                                        // the sender itself
  tx(T, {5}, {}, 7, 4); tx(T, {5}, {}, 8, 4); rx(T, {5}, {9}, 4, 4, true, 7); rx(T, {5}, {9}, 4, 4, true, 8);   // our own advert
  auto j = json(LIVE); auto x = j["cross"];
  EXPECT_EQ(2, j["crossed"]); ASSERT_EQ(2u, x.size());
  EXPECT_EQ(1, x[0][0]); EXPECT_STREQ("0202", x[0][1]); EXPECT_EQ(7, x[0][2]); EXPECT_EQ(8, x[0][3]); EXPECT_FLOAT_EQ(1, x[0][6]);
  EXPECT_EQ(2, x[1][0]);
}

TEST_F(Fixture, NarrowsTheCrossingDownWithKnownRelays) {
  typedef std::vector<uint8_t> P;
  rx(T, {100}, P{0x0A, 1}, 4, 5, true, 7, 2);             // 0a01 is heard on SF7, 0b01 and 0b02 on SF8
  rx(T, {101}, P{0x0B, 1}, 4, 5, true, 8, 2); rx(T, {102}, P{0x0B, 2}, 4, 5, true, 8, 2);
  // start 0a01 > X > Y > 0b01 > 0b02, X = 1875 the carrier
  rx(T, {1}, P{0x0A, 1}, 4, 5, true, 7, 2);
  rx(T, {1}, P{0x0A, 1, 0x18, 0x75, 0x33, 0x33, 0x0B, 1, 0x0B, 2}, 4, 5, true, 8, 2);
  rx(T, {2}, P{0x0A, 1}, 4, 5, true, 7, 2);
  rx(T, {2}, P{0x0A, 1, 0x18, 0x75, 0x0B, 1}, 4, 5, true, 8, 2);
  auto j = json(LIVE); auto x = j["cross"];
  ASSERT_EQ(3u, x.size());                                // 1875, 3333, 0b01; not 0a01, not 0b02
  EXPECT_STREQ("1875", x[0][1]); EXPECT_EQ(2, x[0][4]); EXPECT_NEAR(1. / 3 + 1. / 2, x[0][6].as<float>(), .06);
  EXPECT_STREQ("3333", x[1][1]); EXPECT_EQ(1, x[1][4]);
}

TEST_F(Fixture, NoticesWrongClocksAndKeepsRelayDays) {
  uint8_t key[32] = {5}; std::vector<uint8_t> pl(36, 0);
  uint32_t theirs = T - 7200; for (int i = 0; i < 4; i++) pl[32 + i] = (uint8_t)(theirs >> (8 * i));
  c->onAdvert(T, key, 2, "n", false, 0, 0, 1, false, pl.data(), pl.size());
  EXPECT_EQ(-7200, json(NODES)["nodes"][0]["ck"].as<int>());
  rx(T, {1}, {0x10}, 8); rx(T, {2}, {0x10}, 16); rx(T + 86400, {3}, {0x10}, -8);
  auto jr = json(NODES); auto r = jr["relays"][0];
  EXPECT_EQ(300, r[1][0][3]);
  ASSERT_EQ(2u, r[4].size());
  float sum = r[4][0][2].as<float>() + r[4][1][2].as<float>(); EXPECT_FLOAT_EQ(1, sum);   // 3 dB and -2 dB
}

TEST_F(Fixture, TypicalWeekStartsOnMonday) {
  rx(1798416000, {1}); rx(1798416000 + 7 * 86400, {2});     // Mondays 2026-12-28 and 2027-01-04, 00:00 UTC
  auto jw = json(HISTORY); auto w = jw["week"];
  ASSERT_EQ(1u, w.size()); EXPECT_EQ(0, w[0][0]); EXPECT_EQ(2, w[0][1]); EXPECT_EQ(2, w[0][2][0][1]);
}

TEST_F(Fixture, ReplyIsTheSameInAnyPortions) {
  for (uint8_t i = 0; i < 60; i++) { advert(T + i, i, i % 4, "name"); rx(T + i, {i, 9}, {0x10, i}, i, 5, true, 7 + i % 2); }
  for (Part part : {LIVE, NODES, HISTORY, FLOWS}) {
    const std::string whole = text(part, T + 60, 0, 6000);
    for (size_t chunk : {1, 7, 1400, 1401}) EXPECT_EQ(whole, text(part, T + 60, 0, chunk));
  }
}

TEST_F(Fixture, SendsOnlyWhatChanged) {
  advert(T, 1, 1, "old"); advert(T + 7200, 2, 1, "new");
  rx(T, {50}, {0x20, 0x21}); rx(T + 7200, {51}, {0x30, 0x31});
  auto n = json(NODES, T + 7200, T + 7100);
  ASSERT_EQ(1u, n["nodes"].size()); EXPECT_STREQ("new", n["nodes"][0]["n"]);
  EXPECT_EQ(2u, n["relays"].size());                        // 0xAA of the advert, 0x31
  EXPECT_EQ(1u, n["edges"].size());
  auto h = json(HISTORY, T + 7200, T + 7100);
  EXPECT_EQ(1u, h["slots"].size()); EXPECT_EQ(1u, h["hours"].size()); EXPECT_EQ(1u, h["week"].size());
  EXPECT_EQ(2u, json(HISTORY, T + 7200)["week"].size());
}

TEST_F(Fixture, FoldsTheSilentSfWhenLanesRunOut) {
  uint8_t sf = 5;
  for (int i = 0; i <= kLanes + 1; i++, sf++) rx(T + i, {(uint8_t)i}, {0x10, 0x20}, 8, 5, true, sf);   // two more than there are lanes
  auto j = json(LIVE); auto a = j["sfs"];
  ASSERT_EQ((size_t)kLanes, a.size());
  int sum = 0; for (JsonObject o : a.as<JsonArray>()) sum += o["rx"].as<int>();
  EXPECT_EQ(kLanes + 2, sum);                               // nothing is lost
  EXPECT_EQ(0, a[kLanes - 1]["sf"]); EXPECT_EQ(3, a[kLanes - 1]["rx"]);
  auto n = json(NODES); sum = 0;
  for (JsonArray x : n["relays"][0][1].as<JsonArray>()) { sum += x[1].as<int>(); EXPECT_FLOAT_EQ(2, x[2]); }
  EXPECT_EQ(kLanes + 2, sum);
}

TEST_F(Fixture, CopiesShareARingAndTheOldestGiveWay) {
  std::vector<uint8_t> path(62, 0x33);
  for (int i = 0; i < 1000; i++) {
    path[0] = (uint8_t)i;
    rx(T, {(uint8_t)i, (uint8_t)(i >> 8)}, path); rx(T, {(uint8_t)i, (uint8_t)(i >> 8)}, {(uint8_t)i, 2});
    if (i % 97 && i != 999) continue;
    auto j = json(FLOWS); auto f = j["flows"];
    const size_t room = kCopyBytes / (72 + 12);
    ASSERT_GE(f.size(), i < 40 ? 1 : std::min(room, (size_t)kFlows) - 2);
    for (JsonArray x : f.as<JsonArray>()) {                 // whole or not at all
      ASSERT_EQ(2u, x[9].size());
      ASSERT_EQ(124u, strlen(x[9][0][3])); ASSERT_EQ(4u, strlen(x[9][1][3]));
      ASSERT_EQ(0, strncmp(x[9][0][3], x[9][1][3], 2));
    }
  }
}

TEST_F(Fixture, CountsWhyPacketsWereNotRepeated) {
  c->onDecision(5, REPEATED, 8);                               // clock not set: no day to count it on
  for (int day = 0; day < 9; day++) for (int i = 0; i <= day; i++) c->onDecision(T + day * 86400, MAX_UNSCOPED, 7 + i % 2);
  c->onDecision(T + 8 * 86400, REPEATED, 7);
  auto j = json(LIVE, T + 8 * 86400); auto f = j["fate"];
  ASSERT_EQ((size_t)kDays, f.size());
  for (JsonArray x : f.as<JsonArray>()) {
    ASSERT_EQ((size_t)kDecisions + 1, x.size());
    const int day = x[0].as<int>() - (int)(T / 86400);
    EXPECT_EQ(day + 1, x[1 + MAX_UNSCOPED]); EXPECT_EQ(day == 8, x[1 + REPEATED]);
  }
  if (kSplit) {
  auto g = j["fates"]; int per[2] = {0, 0}, rep[2] = {0, 0};     // the same, SF by SF
  for (JsonArray x : g.as<JsonArray>()) {
    ASSERT_EQ((size_t)kDecisions + 2, x.size());
    per[x[1].as<int>() - 7] += x[2 + MAX_UNSCOPED].as<int>(); rep[x[1].as<int>() - 7] += x[2 + REPEATED].as<int>();
  }
  EXPECT_EQ(3 + 4 + 5 + 6 + 7 + 8 + 9, per[0] + per[1]); EXPECT_EQ(23, per[0]); EXPECT_EQ(1, rep[0]); EXPECT_EQ(0, rep[1]);
  }
  EXPECT_EQ(0u, json(LIVE, T + 30 * 86400)["fate"].size());  // too old to say anything
}

TEST(Password, IsRated) {
  for (const char* s : {"", "password", "hello"}) EXPECT_EQ(0, ratePassword(s)) << s;
  for (const char* s : {"123456", "abc1", "sunshine", "12345678901"}) EXPECT_EQ(1, ratePassword(s)) << s;
  for (const char* s : {"tree-42-lamp", "abcdefghijkl", "x7Kq9!mz"}) EXPECT_EQ(2, ratePassword(s)) << s;
}

TEST_F(Fixture, KeepsRunsOnBatteryAcrossARestart) {
  EXPECT_EQ(0u, json(HISTORY)["batt_runs"].size());
  uint32_t t = T;
  auto feed = [&](int minutes, int from, int to) { for (int i = 0; i < minutes; i++, t += 60) { Sample s = {-110, (uint16_t)(from + (to - from) * i / minutes), 150, 0}; c->onSample(t, s); } };
  feed(10, 4168, 4168);
  EXPECT_FALSE(c->onBattery());
  feed(120, 4100, 3600);
  EXPECT_TRUE(c->onBattery());
  JsonDocument h = json(HISTORY, t);
  ASSERT_EQ(1u, h["batt_runs"].size());
  EXPECT_EQ(T + 9 * 60, h["batt_runs"][0][0].as<uint32_t>()); EXPECT_EQ(4168, h["batt_runs"][0][2]); EXPECT_EQ(0, h["batt_runs"][0][4]);
  const uint32_t last = h["batt_runs"][0][1];
  Memory file; FileWriter w(*c, 1); uint8_t b[1024]; uint32_t number;
  while (size_t n = w.read(*c, b, sizeof(b))) file.s.append((char*)b, n);
  c->clear();
  ASSERT_TRUE(readFile(file, &number, c.get()));
  t += 5 * 3600;                                                       // the battery was empty; back on the charger
  feed(5, 3700, 3800);
  h = json(HISTORY, t);
  ASSERT_EQ(1u, h["batt_runs"].size());
  EXPECT_EQ(last, h["batt_runs"][0][1].as<uint32_t>()); EXPECT_EQ(2, h["batt_runs"][0][4]);
  EXPECT_FALSE(c->onBattery());
}

TEST_F(Fixture, CountsPacketStartsThatCouldNotBeRead) {
  EXPECT_EQ(0u, json(HISTORY)["unread"].size());
  c->onRxUnread(1000, 5);                                              // no clock yet
  c->onRxUnread(T, 3); c->onRxUnread(T + 10, 4);
  Sample s = {-110, 4000, 150, 0};
  c->onSample(T + 600, s);                                             // counted, but none
  JsonDocument h = json(HISTORY, T + 600);
  ASSERT_EQ(2u, h["unread"].size());
  EXPECT_EQ(T / 300 * 300, h["unread"][0][0].as<uint32_t>()); EXPECT_EQ(7, h["unread"][0][1]); EXPECT_EQ(0, h["unread"][1][1]);
  EXPECT_EQ(7, h["unread_hours"][0][1].as<int>() + (h["unread_hours"].size() > 1 ? h["unread_hours"][1][1].as<int>() : 0));
  EXPECT_EQ(0u, json(HISTORY, T + 90000)["unread"].size());            // older than a day
  Memory file; FileWriter w(*c, 1); uint8_t b[1024]; uint32_t number;
  while (size_t n = w.read(*c, b, sizeof(b))) file.s.append((char*)b, n);
  c->clear();
  ASSERT_TRUE(readFile(file, &number, c.get()));                       // saved and loaded
  EXPECT_EQ(7, json(HISTORY, T + 600)["unread"][0][1]);
}

TEST_F(Fixture, CountsFailedReceptionsByReason) {
  auto fail = [&](uint32_t t, RxFail::Kind kind, uint8_t sf, int snr4) { c->onRxFail(t, RxFail::Entry{kind, sf, 50, (int8_t)snr4, -110, 40}); };
  EXPECT_EQ(0u, json(HISTORY)["fail"].size());
  fail(1000, RxFail::DAMAGED, 7, 0);                                   // no clock yet
  fail(T, RxFail::DAMAGED, 7, -31); fail(T, RxFail::DAMAGED, 7, -30);  // SF7 needs -7.5 dB
  fail(T, RxFail::DAMAGED, 8, -31); fail(T, RxFail::DAMAGED, 8, -41);  // SF8 needs -10 dB
  fail(T, RxFail::EMPTY, 7, -40); fail(T, RxFail::REJECTED, 8, 40); fail(T, RxFail::REJECTED, 8, 40);
  Sample s{-110, 4000, 100, 0};
  c->onSample(T + 600, s);                                             // counted, but none failed
  auto h = json(HISTORY, T + 600);
  std::string text;
  serializeJson(h["fail"][0][1], text); EXPECT_EQ("[[7,1,1,1,0],[8,1,1,0,2]]", text);
  ASSERT_EQ(2u, h["fail"].size()); EXPECT_EQ(0u, h["fail"][1][1].size());
  EXPECT_EQ(T / 300 * 300, h["fail"][0][0].as<uint32_t>());
  text.clear(); serializeJson(h["fail_hours"][0][1], text); EXPECT_EQ("[[7,1,1,1,0],[8,1,1,0,2]]", text);
  for (int i = 0; i < 400; i++) fail(T + 1200, RxFail::DAMAGED, 7, 0); // more than fit into 5 minutes
  h = json(HISTORY, T + 1200);
  EXPECT_EQ(255, h["fail"][2][1][0][2]); EXPECT_EQ(401, h["fail_hours"][0][1][0][2].as<int>() + (h["fail_hours"].size() > 1 ? h["fail_hours"][1][1][0][2].as<int>() : 0));
  EXPECT_EQ(0u, json(HISTORY, T + 90000)["fail"].size());              // older than a day
}

TEST_F(Fixture, FileKeepsEverything) {
  c->onRxFail(T, RxFail::Entry{RxFail::EMPTY, 7, 0, -40, -118, 40});
  c->onDecision(T, LOOP, 8);
  for (uint8_t i = 0; i < 60; i++) { advert(T + i * 700, i, i % 4, "name"); rx(T + i * 700, {i, 9}, {0x10, i}, i, 5, true, 7 + i % 2); }
  for (uint8_t i = 0; i < 5; i++) { onSf(T + 50000, i, 9, 0, 8); rx(T + 50001, {i, 10}, {0x10, i}, i, 5, true, 9); }
  tx(T + 50002, {1, 10}, {0x10, 1, 0xEE}, 9);
  EXPECT_EQ(kSplit, !json(NODES, T + 50002)["nodes"][0]["s"].isNull());
  Memory m; std::vector<uint8_t> b(1024);
  FileWriter w(*c, 7);
  while (size_t n = w.read(*c, b.data(), b.size())) m.s.append((char*)b.data(), n);
  EXPECT_FALSE(w.stale(*c)); EXPECT_LT(m.s.size(), sizeof(Data) / 2);     // only what is in use
  std::unique_ptr<Collector> d{new Collector}; d->clear();
  uint32_t number = 0;
  Memory again = m;
  ASSERT_TRUE(readFile(m, &number, NULL)); EXPECT_EQ(7u, number);
  ASSERT_TRUE(readFile(again, &number, d.get()));
  EXPECT_EQ(0, memcmp((void*)&d->d, (void*)&c->d, sizeof(Data)));
  for (size_t at = 0; at < m.s.size(); at += 211) {
    Memory bad; bad.s = m.s; bad.s[at] ^= 0x10; EXPECT_FALSE(readFile(bad, &number, NULL));
    bad.at = 0; bad.s = m.s.substr(0, at); EXPECT_FALSE(readFile(bad, &number, NULL));
  }
}

TEST(BattWindow, TellsABatteryFromAChargerWithoutOne) {
  BattWindow none, batt, weak, empty;
  static const int saw[] = {946, 907, 893, 871, 858, 844, 830, 814, 801, 788, 777, 762, 750};   // recorded on a Heltec V3
  for (int i = 0; i < 100; i++) none.add(saw[i % 13]);
  EXPECT_EQ(0, none.result());
  for (int i = 0; i < 100; i++) batt.add(i % 25 == 3 ? 1150 : 940 + i % 9);                      // noise and a few spikes
  EXPECT_NEAR(944, batt.result(), 10);
  for (int i = 0; i < 100; i++) weak.add(780 - i / 5);                                            // sags while sending
  EXPECT_NEAR(770, weak.result(), 3);
  EXPECT_EQ(0, empty.result());
  batt.add(1); EXPECT_NEAR(944, batt.result(), 10);
}

// A board whose radio cannot measure these must not show them: clear() once wiped the "not known" markers,
// and a Heltec V3 showed a radio chip of 0.0 degrees.
TEST_F(Fixture, WhatWasNeverMeasuredIsLeftOut) {
  auto j = json(LIVE);
  EXPECT_TRUE(j["chip_temp"].isNull());
  EXPECT_TRUE(j["own_freq"].isNull());
  EXPECT_TRUE(j["noise_now"].isNull());
  EXPECT_TRUE(j["noise_band2"].isNull());
  c->chip_temp[0] = 251; c->chip_temp[1] = 240; c->chip_temp[2] = 263;
  c->noise_now = -109; c->noise_khz = 869618;
  c->noise_band2[0] = -118; c->noise_band2[1] = -77;
  j = json(LIVE);
  EXPECT_NEAR(25.1, j["chip_temp"][0].as<double>(), 0.01);
  EXPECT_EQ(-109, j["noise_now"][0].as<int>());
  EXPECT_EQ(869618, j["noise_now"][1].as<int>());
  EXPECT_EQ(-118, j["noise_band2"][0].as<int>());
  EXPECT_EQ(-77, j["noise_band2"][1].as<int>());
  c->clear();
  EXPECT_TRUE(json(LIVE)["chip_temp"].isNull());
  EXPECT_TRUE(json(LIVE)["noise_band2"].isNull());
}

int main(int argc, char** argv) { ::testing::InitGoogleTest(&argc, argv); return RUN_ALL_TESTS(); }

TEST_F(Fixture, KeepsTheNumbersFromBeforeAChange) {
  int16_t v[kSettings] = {50, 0, 1, 0, 22, 1, 7};
  c->onSettings(0, v);                                     // no clock yet
  c->onSettings(T, v); c->onSettings(T + 60, v);
  EXPECT_EQ(0u, json(LIVE)["changes"].size());             // what is there at the start is no change
  rx(T, {1}, {0x10}); ms = 700; tx(T, {1}, {0x10, 0xEE});
  v[CAD] = 0; c->onSettings(T + 120, v);
  rx(T, {2}, {0x10}); ms = 800; tx(T, {2}, {0x10, 0xEE});
  v[TX_POWER] = -9; c->onSettings(T + 180, v);
  auto check = [&](Collector& x) {
    std::swap(*c, x);
    auto j = json(LIVE); auto a = j["changes"];
    ASSERT_EQ(2u, a.size());
    EXPECT_EQ((int)TX_POWER, a[0][1]); EXPECT_EQ(22, a[0][2]); EXPECT_EQ(-9, a[0][3]); EXPECT_EQ(2, a[0][4][0][1]);
    EXPECT_EQ(T + 120, a[1][0]); EXPECT_EQ((int)CAD, a[1][1]); EXPECT_EQ(1, a[1][2]); EXPECT_EQ(0, a[1][3]);
    EXPECT_EQ(8, a[1][4][0][0]); EXPECT_EQ(1, a[1][4][0][1]); EXPECT_EQ(1, a[1][4][0][2]); EXPECT_EQ(700, a[1][4][0][4]);
    std::swap(*c, x);
  };
  check(*c);
  Memory file; FileWriter w(*c, 1); uint8_t b[1024];
  while (size_t n = w.read(*c, b, sizeof(b))) file.s.append((char*)b, n);
  std::unique_ptr<Collector> back{new Collector}; back->clear(); uint32_t number;
  ASSERT_TRUE(readFile(file, &number, back.get()));
  check(*back);
  back->onSettings(T + 240, v);                            // the same settings after a restart
  EXPECT_EQ(T + 180, back->d.changes[0].t);
  for (int i = 0; i < 20; i++) { v[TX_DELAY]++; c->onSettings(T + 300 + i, v); }
  EXPECT_EQ((size_t)kChanges, json(LIVE)["changes"].size());
}

TEST_F(Fixture, NodesHeardOnTwoSfsAreKeptApart) {
  if (!kSplit) GTEST_SKIP();
  onSf(T, 1, 7, 0, 20); onSf(T + 10, 1, 7, 0, 28); onSf(T + 20, 2, 7, 0, 4);
  EXPECT_TRUE(json(NODES)["nodes"][0]["s"].isNull());       // one SF: everything is about that one
  onSf(T + 100, 1, 8, 0, -8); onSf(T + 200, 1, 8, 3, 40);
  auto check = [&]() {
    auto j = json(NODES); auto n = j["nodes"][0]; auto s = n["s"];
    EXPECT_TRUE(j["nodes"][1]["s"].isNull());
    ASSERT_EQ(2u, s.size()); EXPECT_EQ(4, n["c"]);
    EXPECT_EQ(7, s[0][0]); EXPECT_EQ(T, s[0][1]); EXPECT_EQ(T + 10, s[0][2]); EXPECT_EQ(2, s[0][3]); EXPECT_EQ(2, s[0][5]); EXPECT_FLOAT_EQ(7, s[0][7]); EXPECT_EQ(2u, s[0][10].size());
    EXPECT_EQ(8, s[1][0]); EXPECT_EQ(T + 100, s[1][1]); EXPECT_EQ(T + 200, s[1][2]); EXPECT_EQ(2, s[1][3]); EXPECT_EQ(3, s[1][4]); EXPECT_EQ(1, s[1][5]);
    EXPECT_EQ(T + 100, s[1][6]); EXPECT_FLOAT_EQ(-2, s[1][7]); EXPECT_FLOAT_EQ(-2, s[1][8]);
  };
  check();
  // The slot goes to another node: the old numbers per SF must not show up there.
  uint8_t other[32] = {99}; memcpy(c->d.nodes[0].key, other, 8);
  EXPECT_TRUE(json(NODES)["nodes"][0]["s"].isNull());
}

TEST_F(Fixture, TheSameAdvertOnTwoSfsCountsOnBoth) {        // same hops: told apart by the SF
  if (!kSplit) GTEST_SKIP();
  uint8_t key[32] = {5}, pl[2] = {5, 5};
  rx(T, {5, 5}, {}, 8, 4, true, 7); rx(T, {5, 5}, {}, -8, 4, true, 8);
  c->onAdvert(T, key, 2, "n", false, 0, 0, 0, false, pl, 2, 7);
  c->onAdvert(T, key, 2, "n", false, 0, 0, 0, false, pl, 2, 8);
  auto j = json(NODES); auto n = j["nodes"][0];
  EXPECT_EQ(1 << 7 | 1 << 8, n["sm"].as<int>());
  EXPECT_FLOAT_EQ(2, n["s"][0][7]); EXPECT_FLOAT_EQ(-2, n["s"][1][7]);
}

TEST_F(Fixture, RelaysHeardOnTwoSfsAreKeptApart) {
  if (!kSplit) GTEST_SKIP();
  rx(T, {1}, {0x10}, 8, 5, true, 7); rx(T + 86400, {2}, {0x10}, 16, 5, true, 7);
  EXPECT_EQ(5u, json(NODES)["relays"][0].size());
  rx(T + 86400, {3}, {0x10}, -20, 5, true, 8); rx(T + 2 * 86400, {4}, {0x10}, -12, 5, true, 8);
  auto j = json(NODES); auto s = j["relays"][0][5];
  ASSERT_EQ(2u, s.size());
  EXPECT_EQ(7, s[0][0]); EXPECT_FLOAT_EQ(4, s[0][1]); EXPECT_EQ(T + 86400, s[0][2]); EXPECT_EQ(2u, s[0][3].size());
  EXPECT_EQ(8, s[1][0]); EXPECT_FLOAT_EQ(-3, s[1][1]); EXPECT_EQ(2u, s[1][3].size());
  rx(T + 8 * 86400, {5}, {0x10}, 4, 5, true, 8);            // the day of T + 86400 is overwritten, on both
  auto j2 = json(NODES); auto s2 = j2["relays"][0][5];
  EXPECT_EQ(1u, s2[0][3].size()); EXPECT_EQ(2u, s2[1][3].size());
}

TEST_F(Fixture, SendingAndRepeatingPerSf) {
  if (!kSplit) GTEST_SKIP();
  auto pass = [&](uint8_t id, uint8_t sf) { rx(T, {id}, {0x10}, 4, 5, true, sf); tx(T, {id}, {0x10, 0xEE}, sf); };
  pass(1, 7); pass(2, 8); pass(3, 8); rx(T, {3}, {0x10, 0xEE, 0x20}, 4, 5, true, 8);
  rx(T, {4}, {0x10}, 4, 5, true, 7); rx(T, {4}, {0x11}, 4, 5, true, 8); rx(T, {4}, {0x12}, 4, 5, true, 8);   // on both
  auto jh = json(HISTORY); auto x = jh["slots"][0][9]; auto h = jh["hours"][0];
  ASSERT_EQ(2u, x.size()); EXPECT_EQ(7, x[0][0]); EXPECT_EQ(1, x[0][1]); EXPECT_EQ(90, x[0][2]); EXPECT_EQ(2, x[1][1]); EXPECT_EQ(180, x[1][2]);
  EXPECT_EQ(3, h[2]); ASSERT_EQ(2u, h[5].size());
  EXPECT_EQ(1, h[5][0][1]); EXPECT_EQ(2, h[5][1][1]); EXPECT_EQ(2, h[5][1][2]); EXPECT_EQ(1, h[5][1][3]);
  auto j = json(LIVE); auto b = j["by"];
  EXPECT_EQ(T, j["split"].as<uint32_t>()); ASSERT_EQ(2u, b.size());
  EXPECT_EQ(2, b[0][1]); EXPECT_EQ(1, b[0][2]); EXPECT_EQ(1, b[0][3]);
  EXPECT_EQ(3, b[1][1]); EXPECT_EQ(1, b[1][2]); EXPECT_EQ(2, b[1][3]); EXPECT_EQ(1, b[1][5]);
}

TEST_F(Fixture, GainAndFrequencyError) {
  if (!kSplit) GTEST_SKIP();
  uint8_t count = 0;                                                   // every advert is another one
  auto hear = [&](uint8_t id, std::vector<uint8_t> path, uint8_t type, uint8_t sf, uint8_t gain, int32_t hz) {
    std::vector<uint8_t> payload{id, count++};
    Packet p{false, type, true, 1, (uint8_t)path.size(), path.data(), payload.data(), 2, 40, 20, -90, sf, ms, 100};
    p.gain = gain; p.freq_hz = hz;
    c->onPacket(T, p);
    uint8_t key[32] = {id, 1, 2, 3, 4, 5, 6, 7};
    if (type == 4) c->onAdvert(T, key, 2, "n", false, 0, 0, (uint8_t)path.size(), false, payload.data(), 2, sf);
  };
  hear(1, {}, 4, 7, 13, -1000); hear(1, {}, 4, 7, 13, -2000);          // straight from node 1
  hear(2, {0x10}, 4, 8, 5, 700);                                       // from relay 10, node 2 stays unknown
  hear(3, {0x11}, 5, 8, 0, kNoFreq);                                   // a radio that does not tell
  auto n = json(NODES);
  EXPECT_EQ(2, n["nodes"][0]["fo"][0]); EXPECT_EQ(-1500, n["nodes"][0]["fo"][1]); EXPECT_TRUE(n["nodes"][1]["fo"].isNull());
  auto r = n["relays"][0];
  ASSERT_EQ(7u, r.size()); EXPECT_EQ(0u, r[5].size()); EXPECT_EQ(1, r[6][0]); EXPECT_EQ(700, r[6][1]);
  EXPECT_EQ(5u, n["relays"][1].size());
  auto l = json(LIVE);
  ASSERT_EQ(2u, l["gain"].size()); EXPECT_EQ(7, l["gain"][0][0]); EXPECT_EQ(2, l["gain"][0][13]); EXPECT_EQ(1, l["gain"][1][5]);
  EXPECT_EQ(T, l["gain_since"].as<uint32_t>());
  EXPECT_EQ(16u, l["events"][0].size()); EXPECT_EQ(-1000, l["events"][0][15]); EXPECT_EQ(14u, l["events"][3].size());
  for (int i = 0; i < 200; i++) hear(1, {}, 4, 7, 13, 3000);           // follows a change
  auto n2 = json(NODES); EXPECT_NEAR(3000, n2["nodes"][0]["fo"][1].as<int>(), 30);
}

// A file written before the records per SF existed: everything in it stays, the new counts start now.
TEST_F(Fixture, FileWithoutTheRecordsPerSf) {
  if (!kSplit) GTEST_SKIP();
  for (uint8_t i = 0; i < 9; i++) { onSf(T + i, i, 7 + i % 2, 0, 8); tx(T + i, {i, (uint8_t)(T + i), (uint8_t)((T + i) >> 8)}, {0xEE}, 7 + i % 2, 4); }
  Memory m; std::vector<uint8_t> b(1024);
  FileWriter w(*c, 7);
  while (size_t n = w.read(*c, b.data(), b.size())) m.s.append((char*)b.data(), n);
  // Take sections 14 to 19 out again and put the checksum right.
  std::string old = m.s.substr(0, sizeof(FileHeader)); size_t at = old.size();
  for (;;) {
    uint16_t id, size; memcpy(&id, &m.s[at], 2);
    if (id == kNoMore) { old.append(m.s, at, 2); break; }
    memcpy(&size, &m.s[at + 2], 2);
    size_t end = at + 4;
    for (uint16_t i; memcpy(&i, &m.s[end], 2), end += 2, i != kNoMore;) end += size;
    if (id < 14) old.append(m.s, at, end - at);
    at = end;
  }
  uint32_t sum = fnv((const uint8_t*)old.data(), old.size()); old.append((char*)&sum, 4);
  std::unique_ptr<Collector> d{new Collector}; d->clear();
  Memory f; f.s = old; uint32_t number;
  ASSERT_TRUE(readFile(f, &number, d.get()));
  EXPECT_EQ(0, memcmp(&d->d.nodes, &c->d.nodes, sizeof(d->d.nodes))); EXPECT_EQ(0, memcmp(&d->d.rep, &c->d.rep, sizeof(d->d.rep)));
  std::swap(*c, *d);
  rx(T + 5000, {77}, {}, 4, 5, true, 7); tx(T + 5000, {77}, {0xEE}, 7);
  auto j = json(LIVE, T + 5000);
  EXPECT_EQ(T + 5000, j["split"].as<uint32_t>()); EXPECT_EQ(6, j["rep"][0][1]); EXPECT_EQ(1, j["by"][0][3]); EXPECT_EQ(1, j["by"][0][1]);
}
