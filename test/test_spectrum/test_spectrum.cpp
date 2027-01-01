// src/helpers/Spectrum.h: the frequencies looked at, and the rows of the waterfall.
#include <gtest/gtest.h>
#include <ArduinoJson.h>
#include <memory>
#include <string>
#include "helpers/Spectrum.h"
#include "helpers/BandNoise.h"

using namespace Spectrum;

static uint32_t at(const Plan& p, int i) { return p.first + (uint32_t)i * p.step; }
static bool hasHome(const Plan& p) { for (int i = 0; i < p.n; i++) if (at(p, i) == p.home) return true; return false; }

TEST(Plan, SurroundingsAreCentred) {
  Plan p = plan(false, 869618000, 62500);
  EXPECT_EQ(33, p.n); EXPECT_EQ(p.home, at(p, 16)); EXPECT_EQ(869618000u - 500000, at(p, 0)); EXPECT_EQ(869618000u + 500000, at(p, 32));
}

TEST(Plan, BandStaysInsideAndFits) {
  struct { uint32_t home, bw, lo, hi; } c[] = {
    {869618000, 62500, 863000000, 870000000}, {910525000, 62500, 902000000, 928000000}, {433650000, 250000, 433050000, 434790000},
    {863000000, 125000, 863000000, 870000000}, {500000000, 62500, 496500000, 503500000}, {868000000, 500000, 863000000, 870000000}};
  for (auto& x : c) {
    Plan p = plan(true, x.home, x.bw);
    EXPECT_GE(p.n, 5); EXPECT_LE(p.n, kMaxPoints); EXPECT_TRUE(hasHome(p)) << x.home;
    EXPECT_GE(at(p, 0), x.lo); EXPECT_LE(at(p, p.n - 1), x.hi); EXPECT_GT(at(p, p.n), x.hi);
  }
}

struct ScanTest : ::testing::Test {
  std::unique_ptr<Scan> s{new Scan};
  uint32_t ms = 1000, preamble = 65;
  uint32_t away = 0, longest = 0;
  // Runs the radio with the given time per frequency.
  void run(uint32_t until, uint32_t us_per_point, int level = -118) {
    for (; ms < until; ms++) {
      s->own(-115, 0);
      int first = -1; const int n = s->due(ms, &first);
      if (n) {
        int8_t v[kMaxPoints]; for (int i = 0; i < n; i++) v[i] = (int8_t)(level - (first + i) % 3);
        const uint32_t us = (n + 1) * us_per_point;
        if (us > longest) longest = us;
        ms += us / 1000; away += us;
        s->measured(v, n, us, ms);
      }
      s->tick(ms);
    }
  }
  DynamicJsonDocument json(uint32_t since = 0) {
    std::unique_ptr<char[]> b(new char[kReplySize]);
    NodeStatistics::Writer w(b.get(), kReplySize); s->json(w, since, ms);
    EXPECT_TRUE(w.ok());
    DynamicJsonDocument d(65536); EXPECT_FALSE(deserializeJson(d, b.get(), w.size()));
    return d;
  }
};

TEST_F(ScanTest, LeavesMostOfThePreambleToTheReceiver) {
  s->begin(plan(false, 869618000, 62500), preamble, ms);
  run(20000, 700);
  EXPECT_LE(longest, preamble * 1000 / 4);
  EXPECT_LT(away / 1000, 19000u / 4);                        // on the own channel for at least 3/4 of the time
  auto j = json();
  EXPECT_GT(j["seq"].as<int>(), 40);
  EXPECT_EQ((size_t)kRowsPerReply, j["rows"].size());
  JsonArray r = j["rows"][0];
  EXPECT_EQ(66u, strlen(r[5])); EXPECT_EQ(0, strncmp("76777876", r[5], 8));
  EXPECT_EQ(115, r[3]); EXPECT_EQ(115, r[4]);
  EXPECT_EQ(0, strncmp("73", (const char*)r[5] + 32, 2));    // own channel: strongest level of the whole row
  EXPECT_EQ(2u, json(j["seq"].as<int>() - 2)["rows"].size());
  EXPECT_EQ(0u, json(j["seq"].as<int>())["rows"].size());
  EXPECT_EQ((size_t)kRowsPerReply, json(999999)["rows"].size());   // the node restarted
}

TEST_F(ScanTest, SlowRadioStillFinishesAndBusyChannelLeavesGaps) {
  s->begin(plan(true, 869618000, 62500), preamble, ms);
  run(6000, 9000);                                           // one point per slice at most
  EXPECT_GE(json()["seq"].as<int>(), 3);
  s->begin(plan(false, 869618000, 62500), preamble, ms, 7);
  s->own(-60, RECEIVED); s->own(-119, 0);
  s->tick(ms + 100); EXPECT_EQ(7u, s->seq());
  s->tick(ms + kRowMs); EXPECT_EQ(8u, s->seq());
  auto j = json(7); JsonArray r = j["rows"][0];
  EXPECT_EQ(1, r[2]); EXPECT_EQ(119, r[3]); EXPECT_EQ(60, r[4]); EXPECT_EQ(50, r[6]);
  EXPECT_EQ(0, strncmp("0000", r[5], 4)); EXPECT_EQ(0, strncmp("3c", (const char*)r[5] + 32, 2));
}

TEST_F(ScanTest, GapsMoveAround) {
  s->begin(plan(true, 869618000, 62500), preamble, ms);
  run(30000, 16000);                                         // far too slow for a complete row
  auto j = json(); bool seen[kMaxPoints] = {false};
  for (JsonArray r : j["rows"].as<JsonArray>()) for (int i = 0; i < s->p.n; i++) if (strncmp("00", (const char*)r[5] + 2 * i, 2)) seen[i] = true;
  int n = 0; for (int i = 0; i < s->p.n; i++) n += seen[i];
  EXPECT_EQ(s->p.n, n);
}

TEST_F(ScanTest, LongestReplyFits) {
  s->begin(plan(true, 910525000, 62500), preamble, 0xFFFFFF00u, 4294960000u);
  ms = 0xFFFFFF00u;
  for (int k = 0; k < 10; k++) { s->own(-200, 3); ms += kRowMs; s->tick(ms); }
  EXPECT_EQ((size_t)kRowsPerReply, json(4294960000u)["rows"].size());
}

TEST(BandNoise, OneFrequencyPerLookAndTheLowestIsTheNoise) {
  BandNoise::Other o;
  int floor = 1, peak = 1;
  EXPECT_FALSE(o.values(floor, peak));
  EXPECT_EQ(2412000000UL, o.due(5));            // at once, whatever the clock says
  o.measured(-97, 5);
  EXPECT_EQ(0u, o.due(1900));                   // not before two seconds have passed
  EXPECT_EQ(2437000000UL, o.due(2005));
  o.measured(-60, 2005);
  EXPECT_FALSE(o.values(floor, peak));          // one frequency is still missing
  o.failed(4005);                               // a failed look moves on, and counts for nothing
  EXPECT_EQ(2, o.count());
  EXPECT_EQ(2412000000UL, o.due(6005));
  o.measured(-101, 6005);
  ASSERT_TRUE(o.values(floor, peak));
  EXPECT_EQ(-101, floor);
  EXPECT_EQ(-60, peak);
  o.clear();
  EXPECT_FALSE(o.values(floor, peak));
}

TEST(BandNoise, KeepsTheLatestReadingsOnly) {
  BandNoise::Other o;
  o.measured(-20, 0);                           // a strong burst, long ago
  for (int i = 1; i <= BandNoise::kKeep; i++) o.measured(-90 - i, (uint32_t)i * 1000);
  int floor, peak;
  ASSERT_TRUE(o.values(floor, peak));
  EXPECT_EQ(-90 - BandNoise::kKeep, floor);
  EXPECT_EQ(-91, peak);
  o.measured(-200, 99000);                      // out of range: kept at the lowest value that fits
  ASSERT_TRUE(o.values(floor, peak));
  EXPECT_EQ(-127, floor);
}

int main(int argc, char** argv) { ::testing::InitGoogleTest(&argc, argv); return RUN_ALL_TESTS(); }
