#include "probe_command.h"

#include <algorithm>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace {

using lanrd::host::EncoderProfile;
using lanrd::host::EncoderVariant;
using lanrd::host::ProcessResult;

bool contains(const std::vector<std::wstring>& args, const std::wstring& item) {
    return std::find(args.begin(), args.end(), item) != args.end();
}

// A fake FFmpeg: capture works unless told otherwise; an encoder "works" if its codec name and
// variant are in the allowed list.
struct FakeFfmpeg {
    bool captureWorks = true;
    std::vector<std::pair<std::wstring, EncoderVariant>> working;
    std::vector<std::vector<std::wstring>> calls;

    ProcessResult operator()(const std::wstring&, const std::vector<std::wstring>& args,
                             std::chrono::milliseconds) {
        calls.push_back(args);
        ProcessResult r;
        r.started = true;
        const bool isCapture = contains(args, L"1") && !contains(args, L"-c:v");
        if (isCapture) {
            r.exitCode = captureWorks ? 0 : 1;
            r.output = captureWorks ? "" : "[ddagrab] Failed to duplicate output\n";
            return r;
        }
        const EncoderVariant variant = contains(args, L"-intra-refresh") ||
                                               contains(args, L"-intra_refresh_mb") ||
                                               contains(args, L"-int_ref_type")
                                           ? EncoderVariant::IntraRefresh
                                           : EncoderVariant::Gop;
        for (const auto& [codec, v] : working) {
            if (contains(args, codec) && v == variant) {
                r.exitCode = 0;
                return r;
            }
        }
        r.exitCode = 0xFFFFFFEA;  // FFmpeg's AVERROR(EINVAL) exit code
        r.output =
            "\n[h264_x @ 0000] Unrecognized option 'foo'\nError opening encoder\nmore\nlines\n";
        return r;
    }
};

lanrd::host::ProcessRunner runnerFor(FakeFfmpeg& fake) {
    return [&fake](const std::wstring& p, const std::vector<std::wstring>& a,
                   std::chrono::milliseconds t) { return fake(p, a, t); };
}

TEST(ProbeCommand, CaptureFailureStopsBeforeEncoders) {
    FakeFfmpeg fake;
    fake.captureWorks = false;
    const auto report = lanrd::host::runProbe(L"ffmpeg.exe", {}, runnerFor(fake));
    EXPECT_FALSE(report.capture.ok);
    EXPECT_NE(report.capture.error.find("ddagrab"), std::string::npos);
    EXPECT_TRUE(report.profiles.empty());
    EXPECT_FALSE(report.autoChoice);
    EXPECT_EQ(fake.calls.size(), 1u);
}

TEST(ProbeCommand, TestsBothVariantsOfEveryProfileInAutoOrder) {
    FakeFfmpeg fake;
    const auto report = lanrd::host::runProbe(L"ffmpeg.exe", {}, runnerFor(fake));
    ASSERT_EQ(report.profiles.size(), 4u);
    EXPECT_EQ(fake.calls.size(), 1u + 8u);
    EXPECT_EQ(report.profiles[0].profile, EncoderProfile::Nvenc);
    EXPECT_EQ(report.profiles[3].profile, EncoderProfile::X264);
    EXPECT_FALSE(report.autoChoice);
    // The error excerpt skips blank lines and keeps at most three lines.
    EXPECT_EQ(report.profiles[0].gop.error,
              "[h264_x @ 0000] Unrecognized option 'foo' | Error opening encoder | more");
}

TEST(ProbeCommand, AutoPrefersTheFirstWorkingProfileAndItsIntraRefreshVariant) {
    FakeFfmpeg fake;
    fake.working = {{L"h264_amf", EncoderVariant::Gop},
                    {L"h264_qsv", EncoderVariant::IntraRefresh},
                    {L"h264_qsv", EncoderVariant::Gop}};
    auto report = lanrd::host::runProbe(L"ffmpeg.exe", {}, runnerFor(fake));
    ASSERT_TRUE(report.autoChoice);
    EXPECT_EQ(report.autoChoice->profile, EncoderProfile::Amf);  // amf comes before qsv
    EXPECT_EQ(report.autoChoice->variant, EncoderVariant::Gop);

    fake = FakeFfmpeg{};
    fake.working = {{L"libx264", EncoderVariant::Gop}, {L"libx264", EncoderVariant::IntraRefresh}};
    report = lanrd::host::runProbe(L"ffmpeg.exe", {}, runnerFor(fake));
    ASSERT_TRUE(report.autoChoice);
    EXPECT_EQ(report.autoChoice->profile, EncoderProfile::X264);
    EXPECT_EQ(report.autoChoice->variant, EncoderVariant::IntraRefresh);
}

TEST(ProbeCommand, JsonRecordsEveryVariantAndTheAutoChoice) {
    FakeFfmpeg fake;
    fake.working = {{L"h264_nvenc", EncoderVariant::IntraRefresh}};
    const auto report = lanrd::host::runProbe(L"C:\\ff\\ffmpeg.exe", {}, runnerFor(fake));
    const auto j =
        nlohmann::json::parse(lanrd::host::probeReportToJson(report, L"C:\\ff\\ffmpeg.exe"));

    EXPECT_EQ(j["ffmpeg"], "C:\\ff\\ffmpeg.exe");
    EXPECT_TRUE(j["capture"]["ok"].get<bool>());
    ASSERT_EQ(j["profiles"].size(), 4u);
    EXPECT_EQ(j["profiles"][0]["profile"], "nvenc");
    EXPECT_TRUE(j["profiles"][0]["intra_refresh"]["ok"].get<bool>());
    EXPECT_FALSE(j["profiles"][0]["gop"]["ok"].get<bool>());
    EXPECT_TRUE(j["profiles"][0]["gop"].contains("error"));
    EXPECT_EQ(j["auto"]["profile"], "nvenc");
    EXPECT_EQ(j["auto"]["variant"], "intra_refresh");
    EXPECT_TRUE(j["generated_at"].get<std::string>().ends_with("Z"));
}

TEST(ProbeCommand, LaunchFailureAndTimeoutAreReported) {
    const auto report = lanrd::host::runProbe(
        L"ffmpeg.exe", {}, [](const std::wstring&, const std::vector<std::wstring>&, auto) {
            ProcessResult r;
            r.launchError = L"CreateProcessW failed";
            return r;
        });
    EXPECT_FALSE(report.capture.ok);
    EXPECT_EQ(report.capture.error, "CreateProcessW failed");

    const auto slow = lanrd::host::runProbe(
        L"ffmpeg.exe", {}, [](const std::wstring&, const std::vector<std::wstring>&, auto) {
            ProcessResult r;
            r.started = true;
            r.timedOut = true;
            return r;
        });
    EXPECT_TRUE(slow.capture.timedOut);
    EXPECT_NE(slow.capture.error.find("timed out"), std::string::npos);
    EXPECT_NE(lanrd::host::formatProbeReport(slow).find("TIMEOUT"), std::string::npos);
}

TEST(ChooseEncoder, AutoAndNamedProfilesFromProbeJson) {
    using lanrd::host::chooseEncoder;
    using lanrd::host::EncoderChoice;
    using lanrd::host::EncoderProfile;
    using lanrd::host::EncoderVariant;
    const std::string json = R"({
      "auto": {"profile": "nvenc", "variant": "intra_refresh"},
      "profiles": [
        {"profile": "nvenc", "intra_refresh": {"ok": true}, "gop": {"ok": true}},
        {"profile": "amf", "intra_refresh": {"ok": false}, "gop": {"ok": true}},
        {"profile": "qsv", "intra_refresh": {"ok": false}, "gop": {"ok": false}}
      ]})";
    std::string error;
    auto c = chooseEncoder(json, EncoderChoice::Auto, error);
    ASSERT_TRUE(c) << error;
    EXPECT_EQ(c->profile, EncoderProfile::Nvenc);
    EXPECT_EQ(c->variant, EncoderVariant::IntraRefresh);

    c = chooseEncoder(json, EncoderChoice::Amf, error);
    ASSERT_TRUE(c) << error;
    EXPECT_EQ(c->profile, EncoderProfile::Amf);
    EXPECT_EQ(c->variant, EncoderVariant::Gop);

    EXPECT_FALSE(chooseEncoder(json, EncoderChoice::Qsv, error));
    EXPECT_NE(error.find("qsv"), std::string::npos);
    EXPECT_FALSE(chooseEncoder(json, EncoderChoice::X264, error));  // Not probed.

    EXPECT_FALSE(chooseEncoder(R"({"auto": null, "profiles": []})", EncoderChoice::Auto, error));
    EXPECT_FALSE(chooseEncoder(R"({"auto": {"profile": "vp9", "variant": "gop"}})",
                               EncoderChoice::Auto, error));
    EXPECT_FALSE(chooseEncoder("not json", EncoderChoice::Auto, error));
    EXPECT_FALSE(chooseEncoder("[1, 2]", EncoderChoice::Auto, error));
}

TEST(FallbackEncoders, ListsTheOtherWorkingVariantsInAutoOrder) {
    using lanrd::host::EncoderProfile;
    using lanrd::host::EncoderVariant;
    const char* json = R"({"profiles": [
        {"profile": "x264", "intra_refresh": {"ok": true}, "gop": {"ok": true}},
        {"profile": "nvenc", "intra_refresh": {"ok": false}, "gop": {"ok": true}},
        {"profile": "amf", "intra_refresh": {"ok": true}, "gop": {"ok": false}}]})";
    const auto others =
        lanrd::host::fallbackEncoders(json, {EncoderProfile::Amf, EncoderVariant::IntraRefresh});
    ASSERT_EQ(others.size(), 3u);
    EXPECT_EQ(others[0].profile, EncoderProfile::Nvenc);
    EXPECT_EQ(others[0].variant, EncoderVariant::Gop);
    EXPECT_EQ(others[1].profile, EncoderProfile::X264);
    EXPECT_EQ(others[1].variant, EncoderVariant::IntraRefresh);
    EXPECT_EQ(others[2].variant, EncoderVariant::Gop);
    EXPECT_TRUE(lanrd::host::fallbackEncoders("not json", others[0]).empty());
}

// The probe.json this build writes is read back by chooseEncoder.
TEST(ChooseEncoder, ReadsWhatProbeWrites) {
    lanrd::host::ProbeReport report;
    report.capture.ok = true;
    lanrd::host::ProfileProbe x264;
    x264.profile = lanrd::host::EncoderProfile::X264;
    x264.gop.ok = true;
    report.profiles.push_back(x264);
    report.autoChoice = lanrd::host::ProbeReport::Choice{lanrd::host::EncoderProfile::X264,
                                                         lanrd::host::EncoderVariant::Gop};
    const std::string json = lanrd::host::probeReportToJson(report, L"ffmpeg");
    std::string error;
    auto c = lanrd::host::chooseEncoder(json, lanrd::host::EncoderChoice::Auto, error);
    ASSERT_TRUE(c) << error;
    EXPECT_EQ(c->variant, lanrd::host::EncoderVariant::Gop);
    c = lanrd::host::chooseEncoder(json, lanrd::host::EncoderChoice::X264, error);
    ASSERT_TRUE(c) << error;
    EXPECT_EQ(c->profile, lanrd::host::EncoderProfile::X264);
}

}  // namespace
