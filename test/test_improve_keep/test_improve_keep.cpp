// src/helpers/ImproveKeep.h: what the owner decided about the proposals of the Improve view.
#include <gtest/gtest.h>
#include <string>
#include "helpers/ImproveKeep.h"

using namespace ImproveKeep;

static std::string text(const Store& s) { char b[1400]; return s.json(b, sizeof(b)) ? b : "(too long)"; }

TEST(ImproveKeep, PinAndUndoneAreListedAndReplaced) {
  Store s; s.clear();
  EXPECT_EQ("[]", text(s));
  EXPECT_TRUE(s.apply("uns 1", 1000));
  EXPECT_TRUE(s.apply("txd 2 0.5 7 4711", 2000));
  EXPECT_EQ("[[\"uns\",1,1000,\"\",0,0],[\"txd\",2,2000,\"0.5\",7,4711]]", text(s));
  EXPECT_TRUE(s.apply("txd 1", 3000));              // the same proposal has one entry only
  EXPECT_EQ(2, s.count());
  EXPECT_EQ("[[\"uns\",1,1000,\"\",0,0],[\"txd\",1,3000,\"\",0,0]]", text(s));
  EXPECT_TRUE(s.apply("uns 0", 4000));
  EXPECT_TRUE(s.apply("never 0", 4000));            // removing what is not there is no fault
  EXPECT_EQ("[[\"txd\",1,3000,\"\",0,0]]", text(s));
  EXPECT_TRUE(s.ok());
}

TEST(ImproveKeep, RefusesWhatCouldBreakTheJson) {
  Store s; s.clear();
  for (const char* bad : {"", "txd", "txd 3", "TXD 1", "tx\"d 1", "txd 2 a\"b", "txd 2 <b>", "toolongname 1", "txd 2 valuethatistoolong",
                          "txd 2 0.5 256", "txd 2 0.5 1 65536", "txd 1 0.5 1 1 and a very long tail that nobody sends to the node at all"})
    EXPECT_FALSE(s.apply(bad, 1)) << bad;
  EXPECT_EQ(0, s.count());
}

TEST(ImproveKeep, FullListGivesUpTheOldestUndoneButNoPin) {
  Store s; s.clear();
  char a[32];
  for (int i = 0; i < kMax; i++) { snprintf(a, sizeof(a), "p%d %d x", i, i < 2 ? 2 : 1); EXPECT_TRUE(s.apply(a, 100 + i)); }
  EXPECT_TRUE(s.apply("new 1", 999));               // p0, the oldest undone one, made room
  EXPECT_EQ(kMax, s.count());
  EXPECT_EQ(std::string::npos, text(s).find("\"p0\""));
  EXPECT_NE(std::string::npos, text(s).find("\"p1\""));
  EXPECT_TRUE(s.apply("more 1", 999));              // p1 goes
  EXPECT_FALSE(s.apply("toomany 1", 999));          // only pins left: nothing is thrown out
  EXPECT_LT(text(s).size(), (size_t)1400);
}

TEST(ImproveKeep, AFileThatIsNotOursIsDropped) {
  Store s; memset(&s, 0xA5, sizeof(s));
  EXPECT_FALSE(s.ok());
  s.clear(); EXPECT_TRUE(s.ok());
  s.apply("txd 1", 1); s.e[0].id[0] = '"';
  EXPECT_FALSE(s.ok());
  char small[20]; s.clear(); s.apply("txd 2 0.5 1 1", 1);
  EXPECT_EQ((size_t)0, s.json(small, sizeof(small)));   // never a cut-off list
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
