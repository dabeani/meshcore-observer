#include <gtest/gtest.h>
#include <string>
#include "helpers/WebSessions.h"

static const uint32_t TTL = 1000;
static std::string tok(int i) { return std::string(31, 'a') + (char)('A' + i); }

TEST(WebSessions, SeveralClientsStaySignedIn) {
  WebSessions s;
  for (int i = 0; i < WebSessions::kMax; i++) s.add(tok(i).c_str(), i, TTL);
  for (int i = 0; i < WebSessions::kMax; i++) EXPECT_TRUE(s.touch(tok(i).c_str(), 10, TTL));
  EXPECT_FALSE(s.touch(tok(20).c_str(), 10, TTL));
  EXPECT_FALSE(s.touch("", 10, TTL));
}

TEST(WebSessions, SigningOutEndsOnlyThatLogin) {
  WebSessions s;
  s.add(tok(1).c_str(), 0, TTL); s.add(tok(2).c_str(), 0, TTL);
  s.remove(tok(1).c_str());
  EXPECT_FALSE(s.touch(tok(1).c_str(), 1, TTL));
  EXPECT_TRUE(s.touch(tok(2).c_str(), 1, TTL));
}

TEST(WebSessions, FullTableReplacesTheLongestIdle) {
  WebSessions s;
  for (int i = 0; i < WebSessions::kMax; i++) s.add(tok(i).c_str(), i, TTL);
  s.touch(tok(0).c_str(), 100, TTL);
  s.add(tok(20).c_str(), 101, TTL);
  EXPECT_TRUE(s.touch(tok(0).c_str(), 102, TTL));
  EXPECT_FALSE(s.touch(tok(1).c_str(), 102, TTL));
  EXPECT_TRUE(s.touch(tok(20).c_str(), 102, TTL));
}

TEST(WebSessions, ExpiresAndSurvivesTheMillisWrap) {
  WebSessions s;
  s.add(tok(1).c_str(), 0xFFFFFF00u, TTL);
  EXPECT_TRUE(s.touch(tok(1).c_str(), 0x10, TTL));
  EXPECT_FALSE(s.touch(tok(1).c_str(), 0x10 + TTL + 1, TTL));
}

int main(int argc, char** argv) { ::testing::InitGoogleTest(&argc, argv); return RUN_ALL_TESTS(); }
