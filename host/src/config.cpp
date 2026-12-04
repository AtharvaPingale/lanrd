#include "config.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>

#include <nlohmann/json.hpp>

#include "utf.h"

namespace lanrd::host {
namespace {

using json = nlohmann::json;
using ordered_json = nlohmann::ordered_json;

constexpr std::array<std::string_view, 15> kKnownKeys = {
    "ffmpeg_path",          "encoder",        "output_idx", "fps",          "bitrate_kbps",
    "intra_refresh_frames", "control_port",   "input_port", "rtp_port",     "pacing_burst",
    "pacing_gap_us",        "allow_loopback", "discovery",  "sim_loss_pct", "log_level",
};

constexpr std::array<std::string_view, 7> kLogLevels = {"trace", "debug",    "info", "warn",
                                                        "error", "critical", "off"};

const json* find(const json& obj, const char* key) {
    const auto it = obj.find(key);
    return it == obj.end() ? nullptr : &*it;
}

int getInt(const json& obj, const char* key, int fallback, int lo, int hi) {
    const json* v = find(obj, key);
    if (v == nullptr) {
        return fallback;
    }
    if (!v->is_number_integer()) {
        throw ConfigError(std::format("'{}' must be an integer", key));
    }
    const long long value = v->is_number_unsigned()
                                ? static_cast<long long>(std::min<unsigned long long>(
                                      v->get<unsigned long long>(), LLONG_MAX))
                                : v->get<long long>();
    if (value < lo || value > hi) {
        throw ConfigError(
            std::format("'{}' must be between {} and {} (got {})", key, lo, hi, value));
    }
    return static_cast<int>(value);
}

std::uint16_t getPort(const json& obj, const char* key, std::uint16_t fallback, int hi = 65535) {
    return static_cast<std::uint16_t>(getInt(obj, key, fallback, 1, hi));
}

bool getBool(const json& obj, const char* key, bool fallback) {
    const json* v = find(obj, key);
    if (v == nullptr) {
        return fallback;
    }
    if (!v->is_boolean()) {
        throw ConfigError(std::format("'{}' must be true or false", key));
    }
    return v->get<bool>();
}

std::string getString(const json& obj, const char* key, std::string fallback) {
    const json* v = find(obj, key);
    if (v == nullptr) {
        return fallback;
    }
    if (!v->is_string()) {
        throw ConfigError(std::format("'{}' must be a string", key));
    }
    return v->get<std::string>();
}

double getNumber(const json& obj, const char* key, double fallback, double lo, double hi) {
    const json* v = find(obj, key);
    if (v == nullptr) {
        return fallback;
    }
    if (!v->is_number()) {
        throw ConfigError(std::format("'{}' must be a number", key));
    }
    const double value = v->get<double>();
    if (!(value >= lo && value <= hi)) {
        throw ConfigError(std::format("'{}' must be between {} and {}", key, lo, hi));
    }
    return value;
}

}  // namespace

std::string_view encoderChoiceName(EncoderChoice choice) {
    switch (choice) {
        case EncoderChoice::Auto:
            return "auto";
        case EncoderChoice::Nvenc:
            return "nvenc";
        case EncoderChoice::Amf:
            return "amf";
        case EncoderChoice::Qsv:
            return "qsv";
        case EncoderChoice::X264:
            return "x264";
    }
    return "auto";
}

std::optional<EncoderChoice> parseEncoderChoice(std::string_view name) {
    for (EncoderChoice c : {EncoderChoice::Auto, EncoderChoice::Nvenc, EncoderChoice::Amf,
                            EncoderChoice::Qsv, EncoderChoice::X264}) {
        if (encoderChoiceName(c) == name) {
            return c;
        }
    }
    return std::nullopt;
}

Config parseConfigJson(std::string_view text, std::vector<std::string>* warnings) {
    json obj;
    try {
        obj = json::parse(text.begin(), text.end());
    } catch (const json::parse_error& e) {
        throw ConfigError(std::string("invalid JSON: ") + e.what());
    }
    if (!obj.is_object()) {
        throw ConfigError("the top level must be a JSON object");
    }

    if (warnings != nullptr) {
        for (const auto& item : obj.items()) {
            if (std::find(kKnownKeys.begin(), kKnownKeys.end(), item.key()) == kKnownKeys.end()) {
                warnings->push_back(std::format("unknown key '{}' ignored", item.key()));
            }
        }
    }

    const Config d;
    Config c;

    const std::string ffmpeg = getString(obj, "ffmpeg_path", toUtf8(d.ffmpegPath));
    if (ffmpeg.empty()) {
        throw ConfigError("'ffmpeg_path' must not be empty");
    }
    try {
        c.ffmpegPath = fromUtf8(ffmpeg);
    } catch (const std::invalid_argument&) {
        throw ConfigError("'ffmpeg_path' is not valid UTF-8");
    }

    const std::string encoder =
        getString(obj, "encoder", std::string(encoderChoiceName(d.encoder)));
    const auto choice = parseEncoderChoice(encoder);
    if (!choice) {
        throw ConfigError(std::format(
            "'encoder' must be one of auto, nvenc, amf, qsv, x264 (got '{}')", encoder));
    }
    c.encoder = *choice;

    c.outputIdx = getInt(obj, "output_idx", d.outputIdx, 0, 15);
    c.fps = getInt(obj, "fps", d.fps, 1, 240);
    c.bitrateKbps = getInt(obj, "bitrate_kbps", d.bitrateKbps, 5000, 50000);  // PLAN.md section 1
    c.intraRefreshFrames = getInt(obj, "intra_refresh_frames", d.intraRefreshFrames, 1, 600);
    c.controlPort = getPort(obj, "control_port", d.controlPort);
    c.inputPort = getPort(obj, "input_port", d.inputPort);
    c.rtpPort = getPort(obj, "rtp_port", d.rtpPort, 65534);  // RTCP uses rtp_port + 1.
    c.pacingBurst = getInt(obj, "pacing_burst", d.pacingBurst, 0, 10000);
    c.pacingGapUs = getInt(obj, "pacing_gap_us", d.pacingGapUs, 0, 100000);
    c.allowLoopback = getBool(obj, "allow_loopback", d.allowLoopback);
    c.discovery = getBool(obj, "discovery", d.discovery);
    c.simLossPct = getNumber(obj, "sim_loss_pct", d.simLossPct, 0.0, 100.0);

    c.logLevel = getString(obj, "log_level", d.logLevel);
    if (std::find(kLogLevels.begin(), kLogLevels.end(), c.logLevel) == kLogLevels.end()) {
        throw ConfigError(std::format(
            "'log_level' must be one of trace, debug, info, warn, error, critical, off (got '{}')",
            c.logLevel));
    }

    // The input socket binds 0.0.0.0:input_port; the RTP and RTCP sockets bind 127.0.0.1 on
    // rtp_port and rtp_port + 1. On Windows these conflict if the numbers overlap.
    if (c.inputPort == c.rtpPort || c.inputPort == c.rtpPort + 1) {
        throw ConfigError(std::format("'input_port' ({}) must differ from 'rtp_port' ({}) and {}",
                                      c.inputPort, c.rtpPort, c.rtpPort + 1));
    }
    return c;
}

std::string configToJson(const Config& c) {
    ordered_json j;
    j["ffmpeg_path"] = toUtf8(c.ffmpegPath);
    j["encoder"] = std::string(encoderChoiceName(c.encoder));
    j["output_idx"] = c.outputIdx;
    j["fps"] = c.fps;
    j["bitrate_kbps"] = c.bitrateKbps;
    j["intra_refresh_frames"] = c.intraRefreshFrames;
    j["control_port"] = c.controlPort;
    j["input_port"] = c.inputPort;
    j["rtp_port"] = c.rtpPort;
    j["pacing_burst"] = c.pacingBurst;
    j["pacing_gap_us"] = c.pacingGapUs;
    j["allow_loopback"] = c.allowLoopback;
    j["discovery"] = c.discovery;
    if (c.simLossPct == std::floor(c.simLossPct)) {
        j["sim_loss_pct"] = static_cast<int>(c.simLossPct);
    } else {
        j["sim_loss_pct"] = c.simLossPct;
    }
    j["log_level"] = c.logLevel;
    return j.dump(2) + "\n";
}

LoadedConfig loadOrCreateConfig(const std::filesystem::path& file) {
    LoadedConfig result;
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) {
        if (file.has_parent_path()) {
            std::filesystem::create_directories(file.parent_path(), ec);
            if (ec) {
                throw ConfigError("cannot create " + toUtf8(file.parent_path().wstring()) + ": " +
                                  ec.message());
            }
        }
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << configToJson(result.config);
        if (!out) {
            throw ConfigError("cannot write " + toUtf8(file.wstring()));
        }
        result.created = true;
        return result;
    }

    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw ConfigError("cannot read " + toUtf8(file.wstring()));
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.erase(0, 3);  // Notepad may add a UTF-8 BOM.
    }
    try {
        result.config = parseConfigJson(text, &result.warnings);
    } catch (const ConfigError& e) {
        throw ConfigError(toUtf8(file.wstring()) + ": " + e.what());
    }
    return result;
}

std::filesystem::path defaultDataDir() {
    wchar_t buffer[MAX_PATH * 2];
    const DWORD n =
        ::GetEnvironmentVariableW(L"APPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
    if (n == 0 || n >= std::size(buffer)) {
        throw ConfigError("APPDATA is not set; pass --data-dir <path>");
    }
    return std::filesystem::path(std::wstring(buffer, n)) / L"lanrd";
}

}  // namespace lanrd::host
