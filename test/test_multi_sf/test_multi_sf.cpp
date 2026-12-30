#include <helpers/BatteryRuns.h>
#include <helpers/NoiseMedian.h>
#include <helpers/WebConfigHold.h>
#include <helpers/RxReject.h>
#include <helpers/WebReadQueue.h>
#include <gtest/gtest.h>
#include <vector>

#include "helpers/MultiSF.h"
#include "helpers/CadGuard.h"
#include "helpers/RxCheck.h"
#include "helpers/RxTiming.h"
#include "helpers/RxFail.h"
#include "helpers/MultiSFMeshTables.h"
#include "helpers/StaticPoolPacketManager.cpp"

static std::string text(uint16_t route) {
  char buf[MultiSF::kTextSize];
  MultiSF::format(route, buf);
  return buf;
}

TEST(MultiSF, ParsesAllAndListsAndFormatsThemBack) {
  uint16_t route = 1;
  for (const char* all : {"", " ", "all", " all"}) {
    ASSERT_TRUE(MultiSF::parse(all, &route)) << all;
    EXPECT_EQ(MultiSF::kAll, route);
  }
  EXPECT_EQ("all", text(route));
  ASSERT_TRUE(MultiSF::parse(" 10, 9,9", &route));
  EXPECT_EQ("9,10", text(route));
  ASSERT_TRUE(MultiSF::parse("5,6,7,8,9,10,11,12", &route));
  EXPECT_EQ("5,6,7,8,9,10,11,12", text(route));
  EXPECT_LT(text(route).size(), MultiSF::kTextSize);
  EXPECT_TRUE(MultiSF::isValid(route));
}

TEST(MultiSF, RejectsBadInputAndLeavesTheOutputAlone) {
  uint16_t route = 0x100;
  for (const char* bad : {"4", "13", "9,", ",9", "9;10", "sf9", "all,9", "9 10", "99999999999"}) {
    EXPECT_FALSE(MultiSF::parse(bad, &route)) << bad;
    EXPECT_EQ(0x100, route);
  }
}

TEST(MultiSF, RoutesByReceivedSF) {
  uint16_t main_only, extras;
  ASSERT_TRUE(MultiSF::parse("8", &main_only));
  ASSERT_TRUE(MultiSF::parse("9,10", &extras));
  EXPECT_TRUE(MultiSF::allows(main_only, 8));
  EXPECT_FALSE(MultiSF::allows(main_only, 9));
  EXPECT_FALSE(MultiSF::allows(extras, 8));
  EXPECT_TRUE(MultiSF::allows(extras, 10));
  EXPECT_TRUE(MultiSF::allows(MultiSF::kAll, 12));
  EXPECT_TRUE(MultiSF::allows(main_only, 0));    // unknown SF is not dropped
}

TEST(MultiSF, FormatsExtraList) {
  char buf[MultiSF::kTextSize];
  const uint8_t none[4] = {0}, two[4] = {10, 9, 0, 0};
  MultiSF::formatExtra(none, buf);
  EXPECT_STREQ("off", buf);
  MultiSF::formatExtra(two, buf);
  EXPECT_STREQ("9,10", buf);
}

TEST(MultiSF, PacketSfAndSendSf) {
  using namespace MultiSF;
  EXPECT_EQ(0, packetSF(7, 7));             // main
  EXPECT_EQ(8, packetSF(8, 7));
  EXPECT_EQ(kUnknownSF, packetSF(0, 7));    // never taken for the main SF
  EXPECT_EQ(kUnknownSF, packetSF(13, 7));
  EXPECT_EQ(7, sendSF(0, 7));
  EXPECT_EQ(7, sendSF(kUnknownSF, 7));
  for (uint8_t sf = kMinSF; sf <= kMaxSF; sf++) EXPECT_EQ(sf, sendSF(packetSF(sf, 7), 7));   // out where it came in
}

static mesh::Packet packetOn(uint8_t sf, uint8_t seed, uint8_t route = ROUTE_TYPE_FLOOD) {
  mesh::Packet p;
  p.header = route | (PAYLOAD_TYPE_ACK << PH_TYPE_SHIFT);
  p.payload[0] = seed;
  p.payload_len = 1;
  p._sf = sf;
  return p;
}

TEST(MultiSFMeshTables, RepeatsOncePerSF) {
  MultiSFMeshTables t;
  for (uint8_t sf : {0, 8, 9, 10, 255}) {
    mesh::Packet p = packetOn(sf, 1);
    EXPECT_FALSE(t.wasSeen(&p));
    t.markSeen(&p);
    EXPECT_TRUE(t.wasSeen(&p));
  }
  mesh::Packet sf8 = packetOn(8, 1), sf9 = packetOn(9, 1), main_sf = packetOn(0, 1);
  t.clear(&sf8);
  EXPECT_FALSE(t.wasSeen(&sf8));
  EXPECT_TRUE(t.wasSeen(&sf9));
  EXPECT_TRUE(t.wasSeen(&main_sf));
}

TEST(MultiSFMeshTables, ABusySFDoesNotPushOutAnother) {
  MultiSFMeshTables t;
  mesh::Packet quiet = packetOn(8, 1);
  t.markSeen(&quiet);
  for (int i = 0; i < 2 * MAX_PACKET_HASHES; i++) {
    mesh::Packet p = packetOn(0, (uint8_t)i);
    p.payload[1] = (uint8_t)(i >> 8);
    p.payload_len = 2;
    t.markSeen(&p);
  }
  EXPECT_TRUE(t.wasSeen(&quiet));
}

TEST(MultiSFMeshTables, ANewSFTakesTheIdlestFilterEmpty) {
  MultiSFMeshTables t;
  for (uint8_t sf : {8, 9, 10, 11}) { mesh::Packet p = packetOn(sf, 1); t.markSeen(&p); }
  mesh::Packet sf8 = packetOn(8, 1), sf9 = packetOn(9, 1), sf12 = packetOn(12, 1);
  EXPECT_TRUE(t.wasSeen(&sf8));    // now SF9 is the idlest
  EXPECT_FALSE(t.wasSeen(&sf12));
  mesh::Packet other = packetOn(12, 2);
  t.markSeen(&other);
  EXPECT_FALSE(t.wasSeen(&sf12));  // nothing left over from SF9
  EXPECT_FALSE(t.wasSeen(&sf9));
  EXPECT_TRUE(t.wasSeen(&sf8));
}

TEST(MultiSFMeshTables, CountsDuplicatesOfAllSFs) {
  MultiSFMeshTables t;
  for (uint8_t sf : {0, 8}) {
    mesh::Packet f = packetOn(sf, 1), d = packetOn(sf, 2, ROUTE_TYPE_DIRECT);
    t.markSeen(&f); t.markSeen(&d);
    t.wasSeen(&f); t.wasSeen(&d); t.wasSeen(&d);
  }
  EXPECT_EQ(t.getNumFloodDups(), 2u);
  EXPECT_EQ(t.getNumDirectDups(), 4u);
  mesh::MeshTables* tables = &t;   // as upstream code reads it
  EXPECT_EQ(((SimpleMeshTables*)tables)->getNumDirectDups(), 2u);
  t.resetStats();
  EXPECT_EQ(t.getNumFloodDups() + t.getNumDirectDups(), 0u);
}

// Three Multi SF repeaters in earshot of each other, and a packet that is on both SFs:
// each repeats it once per SF, on that SF, and then it is quiet.
TEST(MultiSFMeshTables, NeighbouringRepeatersDoNotBlockOrLoop) {
  MultiSFMeshTables node[3];
  std::vector<std::pair<int, uint8_t>> air = {{-1, 0}, {-1, 8}};   // sender, SF
  int sent[3][2] = {};
  for (size_t i = 0; i < air.size() && i < 100; i++) {
    for (int n = 0; n < 3; n++) {
      if (n == air[i].first) continue;
      mesh::Packet p = packetOn(air[i].second, 1);
      if (node[n].wasSeen(&p)) continue;
      node[n].markSeen(&p);
      sent[n][p._sf == 8]++;
      air.push_back({n, p._sf});
    }
  }
  EXPECT_EQ(air.size(), 2u + 3 * 2);
  for (auto& s : sent) { EXPECT_EQ(s[0], 1); EXPECT_EQ(s[1], 1); }
}

TEST(CadGuard, WaitsWhileAPacketIsOnAir) {
  CadGuard g;
  EXPECT_FALSE(g.hold(7, false, 0, 1000));
  for (uint32_t t = 100; t < 900; t += 200) EXPECT_TRUE(g.hold(7, true, t, 1000));
  EXPECT_FALSE(g.hold(7, false, 900, 1000));
  EXPECT_EQ(g.stats(7).cut, 0u);
  EXPECT_EQ(g.threshold(7), 56);
}

TEST(CadGuard, NeverWaitsLongerThanAPacketAndGetsLessSensitive) {
  CadGuard g;
  uint32_t t = 0xFFFFFF00;               // the clock wraps meanwhile
  for (int round = 0; round < 6; round++, t += 5000) {
    uint32_t began = t;
    while (g.hold(8, true, t, 1700)) t += 240;
    EXPECT_GE(t - began, 1700u);
    EXPECT_LE(t - began, 1700u + 240);
  }
  EXPECT_EQ(g.stats(8).cut, 6u);
  EXPECT_EQ(g.threshold(8), 58 + CadGuard::kMaxRaise);
  EXPECT_EQ(g.threshold(7), 56);         // each SF on its own
  for (int i = 0; i < CadGuard::kMaxRaise * CadGuard::kFreeToLower; i++) EXPECT_FALSE(g.hold(8, false, t += 300, 1700));
  EXPECT_EQ(g.threshold(8), 58);         // back once the channel is quiet
}

TEST(CadGuard, ANewWaitStartsAfterAGapOrOnAnotherSF) {
  CadGuard g;
  EXPECT_TRUE(g.hold(7, true, 0, 1000));
  EXPECT_TRUE(g.hold(7, true, 5000, 1000));     // a packet was received in between
  EXPECT_TRUE(g.hold(8, true, 5900, 1000));
  EXPECT_TRUE(g.hold(8, true, 6800, 1000));
  EXPECT_FALSE(g.hold(8, true, 6900, 1000));
  EXPECT_FALSE(g.hold(4, true, 0, 1000));       // not an SF
}

TEST(CadGuard, FormatsWholeEntriesOnly) {
  CadGuard g;
  char text[140];
  g.format(text, sizeof(text));
  EXPECT_STREQ(text, "no checks yet");
  g.hold(7, true, 0, 1000);
  g.hold(8, false, 0, 1000);
  g.format(text, sizeof(text));
  EXPECT_STREQ(text, "SF7: 1 checks, 1 busy, 0 cut off, +0; SF8: 1 checks, 0 busy, 0 cut off, +0");
  g.format(text, 45);
  EXPECT_STREQ(text, "SF7: 1 checks, 1 busy, 0 cut off, +0");
}

// Two foreign nodes carry everything between SF7 and SF8, both ways and without any
// filter of their own. Three of our repeaters hear all of it.
TEST(MultiSFMeshTables, ForeignBridgesDoNotMakeUsLoop) {
  MultiSFMeshTables node[3];
  struct Tx { int from; uint8_t sf; };
  std::vector<Tx> air = {{-1, 0}};
  int sent[3][2] = {};
  for (size_t i = 0; i < air.size() && i < 500; i++) {
    for (int n = 0; n < 3; n++) {
      if (n == air[i].from) continue;
      mesh::Packet p = packetOn(air[i].sf, 1);
      if (node[n].wasSeen(&p)) continue;
      node[n].markSeen(&p);
      sent[n][p._sf == 8]++;
      air.push_back({n, p._sf});
    }
    for (int b = 10; b < 12; b++) {
      if (b != air[i].from) air.push_back({b, (uint8_t)(air[i].sf ? 0 : 8)});
    }
  }
  for (auto& s : sent) { EXPECT_EQ(s[0], 1); EXPECT_EQ(s[1], 1); }
}

TEST(PacketQueue, PeekNamesThePacketGetReturns) {
  PacketQueue q(4);
  mesh::Packet a, b, c, d;
  EXPECT_EQ(q.peek(100), nullptr);
  q.add(&a, 3, 10); q.add(&b, 1, 50); q.add(&c, 1, 20); q.add(&d, 0, 900);
  for (uint32_t now : {5u, 15u, 60u, 60u, 60u, 1000u, 1000u}) {
    mesh::Packet* next = q.peek(now);
    int n = q.count();
    EXPECT_EQ(q.peek(now), next);
    EXPECT_EQ(q.count(), n);
    EXPECT_EQ(q.get(now), next);
  }
  EXPECT_EQ(q.count(), 0);
}

TEST(RxCheck, TellsWhatIsMissingOrTooMuch) {
  RxCheck r;
  EXPECT_TRUE(r.complete(40, 40)); EXPECT_TRUE(r.complete(52, 40)); EXPECT_FALSE(r.complete(0, 40)); EXPECT_FALSE(r.complete(39, 40));
  r.started(0); r.started(12);
  uint8_t p[40]; memset(p, 0x34, sizeof(p));
  r.content(p, 40); r.content(p, 8); p[39] = 1; r.content(p, 40);
  char t[150]; r.format(t, sizeof(t), 0, false, 0);
  EXPECT_STREQ("1 complete, 2 without all data, 1 with more behind, 1 of one byte only, 1 leftovers removed", t);
  r.format(t, sizeof(t), 13, true, -420);
  EXPECT_STREQ("; last: gain 13, -420 Hz", t + 91);
  r.good = r.cut = r.more = r.same = r.left = 4000000000u;
  r.format(t, 20, 13, true, -100000); EXPECT_LT(strlen(t), 20u);
}

// A packet of len bytes sent with cr: header seen at a poll, then the end.
static uint8_t timedCR(RxTiming& t, uint32_t& now, uint8_t sf, uint8_t cr, int len, uint32_t poll_us, uint32_t late_us) {
  t.poll(now, false);
  const uint32_t header = now + poll_us - late_us;          // it ended late_us before the poll that saw it
  now += poll_us; t.poll(now, true);
  const uint32_t step = (MultiSF::airtimeMs(sf, 62.5f, 8, 16, len) - MultiSF::airtimeMs(sf, 62.5f, 5, 16, len)) * 1000 / 3;
  now = header + step * cr;
  const uint8_t r = t.done(now, sf, 62.5f, len, -90);
  now += 100000;
  return r;
}

namespace {
struct Batt {
  BatteryRuns b; uint32_t t = 1800000000u;
  Batt() { b.clear(); }
  void feed(int minutes, int from_mv, int to_mv, bool first = false) {    // one reading a minute, falling or rising evenly
    for (int i = 0; i < minutes; i++, t += 60) b.add(t, (uint16_t)(from_mv + (to_mv - from_mv) * i / (minutes > 1 ? minutes - 1 : 1)), first && !i);
  }
};
}

TEST(BatteryRuns, FindsARunFromFullUntilTheChargerIsBack) {
  Batt x;
  x.feed(60, 4168, 4168, true);                   // on the charger
  EXPECT_EQ(0, x.b.count());
  const uint32_t unplugged = x.t - 60;            // the last reading at the highest value
  x.feed(300, 4150, 3300);                        // 5 hours on battery
  ASSERT_EQ(1, x.b.count());
  ASSERT_NE(nullptr, x.b.open());
  EXPECT_EQ(unplugged, x.b.run[0].start);
  EXPECT_EQ(4168, x.b.run[0].mv_start);
  EXPECT_EQ(3300, x.b.run[0].mv_end);
  x.feed(1, 3340, 3340);                          // a little higher is not the charger yet
  EXPECT_NE(nullptr, x.b.open());
  const uint32_t last = x.t - 60;
  x.feed(30, 3600, 4000);                         // charging
  EXPECT_EQ(nullptr, x.b.open());
  EXPECT_EQ(BatteryRuns::CHARGER, x.b.run[0].how);
  EXPECT_EQ(last, x.b.run[0].end);
  x.feed(120, 4000, 4168);                        // rising: no new run
  x.feed(60, 4168, 4130);                         // settles a little on the charger: none either
  EXPECT_EQ(1, x.b.count());
}

TEST(BatteryRuns, AnEmptyBatteryEndsTheRunAShortRestartDoesNot) {
  Batt x;
  x.feed(10, 4168, 4168, true);
  x.feed(200, 4100, 3500);
  ASSERT_NE(nullptr, x.b.open());
  x.t += 300;                                     // restart after an upload, 5 minutes
  x.feed(100, 3500, 3000, true);
  ASSERT_EQ(1, x.b.count());
  ASSERT_NE(nullptr, x.b.open());                 // the same run goes on
  const uint32_t died = x.t - 60;
  x.t += 7200;                                    // empty; back two hours later on the charger
  x.feed(30, 3500, 3900, true);
  ASSERT_EQ(1, x.b.count());
  EXPECT_EQ(BatteryRuns::WENT_OFF, x.b.run[0].how);
  EXPECT_EQ(died, x.b.run[0].end);
  EXPECT_EQ(3000, x.b.run[0].mv_end);
  x.feed(60, 3900, 3700);                         // unplugged again before it was full
  ASSERT_EQ(2, x.b.count());
  EXPECT_EQ(3900, x.b.run[1].mv_start);
}

TEST(BatteryRuns, LeavesOutWhatIsNoRun) {
  Batt x;
  x.feed(30, 0, 0, true);                         // no battery
  x.feed(30, 4168, 4168);
  x.feed(1, 4000, 4000);                          // one low reading
  x.feed(30, 4168, 4168);
  x.feed(5, 4000, 3990);                          // a few minutes only
  x.feed(30, 4168, 4168);
  x.b.add(0, 3000);                               // no clock
  EXPECT_EQ(0, x.b.count());
  for (int i = 0; i < 8; i++) { x.feed(60, 4100, 3600); x.feed(60, 3700, 4168); }   // more runs than there is room for
  EXPECT_EQ((int)BatteryRuns::kRuns, x.b.count());
  EXPECT_EQ(nullptr, x.b.open());
}

TEST(WebConfigHold, AFinishedResultWaitsForItsOwnerButNotForever) {
  using WebConfigHold::held;
  EXPECT_FALSE(held(false, false, 1000, 900));    // nothing finished: nothing to keep
  EXPECT_TRUE(held(true, false, 1000, 900));      // finished, not fetched yet
  EXPECT_FALSE(held(true, true, 1000, 900));      // fetched: free for the next client
  EXPECT_TRUE(held(true, false, 900 + WebConfigHold::kHoldMs - 1, 900));
  EXPECT_FALSE(held(true, false, 900 + WebConfigHold::kHoldMs, 900));   // the owner went away
  EXPECT_TRUE(held(true, false, 100, 0xFFFFFF00u));                     // across the clock's wrap
}

TEST(WebReadQueue, ReadsWaitInLineAndNobodyIsRefused) {
  WebReadQueue q;
  const char* reply = NULL;
  EXPECT_EQ(WebReadQueue::REFUSED, q.post("a", "set name x", 0));       // changes something: not here
  EXPECT_EQ(WebReadQueue::REFUSED, q.post("a", "reboot", 0));
  EXPECT_EQ(WebReadQueue::REFUSED, q.post("", "get name", 0));
  EXPECT_EQ(WebReadQueue::REFUSED, q.post("a", "get aaaaaaaaaabbbbbbbbbbccccccccccddddddddddeeeeeeeeeeffffffffffg", 0));
  EXPECT_EQ(NULL, q.next());
  EXPECT_EQ(WebReadQueue::QUEUED, q.post("a", "get name", 10));
  EXPECT_EQ(WebReadQueue::QUEUED, q.post("b", "stats-core", 11));
  EXPECT_EQ(WebReadQueue::KNOWN, q.post("a", "get name", 12));           // sent twice: runs once
  EXPECT_EQ(WebReadQueue::WAITING, q.result("a", &reply));
  EXPECT_EQ(WebReadQueue::FREE, q.result("zz", &reply));
  WebReadQueue::Entry* x = q.next();                                    // in the order they came
  ASSERT_NE(nullptr, x);
  EXPECT_STREQ("get name", x->cmd);
  strcpy(x->reply, "> node");
  q.done(x, 20);
  x = q.next();
  EXPECT_STREQ("stats-core", x->cmd);
  q.done(x, 21);
  EXPECT_EQ(NULL, q.next());
  EXPECT_EQ(WebReadQueue::DONE, q.result("a", &reply));
  EXPECT_STREQ("> node", reply);
  EXPECT_EQ(WebReadQueue::DONE, q.result("a", &reply));                  // the answer got lost: ask again
  EXPECT_STREQ("> node", reply);
}

TEST(WebReadQueue, AFullQueueGivesUpFetchedResultsFirstThenOldOnes) {
  WebReadQueue q;
  const char* reply = NULL;
  char id[8];
  for (int i = 0; i < WebReadQueue::kSlots; i++) {
    snprintf(id, sizeof(id), "r%d", i);
    EXPECT_EQ(WebReadQueue::QUEUED, q.post(id, "get name", 100));
  }
  EXPECT_EQ(WebReadQueue::FULL, q.post("more", "get name", 100));        // all waiting: nothing may go
  while (WebReadQueue::Entry* x = q.next()) q.done(x, 200);
  EXPECT_EQ(WebReadQueue::FULL, q.post("more", "get name", 300));        // finished, but nobody fetched them yet
  EXPECT_EQ(WebReadQueue::DONE, q.result("r3", &reply));
  EXPECT_EQ(WebReadQueue::QUEUED, q.post("more", "get name", 300));      // the fetched one made room
  EXPECT_EQ(WebReadQueue::FREE, q.result("r3", &reply));
  EXPECT_EQ(WebReadQueue::FULL, q.post("more2", "get name", 300));
  EXPECT_EQ(WebReadQueue::QUEUED, q.post("more2", "get name", 200 + WebReadQueue::kKeepMs));   // never fetched: the oldest goes
  EXPECT_EQ(WebReadQueue::FREE, q.result("r0", &reply));
  EXPECT_EQ(WebReadQueue::DONE, q.result("r1", &reply));
  q.clear();
  EXPECT_EQ(WebReadQueue::FREE, q.result("r1", &reply));
}

TEST(RxReject, CountsByReasonAndSFAndKeepsTheLatest) {
  RxReject r;
  char buf[160];
  char small[40]; small[39] = 'x';
  r.format(buf, sizeof(buf), 0);
  EXPECT_STREQ("none", buf);
  r.formatKept(buf, sizeof(buf));
  EXPECT_STREQ("none", buf);
  const uint8_t flood[] = {0x11, 0xC1, 1, 2, 3};                 // route 1: path length right after the header
  const uint8_t transport[] = {0x10, 9, 9, 9, 9, 0x45, 1};       // route 0: after the transport codes
  r.add(RxReject::PATH_MODE, 7, flood, sizeof(flood), -9.5f, 1000);
  r.add(RxReject::PATH_CUT, 8, transport, sizeof(transport), 3.0f, 61000);
  r.add(RxReject::PATH_CUT, 0, transport, sizeof(transport), 3.0f, 61000);   // SF not known
  r.add(9, 7, flood, sizeof(flood), 0, 61000);                   // no such reason: ignored
  EXPECT_EQ(3u, r.total());
  EXPECT_EQ(1u, r.n[RxReject::PATH_MODE]);
  EXPECT_EQ(2u, r.n[RxReject::PATH_CUT]);
  EXPECT_EQ(1u, r.by_sf[7 - RxReject::kMinSF]);
  EXPECT_EQ(1u, r.by_sf[8 - RxReject::kMinSF]);
  EXPECT_EQ(1u, r.other_sf);
  EXPECT_EQ(0x45, r.last.path_len);
  r.format(buf, sizeof(buf), 61000 + 4 * 60000);
  EXPECT_STREQ("3: path mode 1, path cut 2; SF7 1, SF8 1; latest 4 min ago: path cut SF0 len 7 snr 3 hdr 10 path 45", buf);
  r.formatKept(buf, sizeof(buf));                               // newest first, the unknown reason was not kept
  EXPECT_STREQ("SF0 7B snr 3 +0ms 10090909094501; SF8 7B snr 3 +0ms 10090909094501; SF7 5B snr -9 +0ms 11C1010203", buf);
  const uint8_t big[40] = {0xAB, 0xCD};
  r.add(RxReject::VERSION, 12, big, 40, -20, 0, 0xFFFFFFFFu);   // long gap is capped, only the first 12 bytes kept
  r.formatKept(buf, sizeof(buf));
  EXPECT_EQ(0, strncmp("SF12 40B snr -20 +999999ms ABCD00000000000000000000; SF0", buf, 56));
  r.formatKept(small, 20);                                       // stays inside a small buffer too
  EXPECT_LT(strlen(small), 20u);
  for (int i = 0; i < 5; i++) r.n[i] = 4000000000u;              // never writes past the buffer
  r.format(small, 39, 0);
  EXPECT_EQ('x', small[39]);
  EXPECT_LT(strlen(small), 39u);
}

TEST(NoiseMedian, AFewLiftedValuesDoNotMoveIt) {
  NoiseMedian m;
  EXPECT_EQ(0, m.median());                       // nothing collected
  m.add(0);                                       // the radio has no value yet
  EXPECT_EQ(0, m.count());
  const int v[] = {-112, -111, -112, -95, -112, -113, -90, -112, -111, -112};
  for (int x : v) m.add(x);
  EXPECT_EQ(10, m.count());
  EXPECT_EQ(-112, m.median());
  EXPECT_EQ(-112, m.take());
  EXPECT_EQ(0, m.count());
  m.add(-200); m.add(-200); m.add(-20);           // outside the range: clamped, not lost
  EXPECT_EQ(-130, m.median());
  m.clear();
  for (int i = 0; i < 400; i++) m.add(-100);      // a full bin stops counting
  m.add(-80);
  EXPECT_EQ(-100, m.median());
}

TEST(RxFail, CountsEachUnreadablePacketStartOnce) {
  RxFail f;
  EXPECT_EQ(0u, f.takeUnread());
  f.pollUnread(false); f.pollUnread(true); f.pollUnread(true); f.pollUnread(true);   // the flag stays set
  EXPECT_EQ(1u, f.unread());
  f.pollUnread(false); f.pollUnread(true);
  EXPECT_EQ(2u, f.takeUnread()); EXPECT_EQ(0u, f.takeUnread());
  f.pollUnread(false); f.pollUnread(true);
  EXPECT_EQ(1u, f.takeUnread()); EXPECT_EQ(3u, f.unread());
}

TEST(RxFail, HandsEachOutOnceAndNamesTheLatest) {
  RxFail f;
  RxFail::Entry e;
  char s[160];
  EXPECT_FALSE(f.take(e));
  f.formatLast(s, sizeof(s)); EXPECT_STREQ("0", s);
  f.add({RxFail::DAMAGED, 8, 80, -34, -119, 61});
  f.add({RxFail::EMPTY, 7, 50, 2, -80, 200});
  f.formatLast(s, sizeof(s)); EXPECT_STREQ("2: SF7 empty 4/5.0 200B -80 0.5, SF8 crc 4/8.0 61B -119 -8.5", s);
  f.formatLast(s, 40); EXPECT_STREQ("2: SF7 empty 4/5.0 200B -80 0.5", s);
  ASSERT_TRUE(f.take(e)); EXPECT_EQ(8, e.sf);
  ASSERT_TRUE(f.take(e)); EXPECT_EQ(RxFail::EMPTY, e.kind);
  EXPECT_FALSE(f.take(e));
  for (int i = 0; i < 12; i++) f.add({RxFail::DAMAGED, 7, 0, 0, 0, (uint16_t)i});      // more than are kept
  int n = 0;
  while (f.take(e)) EXPECT_EQ(4 + n++, e.len);
  EXPECT_EQ(8, n); EXPECT_EQ(14u, f.count());
  f.formatLast(s, sizeof(s)); EXPECT_LT(strlen(s), sizeof(s));
}

TEST(RxTiming, MeasuresWithoutCounting) {
  RxTiming t;
  const uint32_t step = (MultiSF::airtimeMs(8, 62.5f, 8, 16, 60) - MultiSF::airtimeMs(8, 62.5f, 5, 16, 60)) * 1000 / 3;
  t.poll(98000, false); t.poll(100000, true);
  EXPECT_NEAR(80, t.measure(99000 + step * 8, 8, 62.5f, 60), 1);
  t.poll(98000, false); t.poll(100000, true);
  EXPECT_GT(t.measure(99000 + step * 8, 7, 62.5f, 60), 100);   // the wrong SF does not fit any coding rate
  EXPECT_EQ(0, t.measure(200000, 8, 62.5f, 60));               // no header seen
  EXPECT_EQ(0u, t.seen[3][3]); EXPECT_EQ(0u, t.unclear[3]);
}

TEST(RxTiming, FindsTheCodingRate) {
  RxTiming t;
  uint32_t now = 0xFFFF0000u;                                // the clock wraps on the way
  for (uint8_t sf = 7; sf <= 12; sf++) for (uint8_t cr = 5; cr <= 8; cr++) for (int len : {20, 60, 180})
    for (uint32_t late : {0u, 1000u, 2000u}) EXPECT_EQ(cr, timedCR(t, now, sf, cr, len, 2000, late)) << (int)sf << " " << len;
  EXPECT_EQ(9u, t.seen[0 + 2][0]); EXPECT_EQ(0u, t.unclear[2]);
}

TEST(RxTiming, UnclearPacketsGetTheUsualRate) {
  RxTiming t;
  uint32_t now = 1000;
  EXPECT_EQ(0, t.rate());
  for (int i = 0; i < 19; i++) timedCR(t, now, 8, 8, 60, 2000, 0);
  EXPECT_EQ(8, t.rate()); EXPECT_EQ(0, t.usual(8));
  timedCR(t, now, 8, 5, 60, 2000, 0); EXPECT_EQ(5, t.rate()); EXPECT_EQ(8, t.usual(8));
  timedCR(t, now, 8, 5, 60, 90000, 0); EXPECT_EQ(8, t.rate());
  timedCR(t, now, 7, 5, 60, 90000, 0); EXPECT_EQ(0, t.rate());      // nothing known about SF7
  t.done(now, 0, 62.5f, 60, -90); EXPECT_EQ(0, t.rate());
  EXPECT_EQ(529u, MultiSF::airtimeMs(8, 62.5f, 5, 32, 64)); EXPECT_EQ(738u, MultiSF::airtimeMs(8, 62.5f, 8, 32, 64));
}

TEST(RxTiming, DoesNotGuess) {
  RxTiming t;
  uint32_t now = 1000;
  EXPECT_EQ(0, timedCR(t, now, 7, 5, 60, 40000, 100));      // looked too rarely
  EXPECT_EQ(0, t.done(now, 7, 62.5f, 60, -90));             // header never seen
  t.poll(now, false); t.poll(now + 2000, true); t.poll(now + 4000, false);   // broken off
  EXPECT_EQ(0, t.done(now + 90000, 7, 62.5f, 60, -90));
  t.poll(now, false); t.poll(now + 2000, true);
  EXPECT_EQ(0, t.done(now + 400000, 7, 62.5f, 60, -90));    // far too long
  EXPECT_EQ(0, t.done(now, 0, 62.5f, 60, -90)); EXPECT_EQ(0, t.done(now, 7, 0, 60, -90));
  EXPECT_EQ(4u + 1u, t.unclear[2]);
  char s[160];
  t.format(s, sizeof(s)); EXPECT_STREQ("SF7: 4/5 0, 4/6 0, 4/7 0, 4/8 0, unclear 5", s);
  t.formatLast(s, sizeof(s)); EXPECT_LT(strlen(s), sizeof(s)); t.formatLast(s, 20); EXPECT_LT(strlen(s), 20u);
  RxTiming none; none.format(s, sizeof(s)); EXPECT_STREQ("nothing received yet", s);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
