#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lanrd::host {

enum class EncoderProfile {
    Nvenc,
    Amf,
    Qsv,
    X264,
};

// The order `auto` tries profiles in (PLAN.md 6.1.2).
inline constexpr std::array<EncoderProfile, 4> kAutoProfileOrder = {
    EncoderProfile::Nvenc, EncoderProfile::Amf, EncoderProfile::Qsv, EncoderProfile::X264};

enum class EncoderVariant {
    IntraRefresh,  // Periodic intra refresh, no periodic IDRs.
    Gop,           // Fallback: the intra-refresh options replaced with -g {fps}.
};

std::string_view profileName(EncoderProfile profile);  // "nvenc", "amf", "qsv", "x264"
std::string_view variantName(EncoderVariant variant);  // "intra_refresh", "gop"
std::optional<EncoderProfile> parseProfileName(std::string_view name);
std::optional<EncoderVariant> parseVariantName(std::string_view name);

struct EncodeSettings {
    int outputIdx = 0;
    int fps = 60;
    int bitrateKbps = 20000;
    int intraRefreshFrames = 60;
    int width = 1920;  // Captured output size; used for AMF's {mbs}.
    int height = 1080;
};

// {mbs} = ceil(ceil(w/16) * ceil(h/16) / ir): macroblocks refreshed per frame so that a full
// refresh takes `ir` frames.
int intraRefreshMacroblocks(int width, int height, int intraRefreshFrames);

// -hide_banner -loglevel warning -nostdin -f lavfi -i
// ddagrab=output_idx=...:framerate=...:draw_mouse=1
std::vector<std::wstring> commonPrefixArgs(const EncodeSettings& s);

// The profile-specific encoder options from the table in PLAN.md 6.1.2.
std::vector<std::wstring> encoderArgs(EncoderProfile profile, EncoderVariant variant,
                                      const EncodeSettings& s);

// -an -flush_packets 1 -max_delay 0 -sdp_file {data_dir}\stream.sdp -f rtp
// rtp://127.0.0.1:{port}?pkt_size=1400
std::vector<std::wstring> runSuffixArgs(const std::filesystem::path& dataDir,
                                        std::uint16_t rtpPort);

// -frames:v 30 -f null -   (replaces the run suffix when probing an encoder)
std::vector<std::wstring> encoderProbeSuffixArgs();

// Prefix + encoder + run suffix: the full argument list for `run`.
std::vector<std::wstring> runArgs(EncoderProfile profile, EncoderVariant variant,
                                  const EncodeSettings& s, const std::filesystem::path& dataDir,
                                  std::uint16_t rtpPort);

// Prefix + encoder + probe suffix: the full argument list for probing one encoder variant.
std::vector<std::wstring> encoderProbeArgs(EncoderProfile profile, EncoderVariant variant,
                                           const EncodeSettings& s);

// The capture probe (no encoding): one frame from ddagrab, downloaded to system memory.
std::vector<std::wstring> captureProbeArgs(int outputIdx, int fps);

}  // namespace lanrd::host
