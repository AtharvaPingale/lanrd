#include "encoder_profiles.h"

#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using lanrd::host::EncoderProfile;
using lanrd::host::EncoderVariant;
using lanrd::host::EncodeSettings;

// Splits a space-separated argument string (no quoting) into a vector, so the expected values
// below can be written exactly as PLAN.md 6.1.2 writes them.
std::vector<std::wstring> words(const std::wstring& s) {
    std::wistringstream in(s);
    std::vector<std::wstring> out;
    std::wstring w;
    while (in >> w) {
        out.push_back(w);
    }
    return out;
}

EncodeSettings defaults1080p() {
    EncodeSettings s;
    s.outputIdx = 0;
    s.fps = 60;
    s.bitrateKbps = 20000;
    s.intraRefreshFrames = 60;
    s.width = 1920;
    s.height = 1080;
    return s;
}

TEST(EncoderProfiles, IntraRefreshMacroblocks) {
    EXPECT_EQ(lanrd::host::intraRefreshMacroblocks(1920, 1080, 60), 136);  // 120 x 68 / 60
    EXPECT_EQ(lanrd::host::intraRefreshMacroblocks(2560, 1440, 60), 240);  // 160 x 90 / 60
    EXPECT_EQ(lanrd::host::intraRefreshMacroblocks(1366, 768, 60), 69);    // ceil(86 x 48 / 60)
    EXPECT_EQ(lanrd::host::intraRefreshMacroblocks(3440, 1440, 60), 323);  // ceil(215 x 90 / 60)
    EXPECT_EQ(lanrd::host::intraRefreshMacroblocks(16, 16, 1), 1);
}

TEST(EncoderProfiles, CommonPrefix) {
    EXPECT_EQ(lanrd::host::commonPrefixArgs(defaults1080p()),
              words(L"-hide_banner -loglevel warning -nostdin -f lavfi -i "
                    L"ddagrab=output_idx=0:framerate=60:draw_mouse=1"));
}

TEST(EncoderProfiles, IntraRefreshVariantsMatchThePlan) {
    const EncodeSettings s = defaults1080p();  // {br}=20000, {vbv}=333, {ir}=60, {mbs}=136
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::Nvenc, EncoderVariant::IntraRefresh, s),
              words(L"-c:v h264_nvenc -preset p1 -tune ull -zerolatency 1 -delay 0 -rc cbr "
                    L"-b:v 20000k -maxrate 20000k -bufsize 333k -bf 0 -g 60 -intra-refresh 1 "
                    L"-profile:v high"));
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::Amf, EncoderVariant::IntraRefresh, s),
              words(L"-c:v h264_amf -usage ultralowlatency -quality speed -rc cbr -b:v 20000k "
                    L"-maxrate 20000k -bufsize 333k -bf 0 -g 600 -intra_refresh_mb 136 "
                    L"-profile:v high"));
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::Qsv, EncoderVariant::IntraRefresh, s),
              words(L"-vf hwmap=derive_device=qsv,format=qsv -c:v h264_qsv -preset veryfast "
                    L"-low_delay_brc 1 -look_ahead 0 -async_depth 1 -b:v 20000k -maxrate 20000k "
                    L"-bufsize 333k -bf 0 -g 600 -int_ref_type vertical -int_ref_cycle_size 60 "
                    L"-profile:v high"));
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::X264, EncoderVariant::IntraRefresh, s),
              words(L"-vf hwdownload,format=bgra -pix_fmt yuv420p -c:v libx264 -preset ultrafast "
                    L"-tune zerolatency -b:v 20000k -maxrate 20000k -bufsize 333k -bf 0 -g 60 "
                    L"-intra-refresh 1 -profile:v high"));
}

TEST(EncoderProfiles, GopVariantsReplaceIntraRefreshWithOneSecondGop) {
    EncodeSettings s = defaults1080p();
    s.fps = 30;  // So -g {fps} is distinguishable from -g {ir}.
    s.bitrateKbps = 10000;
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::Nvenc, EncoderVariant::Gop, s),
              words(L"-c:v h264_nvenc -preset p1 -tune ull -zerolatency 1 -delay 0 -rc cbr "
                    L"-b:v 10000k -maxrate 10000k -bufsize 333k -bf 0 -g 30 -profile:v high"));
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::Amf, EncoderVariant::Gop, s),
              words(L"-c:v h264_amf -usage ultralowlatency -quality speed -rc cbr -b:v 10000k "
                    L"-maxrate 10000k -bufsize 333k -bf 0 -g 30 -profile:v high"));
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::Qsv, EncoderVariant::Gop, s),
              words(L"-vf hwmap=derive_device=qsv,format=qsv -c:v h264_qsv -preset veryfast "
                    L"-low_delay_brc 1 -look_ahead 0 -async_depth 1 -b:v 10000k -maxrate 10000k "
                    L"-bufsize 333k -bf 0 -g 30 -profile:v high"));
    EXPECT_EQ(lanrd::host::encoderArgs(EncoderProfile::X264, EncoderVariant::Gop, s),
              words(L"-vf hwdownload,format=bgra -pix_fmt yuv420p -c:v libx264 -preset ultrafast "
                    L"-tune zerolatency -b:v 10000k -maxrate 10000k -bufsize 333k -bf 0 -g 30 "
                    L"-profile:v high"));
}

TEST(EncoderProfiles, RunSuffixKeepsDataDirWithSpacesAsOneArgument) {
    const auto suffix =
        lanrd::host::runSuffixArgs(L"C:\\Users\\A B\\AppData\\Roaming\\lanrd", 5004);
    const std::vector<std::wstring> expected = {
        L"-an",
        L"-flush_packets",
        L"1",
        L"-max_delay",
        L"0",
        L"-sdp_file",
        L"C:\\Users\\A B\\AppData\\Roaming\\lanrd\\stream.sdp",
        L"-f",
        L"rtp",
        L"rtp://127.0.0.1:5004?pkt_size=1400"};
    EXPECT_EQ(suffix, expected);
}

TEST(EncoderProfiles, FullProbeAndRunArgs) {
    const EncodeSettings s = defaults1080p();
    auto probe = lanrd::host::encoderProbeArgs(EncoderProfile::X264, EncoderVariant::Gop, s);
    ASSERT_GE(probe.size(), 5u);
    EXPECT_EQ(std::vector<std::wstring>(probe.end() - 5, probe.end()),
              words(L"-frames:v 30 -f null -"));
    EXPECT_EQ(probe.front(), L"-hide_banner");

    auto run = lanrd::host::runArgs(EncoderProfile::Nvenc, EncoderVariant::IntraRefresh, s,
                                    L"D:\\data", 6000);
    EXPECT_EQ(run.back(), L"rtp://127.0.0.1:6000?pkt_size=1400");
}

TEST(EncoderProfiles, CaptureProbeMatchesThePlan) {
    EXPECT_EQ(lanrd::host::captureProbeArgs(1, 30),
              words(L"-hide_banner -loglevel warning -nostdin -f lavfi -i "
                    L"ddagrab=output_idx=1:framerate=30 -vf hwdownload,format=bgra -frames:v 1 "
                    L"-f null -"));
}

TEST(EncoderProfiles, Names) {
    EXPECT_EQ(lanrd::host::profileName(EncoderProfile::X264), "x264");
    EXPECT_EQ(lanrd::host::parseProfileName("qsv"), EncoderProfile::Qsv);
    EXPECT_FALSE(lanrd::host::parseProfileName("auto"));
    EXPECT_EQ(lanrd::host::parseVariantName("gop"), EncoderVariant::Gop);
    EXPECT_EQ(lanrd::host::variantName(EncoderVariant::IntraRefresh), "intra_refresh");
}

}  // namespace
