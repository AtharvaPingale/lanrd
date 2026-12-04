#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace lanrd::host {

enum class EncoderChoice {
    Auto,
    Nvenc,
    Amf,
    Qsv,
    X264,
};

std::string_view encoderChoiceName(EncoderChoice choice);
std::optional<EncoderChoice> parseEncoderChoice(std::string_view name);

// config.json (PLAN.md 6.1.1). Defaults match the plan's default file.
struct Config {
    std::wstring ffmpegPath = L"ffmpeg";
    EncoderChoice encoder = EncoderChoice::Auto;
    int outputIdx = 0;
    int fps = 60;
    int bitrateKbps = 20000;
    int intraRefreshFrames = 60;
    std::uint16_t controlPort = 9002;
    std::uint16_t inputPort = 9001;
    std::uint16_t rtpPort = 5004;
    int pacingBurst = 0;
    int pacingGapUs = 0;
    bool allowLoopback = false;
    bool discovery = true;  // Announce the host on the LAN (mDNS) so the phone can find it.
    double simLossPct = 0.0;
    std::string logLevel = "info";

    bool operator==(const Config&) const = default;
};

// Invalid JSON, a wrong type, or an out-of-range value. Config errors stop startup
// (exceptions are allowed during startup and config, PLAN.md section 8).
class ConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Parses config.json text. Missing keys take their default; unknown keys are reported in
// *warnings (if given) and otherwise ignored. Throws ConfigError.
Config parseConfigJson(std::string_view json, std::vector<std::string>* warnings = nullptr);

// Pretty-printed JSON with keys in the plan's order, ending in a newline.
std::string configToJson(const Config& config);

struct LoadedConfig {
    Config config;
    bool created = false;  // The file didn't exist and was written with defaults.
    std::vector<std::string> warnings;
};

// Reads `file`, or creates it (and its directory) with defaults if it doesn't exist.
LoadedConfig loadOrCreateConfig(const std::filesystem::path& file);

// %APPDATA%\lanrd. Throws ConfigError if APPDATA isn't set.
std::filesystem::path defaultDataDir();

}  // namespace lanrd::host
