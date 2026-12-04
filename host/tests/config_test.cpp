#include "config.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using lanrd::host::Config;
using lanrd::host::ConfigError;
using lanrd::host::EncoderChoice;
using lanrd::host::parseConfigJson;

// The default config.json from PLAN.md 6.1.1 (plus "discovery", D-066).
constexpr const char* kPlanDefault = R"({
  "ffmpeg_path": "ffmpeg",
  "encoder": "auto",
  "output_idx": 0,
  "fps": 60,
  "bitrate_kbps": 20000,
  "intra_refresh_frames": 60,
  "control_port": 9002,
  "input_port": 9001,
  "rtp_port": 5004,
  "pacing_burst": 0,
  "pacing_gap_us": 0,
  "allow_loopback": false,
  "discovery": true,
  "sim_loss_pct": 0,
  "log_level": "info"
}
)";

std::filesystem::path uniqueTempDir() {
    std::random_device rd;
    return std::filesystem::temp_directory_path() / ("lanrd-config-test-" + std::to_string(rd()));
}

std::string readFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

TEST(Config, DefaultsMatchThePlan) {
    EXPECT_EQ(parseConfigJson(kPlanDefault), Config{});
    EXPECT_EQ(lanrd::host::configToJson(Config{}), kPlanDefault);
}

TEST(Config, MissingKeysTakeDefaults) {
    const Config c = parseConfigJson(R"({"fps": 30, "encoder": "nvenc"})");
    EXPECT_EQ(c.fps, 30);
    EXPECT_EQ(c.encoder, EncoderChoice::Nvenc);
    EXPECT_EQ(c.bitrateKbps, 20000);
    EXPECT_EQ(parseConfigJson("{}"), Config{});
}

TEST(Config, RoundTripsNonDefaultValues) {
    Config c;
    c.ffmpegPath = L"C:\\Tools\\FFmpeg Ünï\\ffmpeg.exe";
    c.encoder = EncoderChoice::X264;
    c.fps = 30;
    c.bitrateKbps = 5000;
    c.allowLoopback = true;
    c.simLossPct = 2.5;
    c.logLevel = "debug";
    EXPECT_EQ(parseConfigJson(lanrd::host::configToJson(c)), c);
}

TEST(Config, UnknownKeysAreWarnings) {
    std::vector<std::string> warnings;
    const Config c = parseConfigJson(R"({"fps": 30, "colour": "blue"})", &warnings);
    EXPECT_EQ(c.fps, 30);
    ASSERT_EQ(warnings.size(), 1u);
    EXPECT_NE(warnings[0].find("colour"), std::string::npos);
}

TEST(Config, InvalidValuesThrow) {
    const char* bad[] = {
        "not json",
        "[]",
        R"({"encoder": "hevc"})",
        R"({"fps": "60"})",
        R"({"fps": 0})",
        R"({"fps": 60.5})",
        R"({"bitrate_kbps": 4999})",
        R"({"bitrate_kbps": 50001})",
        R"({"control_port": 0})",
        R"({"control_port": 65536})",
        R"({"rtp_port": 65535})",
        R"({"input_port": 5004})",
        R"({"input_port": 5005})",
        R"({"allow_loopback": 1})",
        R"({"sim_loss_pct": 101})",
        R"({"log_level": "verbose"})",
        R"({"ffmpeg_path": ""})",
        R"({"output_idx": -1})",
    };
    for (const char* text : bad) {
        EXPECT_THROW(parseConfigJson(text), ConfigError) << text;
    }
}

TEST(Config, LoadCreatesDefaultsThenReadsThem) {
    const auto dir = uniqueTempDir();
    const auto file = dir / "nested" / "config.json";

    const auto first = lanrd::host::loadOrCreateConfig(file);
    EXPECT_TRUE(first.created);
    EXPECT_EQ(first.config, Config{});
    EXPECT_EQ(readFile(file), kPlanDefault);

    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << "\xEF\xBB\xBF" << R"({"fps": 30, "extra": 1})";  // With a UTF-8 BOM.
    }
    const auto second = lanrd::host::loadOrCreateConfig(file);
    EXPECT_FALSE(second.created);
    EXPECT_EQ(second.config.fps, 30);
    EXPECT_EQ(second.warnings.size(), 1u);

    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << R"({"fps": 1000})";
    }
    try {
        lanrd::host::loadOrCreateConfig(file);
        FAIL() << "expected ConfigError";
    } catch (const ConfigError& e) {
        EXPECT_NE(std::string(e.what()).find("config.json"), std::string::npos) << e.what();
    }

    std::filesystem::remove_all(dir);
}

}  // namespace
