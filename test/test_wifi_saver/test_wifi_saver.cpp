#include "helpers/WifiSaver.h"

#include <gtest/gtest.h>

using namespace WifiSaver;

struct World {
  Policy p;
  uint32_t t = 1000;
  int rssi = -50;
  bool sleep_works = true;
  int weakest = 0;              // steps below this power lose the pings
  int answered(bool sleep, int8_t q) const { return (sleep && !sleep_works) || q < weakest ? 3 : 10; }
  int changes = 0;
  void run(uint32_t ms, uint32_t frames = 20, uint32_t failed = 0) {
    for (uint32_t end = t + ms; (int32_t)(end - t) > 0;) {
      t += kTickMs;
      const bool s = p.sleep(); const int8_t c = p.capQdbm();
      p.tick(t, rssi, frames, failed);
      if (p.wantsProbe()) { Probe r; r.sent = 10; r.answered = (uint8_t)answered(p.sleep(), p.capQdbm()); p.probeDone(t + 6000, r); }
      changes += s != p.sleep() || c != p.capQdbm();
    }
  }
};

TEST(WifiSaver, StartsAwakeWithFullPowerAndThenSaves) {
  World w; w.p.connected(w.t);
  w.run(50000);
  EXPECT_FALSE(w.p.sleep()); EXPECT_EQ(80, w.p.capQdbm());
  w.run(20 * 60000);
  EXPECT_TRUE(w.p.sleep()); EXPECT_EQ(34, w.p.capQdbm()); EXPECT_TRUE(w.p.settled());
}

TEST(WifiSaver, PowerFollowsTheSignalAndRestsThere) {
  World w; w.rssi = -60; w.p.connected(w.t);
  w.run(30 * 60000);
  EXPECT_EQ(52, w.p.capQdbm());                 // -60 - (20 - 13) = -67
  EXPECT_EQ(-67, w.p.atAccessPoint());
  const int before = w.changes;
  w.run(24 * kHourMs);
  EXPECT_EQ(before, w.changes);                 // no going back and forth
}

TEST(WifiSaver, WobblingSignalDoesNotSwitchAllTheTime) {
  World w; w.p.connected(w.t);
  for (int i = 0; i < 6 * 60 * 24; i++) { w.rssi = -60 + (i % 7) - 3; w.run(kTickMs); }
  EXPECT_LT(w.changes, 12);
}

TEST(WifiSaver, WeakerSignalGivesPowerBackAtOnce) {
  World w; w.p.connected(w.t); w.run(30 * 60000);
  ASSERT_EQ(34, w.p.capQdbm());
  w.rssi = -66; w.run(20000);
  EXPECT_GE(w.p.capQdbm(), 72);
  w.rssi = -89; w.run(3 * 60000);
  EXPECT_EQ(80, w.p.capQdbm()); EXPECT_FALSE(w.p.sleep());
}

TEST(WifiSaver, WeakSignalNeverSleeps) {
  World w; w.rssi = -84; w.p.connected(w.t); w.run(5 * kHourMs);
  EXPECT_FALSE(w.p.sleep()); EXPECT_EQ(80, w.p.capQdbm());
}

TEST(WifiSaver, FailedSleepTestIsTakenBackAndPauseDoubles) {
  World w; w.sleep_works = false; w.p.connected(w.t);
  w.run(15 * 60000);
  EXPECT_FALSE(w.p.sleep()); EXPECT_TRUE(w.p.sleepHold().active(w.t));
  EXPECT_EQ(34, w.p.capQdbm());                 // power is tested apart from it
  w.run(7 * 24 * kHourMs);
  EXPECT_GE(w.p.sleepHold().strikes, 5);
  EXPECT_LT(w.changes, 30);                     // 1, 2, 4 ... 48 h: few tries in a week
}

TEST(WifiSaver, TooLittlePowerIsFoundByTheTest) {
  World w; w.weakest = 52; w.p.connected(w.t); w.run(20 * 60000);
  EXPECT_EQ(52, w.p.capQdbm()); EXPECT_TRUE(w.p.sleep());
}

TEST(WifiSaver, UnconfirmedFramesMeanFullPower) {
  World w; w.p.connected(w.t); w.run(20 * 60000);
  w.run(kTickMs, 50, 5);
  EXPECT_FALSE(w.p.sleep()); EXPECT_EQ(80, w.p.capQdbm());
  EXPECT_TRUE(w.p.sleepHold().active(w.t)); EXPECT_TRUE(w.p.powerHold().active(w.t));
  w.run(30 * 60000);
  EXPECT_FALSE(w.p.sleep());                    // not before the hour is over
  EXPECT_GE(w.p.capQdbm(), 52);                 // two steps above what failed
  w.run(2 * kHourMs);
  EXPECT_TRUE(w.p.sleep());
}

TEST(WifiSaver, AFewLostFramesAreNormal) {
  World w; w.p.connected(w.t); w.run(20 * 60000);
  w.run(kHourMs, 200, 1);
  EXPECT_TRUE(w.p.sleep()); EXPECT_EQ(34, w.p.capQdbm());
}

TEST(WifiSaver, DisconnectAndLostBeacons) {
  World w; w.p.connected(w.t); w.run(20 * 60000);
  w.p.beaconsLost(w.t);
  EXPECT_FALSE(w.p.sleep()); EXPECT_EQ(80, w.p.capQdbm()); EXPECT_EQ(BEACONS_LOST, w.p.takeEvent());
  w.p.disconnected(w.t + 1000, false);
  EXPECT_EQ(1, w.p.sleepHold().strikes);        // one trouble, one strike
  World o; o.p.connected(o.t); o.run(20 * 60000);
  o.p.disconnected(o.t, true);                  // our own doing
  EXPECT_FALSE(o.p.sleepHold().active(o.t)); EXPECT_FALSE(o.p.sleep());
  o.p.connected(o.t); o.run(20 * 60000);
  EXPECT_TRUE(o.p.sleep());
}

TEST(WifiSaver, RouterThatAnswersNoPingsIsNoReasonToGiveUp) {
  Policy p; uint32_t t = 0; p.connected(t);
  for (int i = 0; i < 120; i++) {
    p.tick(t += kTickMs, -50, 20, 0);
    if (p.wantsProbe()) { Probe r; r.sent = 10; r.answered = 0; p.probeDone(t, r); }
  }
  EXPECT_FALSE(p.pingUsable()); EXPECT_TRUE(p.sleep()); EXPECT_EQ(34, p.capQdbm());
}

TEST(WifiSaver, OwnersLimitIsKept) {
  World w; w.p.setCeiling(44); w.p.connected(w.t);
  EXPECT_EQ(44, w.p.capQdbm());
  w.run(20 * 60000);
  EXPECT_EQ(34, w.p.capQdbm());
  w.p.beaconsLost(w.t);
  EXPECT_EQ(44, w.p.capQdbm());
}

TEST(WifiSaver, SurvivesTheWrapOfMillis) {
  World w; w.t = 0xFFFFFFFFu - 15 * 60000; w.p.connected(w.t);
  w.run(40 * 60000);
  EXPECT_TRUE(w.p.sleep()); EXPECT_EQ(34, w.p.capQdbm());
}

TEST(WifiSaver, Current) {
  EXPECT_EQ(5000u, wifiCentiAmps(1000000, 0, 80, false));
  EXPECT_EQ(5300u, wifiCentiAmps(1000000, 0, 80, true));
  EXPECT_EQ(500u, wifiCentiAmps(100000, 0, 80, false));
  EXPECT_EQ(193, txMilliamps(36)); EXPECT_EQ(283, txMilliamps(74)); EXPECT_EQ(340, txMilliamps(84));
  EXPECT_GT(wifiCentiAmps(1000000, 20000, 80, false), wifiCentiAmps(1000000, 20000, 34, false));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
