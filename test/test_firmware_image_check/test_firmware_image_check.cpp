// Host tests for the web portal's firmware-upload checks
// (src/helpers/FirmwareImageCheck.h): streamed tag discovery, header and
// merged-image detection, and the flash/confirm decision.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "helpers/FirmwareImageCheck.h"

using namespace FirmwareImageCheck;

namespace {

// A fake image: ESP32 header, filler, then the given NUL-terminated strings.
std::vector<uint8_t> image(uint16_t chip_id, const std::vector<std::string>& strings,
                           size_t filler = 5000) {
  std::vector<uint8_t> img(filler, 0x11);
  img[0] = kImageMagic;
  img[kChipIdOffset] = (uint8_t)(chip_id & 0xFF);
  img[kChipIdOffset + 1] = (uint8_t)(chip_id >> 8);
  for (const std::string& s : strings) {
    img.insert(img.end(), s.begin(), s.end());
    img.push_back(0);
    img.insert(img.end(), 300, 0x22);
  }
  return img;
}

Scan scanInChunks(const std::vector<uint8_t>& img, size_t chunk) {
  Scan s;
  for (size_t off = 0; off < img.size(); off += chunk) {
    const size_t n = std::min(chunk, img.size() - off);
    feed(s, img.data() + off, n);
  }
  return s;
}

const OtaCompat kOwn = {2, 0};

}  // namespace

TEST(FirmwareImageCheck, FindsBothTagsAndSkipsBareSearchLiterals) {
  // Every image also holds the bare literals used for searching; they must not
  // be mistaken for values.
  auto img = image(9, {"ota-compat:", "ota-variant:", "ota-variant:heltec_v4", "ota-compat:2"});
  Scan s = scanInChunks(img, 1436);
  ASSERT_TRUE(s.compat_found);
  EXPECT_EQ(2, s.compat.gen);
  ASSERT_TRUE(s.variant_found);
  EXPECT_STREQ("heltec_v4", s.variant);
  EXPECT_EQ(Verdict::Ok, decide(s, kOwn, "heltec_v4"));
}

TEST(FirmwareImageCheck, TagSplitAcrossChunksIsFoundForEveryChunkSize) {
  auto img = image(9, {"ota-variant:lilygo_tbeam_SX1262", "ota-compat:2+eth"});
  for (size_t chunk : {1u, 2u, 7u, 13u, 64u, 511u, 512u, 513u, 1436u, 5744u}) {
    Scan s = scanInChunks(img, chunk);
    ASSERT_TRUE(s.variant_found) << "chunk " << chunk;
    EXPECT_STREQ("lilygo_tbeam_SX1262", s.variant) << "chunk " << chunk;
    ASSERT_TRUE(s.compat_found) << "chunk " << chunk;
    EXPECT_EQ(OTA_CAP_ETH, s.compat.caps) << "chunk " << chunk;
  }
}

TEST(FirmwareImageCheck, WrongVariantNeedsForce) {
  Scan s = scanInChunks(image(9, {"ota-variant:heltec_v3", "ota-compat:2"}), 1024);
  const Verdict v = decide(s, kOwn, "heltec_v4");
  EXPECT_EQ(Verdict::WrongVariant, v);
  EXPECT_FALSE(mayFlash(v, false));
  EXPECT_TRUE(mayFlash(v, true));
}

TEST(FirmwareImageCheck, UntaggedImageIsUnverifiedAndNeedsForce) {
  Scan s = scanInChunks(image(9, {"MeshCore repeater"}), 1024);
  const Verdict v = decide(s, kOwn, "heltec_v4");
  EXPECT_EQ(Verdict::Unverified, v);
  EXPECT_FALSE(mayFlash(v, false));
  EXPECT_TRUE(mayFlash(v, true));
}

TEST(FirmwareImageCheck, OlderStateFormatOrDroppedEthernetIsIncompatible) {
  Scan old = scanInChunks(image(9, {"ota-variant:heltec_v4", "ota-compat:1"}), 1024);
  EXPECT_EQ(Verdict::IncompatibleState, decide(old, kOwn, "heltec_v4"));
  EXPECT_FALSE(mayFlash(Verdict::IncompatibleState, false));

  const OtaCompat eth_node = {2, OTA_CAP_ETH};
  Scan wifi_only = scanInChunks(image(9, {"ota-variant:thinknode_m7", "ota-compat:2"}), 1024);
  EXPECT_EQ(Verdict::IncompatibleState, decide(wifi_only, eth_node, "thinknode_m7"));
}

TEST(FirmwareImageCheck, NodeWithoutOwnVariantCannotVerify) {
  Scan s = scanInChunks(image(9, {"ota-variant:heltec_v4", "ota-compat:2"}), 1024);
  EXPECT_EQ(Verdict::Unverified, decide(s, kOwn, ""));
}

TEST(FirmwareImageCheck, HeaderChecks) {
  auto img = image(9, {});
  EXPECT_EQ(nullptr, checkHeader(img.data(), img.size(), 9));
  EXPECT_NE(nullptr, checkHeader(img.data(), img.size(), 0));   // classic ESP32 node
  img[0] = 0x1F;                                                 // e.g. a .gz upload
  EXPECT_NE(nullptr, checkHeader(img.data(), img.size(), 9));
  EXPECT_NE(nullptr, checkHeader(img.data(), 8, 9));             // too short
}

// Observe an image the way the server does, chunk by chunk.
Scan observeInChunks(const std::vector<uint8_t>& img, size_t chunk) {
  Scan s;
  for (size_t off = 0; off < img.size(); off += chunk) {
    const size_t n = std::min(chunk, img.size() - off);
    observe(s, img.data() + off, n, off);
  }
  return s;
}

TEST(FirmwareImageCheck, HeaderIsCollectedAcrossTinyFirstChunks) {
  auto img = image(9, {});
  for (size_t chunk : {1u, 3u, 5u, 15u, 16u, 17u, 1436u}) {
    Scan s = observeInChunks(img, chunk);
    ASSERT_TRUE(headerComplete(s)) << "chunk " << chunk;
    EXPECT_EQ(nullptr, checkHeader(s.head, s.head_len, 9)) << "chunk " << chunk;
  }
  Scan shortScan;
  observe(shortScan, img.data(), 10, 0);
  EXPECT_FALSE(headerComplete(shortScan));
}

TEST(FirmwareImageCheck, DetectsMergedImageEvenWhenMagicStraddlesChunks) {
  std::vector<uint8_t> merged(0x11000, 0xFF);
  merged[0] = kImageMagic;
  merged[0x8000] = 0xAA;
  merged[0x8001] = 0x50;
  merged[0x10000] = kImageMagic;
  // 0x8000 / 0x8001 fall in different chunks for chunk size 0x8001 and 2.
  for (size_t chunk : {2u, 1436u, 4096u, 0x8001u}) {
    EXPECT_TRUE(isMergedImage(observeInChunks(merged, chunk))) << "chunk " << chunk;
  }
  std::vector<uint8_t> app(0x11000, 0x33);
  app[0] = kImageMagic;
  EXPECT_FALSE(isMergedImage(observeInChunks(app, 1436)));
  // A plain app that merely holds 0xAA 0x50 at 0x8000 is not a merged image.
  app[0x8000] = 0xAA;
  app[0x8001] = 0x50;
  EXPECT_FALSE(isMergedImage(observeInChunks(app, 1436)));
  // An app shorter than 0x8002 bytes is never mistaken for a merged image.
  std::vector<uint8_t> tiny(0x100, 0xAA);
  EXPECT_FALSE(isMergedImage(observeInChunks(tiny, 64)));
}

TEST(FirmwareImageCheck, VariantWithBoardSuffixIsCompared) {
  Scan s = scanInChunks(image(9, {"ota-variant:heltec_tracker_v2/heltec_tracker_v1_1",
                                  "ota-compat:2"}), 777);
  ASSERT_TRUE(s.variant_found);
  EXPECT_EQ(Verdict::Ok, decide(s, kOwn, "heltec_tracker_v2/heltec_tracker_v1_1"));
  EXPECT_EQ(Verdict::WrongVariant, decide(s, kOwn, "heltec_tracker_v2/heltec_tracker_v2"));
}

TEST(FirmwareImageCheck, RejectsMalformedVariantValues) {
  Scan s = scanInChunks(image(9, {"ota-variant:bad name!", "ota-compat:2"}), 1024);
  EXPECT_FALSE(s.variant_found);
  EXPECT_EQ(Verdict::Unverified, decide(s, kOwn, "heltec_v4"));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
