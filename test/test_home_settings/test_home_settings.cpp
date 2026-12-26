#include <gtest/gtest.h>
#include "helpers/HomeSettings.h"

using namespace Home;

TEST(HomeSettings, DefaultsChangeNothing) {
  Settings s;
  EXPECT_EQ(LED_OFF, s.led);
  EXPECT_EQ(SCREEN_AUTO, s.screen);
  EXPECT_EQ(100, s.brightness);
  EXPECT_FALSE(keyMatches(s, ""));
}

TEST(HomeSettings, OnlyTheFourSettingsWithValidValues) {
  Settings s;
  EXPECT_TRUE(set(s, "led", "activity"));
  EXPECT_TRUE(set(s, "led.flash", "short"));
  EXPECT_TRUE(set(s, "display.mode", "off"));
  EXPECT_TRUE(set(s, "display.brightness", "1"));
  EXPECT_EQ(LED_ACTIVITY, s.led); EXPECT_EQ(1, s.led_short); EXPECT_EQ(SCREEN_OFF, s.screen); EXPECT_EQ(1, s.brightness);
  const char* bad[][2] = {{"led", "On"}, {"led", ""}, {"display.brightness", "0"}, {"display.brightness", "101"}, {"display.brightness", "-5"},
                          {"display.brightness", "5x"}, {"display.brightness", ""}, {"display.brightness", "99999999999999999999"},
                          {"display.mode", "1"}, {"key", "aaaaaaaaaaaaaaaaaaaa"}, {"ha.key", "off"}, {"tx", "22"}, {"", ""}};
  for (auto& b : bad) EXPECT_FALSE(set(s, b[0], b[1])) << b[0] << "=" << b[1];
  EXPECT_EQ(1, s.brightness); EXPECT_EQ(LED_ACTIVITY, s.led); EXPECT_EQ(0, s.key[0]);
}

TEST(HomeSettings, Key) {
  Settings s;
  uint8_t r[kKeyLen];
  for (int i = 0; i < kKeyLen; i++) r[i] = (uint8_t)(i * 13 + 200);
  makeKey(s.key, r);
  EXPECT_TRUE(validKey(s.key));
  EXPECT_TRUE(keyMatches(s, s.key));
  std::string k = s.key;
  EXPECT_FALSE(keyMatches(s, k.substr(1).c_str()));
  EXPECT_FALSE(keyMatches(s, (k + "a").c_str()));
  k[19] = k[19] == 'a' ? 'b' : 'a';
  EXPECT_FALSE(keyMatches(s, k.c_str()));
  for (int v = 0; v < 256; v++) { memset(r, v, sizeof(r)); makeKey(s.key, r); EXPECT_TRUE(validKey(s.key)); }
}

TEST(HomeSettings, FileRoundTrip) {
  Settings a, b;
  uint8_t r[kKeyLen] = {1, 2, 3};
  makeKey(a.key, r);
  set(a, "led", "problem"); set(a, "led.flash", "short"); set(a, "display.mode", "on"); set(a, "display.brightness", "37");
  char text[256];
  ASSERT_GT(save(a, text, sizeof(text)), 0u);
  ASSERT_TRUE(load(b, text));
  EXPECT_EQ(LED_PROBLEM, b.led); EXPECT_EQ(1, b.led_short); EXPECT_EQ(SCREEN_ON, b.screen); EXPECT_EQ(37, b.brightness);
  EXPECT_STREQ(a.key, b.key);
  EXPECT_EQ(0u, save(a, text, 20));      // too small: nothing, not half a file
}

TEST(HomeSettings, DamagedFile) {
  Settings a, s;
  char text[256];
  save(a, text, sizeof(text));
  text[strlen(text) - 6] = 0;            // the end is missing
  EXPECT_FALSE(load(s, text));
  char odd[] = "led=blue\nnew.setting=1\nkey=short\nnonsense\n\ndisplay.brightness=50\nend=1";
  EXPECT_TRUE(load(s, odd));
  EXPECT_EQ(LED_OFF, s.led); EXPECT_EQ(50, s.brightness); EXPECT_EQ(0, s.key[0]);
}

struct Lamp {
  StatusLed led; Settings s; uint32_t rx = 7;
  bool at(uint32_t t, bool sending = false, bool problem = false) { return led.level(t, s, sending, rx, problem); }
};

TEST(StatusLed, Sending) {
  Lamp l; l.s.led = LED_TX;
  EXPECT_FALSE(l.at(1000));
  EXPECT_TRUE(l.at(1010, true)); EXPECT_TRUE(l.at(1900, true));    // as long as it is on the air
  EXPECT_FALSE(l.at(1910));
  l.s.led_short = 1;
  EXPECT_TRUE(l.at(3000, true)); EXPECT_FALSE(l.at(3025, true));
  l.rx++; EXPECT_FALSE(l.at(4000));
}

TEST(StatusLed, ReceivingAndActivity) {
  Lamp l; l.s.led = LED_RX;
  EXPECT_FALSE(l.at(1000));              // the total found at the start is not a packet
  l.rx++; EXPECT_TRUE(l.at(1100)); EXPECT_TRUE(l.at(1249)); EXPECT_FALSE(l.at(1250));
  EXPECT_FALSE(l.at(2000, true));
  l.s.led = LED_ACTIVITY;
  EXPECT_TRUE(l.at(3000, true)); l.rx++; EXPECT_TRUE(l.at(3500)); EXPECT_FALSE(l.at(3700));
}

TEST(StatusLed, SwitchingTheModeShowsNothingOld) {
  Lamp l; l.at(0); l.rx++; l.at(100);
  l.s.led = LED_RX;
  EXPECT_FALSE(l.at(5000));
}

TEST(StatusLed, HeartbeatProblemIdentify) {
  Lamp l; l.s.led = LED_HEARTBEAT;
  EXPECT_TRUE(l.at(10000)); EXPECT_FALSE(l.at(10150)); EXPECT_FALSE(l.at(14999)); EXPECT_TRUE(l.at(15000));
  l.s.led = LED_PROBLEM;
  EXPECT_FALSE(l.at(20000)); EXPECT_TRUE(l.at(20000, false, true)); EXPECT_FALSE(l.at(20500, false, true));
  l.s.led = LED_OFF;
  l.led.identify(30000);
  EXPECT_TRUE(l.at(30000)); EXPECT_FALSE(l.at(30100)); EXPECT_TRUE(l.at(39800)); EXPECT_FALSE(l.at(40000)); EXPECT_FALSE(l.at(40200));
}

TEST(StatusLed, ClockWrap) {
  Lamp l; l.s.led = LED_RX; l.at(0xFFFFFFF0u); l.rx++;
  EXPECT_TRUE(l.at(0xFFFFFFFAu)); EXPECT_TRUE(l.at(20)); EXPECT_FALSE(l.at(400));
}

int main(int argc, char** argv) { ::testing::InitGoogleTest(&argc, argv); return RUN_ALL_TESTS(); }
