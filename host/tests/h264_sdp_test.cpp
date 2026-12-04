#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "h264_util.h"
#include "sdp_parse.h"

namespace {

using Bytes = std::vector<std::uint8_t>;
namespace h264 = lanrd::host::h264;

std::vector<Bytes> nals(const Bytes& annexB) {
    std::vector<Bytes> out;
    h264::forEachNal(
        annexB, [&](std::span<const std::uint8_t> n) { out.emplace_back(n.begin(), n.end()); });
    return out;
}

TEST(H264Util, FindsThreeAndFourByteStartCodes) {
    const Bytes d = {0x09, 0, 0, 1, 0x67, 0, 0, 0, 1, 0x68};
    auto sc = h264::findStartCode(d, 0);
    ASSERT_TRUE(sc);
    EXPECT_EQ(sc->pos, 1u);
    EXPECT_EQ(sc->len, 3u);
    sc = h264::findStartCode(d, 4);
    ASSERT_TRUE(sc);
    EXPECT_EQ(sc->pos, 5u);
    EXPECT_EQ(sc->len, 4u);
    EXPECT_FALSE(h264::findStartCode(d, 7));
    EXPECT_FALSE(h264::findStartCode(Bytes{0, 0}, 0));
    EXPECT_FALSE(h264::findStartCode(Bytes{0, 0, 2, 0, 0}, 0));
}

TEST(H264Util, SplitsAnnexBIntoNalUnits) {
    const Bytes d = {0xAA, 0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 4, 5};
    EXPECT_EQ(nals(d), (std::vector<Bytes>{{0x67, 1, 2}, {0x68, 3}, {0x65, 4, 5}}));
    EXPECT_TRUE(nals(Bytes{}).empty());
    EXPECT_TRUE(nals(Bytes{1, 2, 3}).empty());
    EXPECT_TRUE(nals(Bytes{0, 0, 1}).empty());  // Empty NAL units are skipped.
    EXPECT_EQ(h264::nalType(0x65), h264::kNalIdr);
    EXPECT_EQ(h264::nalType(0x7C), h264::kNalFuA);
}

TEST(Base64, Rfc4648Vectors) {
    const std::pair<const char*, const char*> cases[] = {
        {"", ""},
        {"Zg==", "f"},
        {"Zm8=", "fo"},
        {"Zm9v", "foo"},
        {"Zm9vYg==", "foob"},
        {"Zm9vYmE=", "fooba"},
        {"Zm9vYmFy", "foobar"},
        {"Zm9vYg", "foob"},
    };
    for (const auto& [in, out] : cases) {
        const auto d = lanrd::host::decodeBase64(in);
        ASSERT_TRUE(d) << in;
        EXPECT_EQ(std::string(d->begin(), d->end()), out) << in;
    }
    EXPECT_FALSE(lanrd::host::decodeBase64("Zm9v!"));
    EXPECT_FALSE(lanrd::host::decodeBase64("Z"));
    EXPECT_FALSE(lanrd::host::decodeBase64("Zm 9v"));
}

// The shape of the SDP file FFmpeg writes for -f rtp with H.264.
const char* kFfmpegSdp =
    "v=0\r\n"
    "o=- 0 0 IN IP4 127.0.0.1\r\n"
    "s=No Name\r\n"
    "c=IN IP4 127.0.0.1\r\n"
    "t=0 0\r\n"
    "a=tool:libavformat 61.7.100\r\n"
    "m=video 5004 RTP/AVP 96\r\n"
    "a=rtpmap:96 H264/90000\r\n"
    "a=fmtp:96 packetization-mode=1; "
    "sprop-parameter-sets=Z2QAKqwsaoHgCJ+WbgICAoAAAAMAgAAAHkI=,aO48sA==; "
    "profile-level-id=64002A\r\n";

TEST(SdpParse, ReadsSpropParameterSets) {
    const auto sets = lanrd::host::parseSpropParameterSets(kFfmpegSdp);
    ASSERT_TRUE(sets);
    ASSERT_EQ(sets->size(), 2u);
    EXPECT_EQ(h264::nalType((*sets)[0][0]), h264::kNalSps);
    EXPECT_EQ((*sets)[0].size(), 26u);
    EXPECT_EQ((*sets)[1], (Bytes{0x68, 0xEE, 0x3C, 0xB0}));
}

TEST(SdpParse, ValueAtTheEndOfTheLineAndMissingOrBadValues) {
    const auto last =
        lanrd::host::parseSpropParameterSets("a=fmtp:96 sprop-parameter-sets=Z2Q=,aO4=\n");
    ASSERT_TRUE(last);
    EXPECT_EQ(last->size(), 2u);
    EXPECT_FALSE(lanrd::host::parseSpropParameterSets("a=fmtp:96 packetization-mode=1\r\n"));
    EXPECT_FALSE(lanrd::host::parseSpropParameterSets("a=rtpmap:96 sprop-parameter-sets=Z2Q=\r\n"));
    EXPECT_FALSE(
        lanrd::host::parseSpropParameterSets("a=fmtp:96 sprop-parameter-sets=Z2Q=,!!\r\n"));
    EXPECT_FALSE(lanrd::host::parseSpropParameterSets("a=fmtp:96 sprop-parameter-sets=Z2Q=,\r\n"));
    EXPECT_FALSE(lanrd::host::parseSpropParameterSets(""));
}

TEST(SdpParse, ReadsTheFile) {
    const auto path =
        std::filesystem::temp_directory_path() /
        ("lanrd-sdp-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + ".sdp");
    {
        std::ofstream(path, std::ios::binary) << kFfmpegSdp;
    }
    const auto sets = lanrd::host::readSpropParameterSets(path);
    std::filesystem::remove(path);
    ASSERT_TRUE(sets);
    EXPECT_EQ(sets->size(), 2u);
    EXPECT_FALSE(lanrd::host::readSpropParameterSets(path));  // Gone now.
}

}  // namespace
