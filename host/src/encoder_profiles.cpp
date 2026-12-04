#include "encoder_profiles.h"

#include <stdexcept>

namespace lanrd::host {
namespace {

std::wstring num(long long v) {
    return std::to_wstring(v);
}

std::wstring kbits(long long v) {
    return std::to_wstring(v) + L"k";
}

void append(std::vector<std::wstring>& out, std::initializer_list<std::wstring> items) {
    out.insert(out.end(), items.begin(), items.end());
}

void append(std::vector<std::wstring>& out, const std::vector<std::wstring>& items) {
    out.insert(out.end(), items.begin(), items.end());
}

// Rate control shared by every profile: CBR at {br} with a one-frame VBV ({vbv} = br / fps).
std::vector<std::wstring> rateArgs(const EncodeSettings& s) {
    const int vbv = s.bitrateKbps / s.fps;
    return {L"-b:v",     kbits(s.bitrateKbps), L"-maxrate", kbits(s.bitrateKbps),
            L"-bufsize", kbits(vbv),           L"-bf",      L"0"};
}

}  // namespace

std::string_view profileName(EncoderProfile profile) {
    switch (profile) {
        case EncoderProfile::Nvenc:
            return "nvenc";
        case EncoderProfile::Amf:
            return "amf";
        case EncoderProfile::Qsv:
            return "qsv";
        case EncoderProfile::X264:
            return "x264";
    }
    return "?";
}

std::string_view variantName(EncoderVariant variant) {
    return variant == EncoderVariant::IntraRefresh ? "intra_refresh" : "gop";
}

std::optional<EncoderProfile> parseProfileName(std::string_view name) {
    for (EncoderProfile p : kAutoProfileOrder) {
        if (profileName(p) == name) {
            return p;
        }
    }
    return std::nullopt;
}

std::optional<EncoderVariant> parseVariantName(std::string_view name) {
    if (name == "intra_refresh") {
        return EncoderVariant::IntraRefresh;
    }
    if (name == "gop") {
        return EncoderVariant::Gop;
    }
    return std::nullopt;
}

int intraRefreshMacroblocks(int width, int height, int intraRefreshFrames) {
    if (width <= 0 || height <= 0 || intraRefreshFrames <= 0) {
        throw std::invalid_argument("intraRefreshMacroblocks: non-positive argument");
    }
    const long long mbW = (width + 15) / 16;
    const long long mbH = (height + 15) / 16;
    const long long total = mbW * mbH;
    return static_cast<int>((total + intraRefreshFrames - 1) / intraRefreshFrames);
}

std::vector<std::wstring> commonPrefixArgs(const EncodeSettings& s) {
    return {
        L"-hide_banner",
        L"-loglevel",
        L"warning",
        L"-nostdin",
        L"-f",
        L"lavfi",
        L"-i",
        L"ddagrab=output_idx=" + num(s.outputIdx) + L":framerate=" + num(s.fps) + L":draw_mouse=1"};
}

std::vector<std::wstring> encoderArgs(EncoderProfile profile, EncoderVariant variant,
                                      const EncodeSettings& s) {
    std::vector<std::wstring> out;
    std::vector<std::wstring> intraRefresh;  // Replaced by -g {fps} in the GOP variant.

    switch (profile) {
        case EncoderProfile::Nvenc:
            append(out, {L"-c:v", L"h264_nvenc", L"-preset", L"p1", L"-tune", L"ull",
                         L"-zerolatency", L"1", L"-delay", L"0", L"-rc", L"cbr"});
            intraRefresh = {L"-g", num(s.intraRefreshFrames), L"-intra-refresh", L"1"};
            break;
        case EncoderProfile::Amf:
            append(out, {L"-c:v", L"h264_amf", L"-usage", L"ultralowlatency", L"-quality", L"speed",
                         L"-rc", L"cbr"});
            intraRefresh = {L"-g", L"600", L"-intra_refresh_mb",
                            num(intraRefreshMacroblocks(s.width, s.height, s.intraRefreshFrames))};
            break;
        case EncoderProfile::Qsv:
            append(out, {L"-vf", L"hwmap=derive_device=qsv,format=qsv", L"-c:v", L"h264_qsv",
                         L"-preset", L"veryfast", L"-low_delay_brc", L"1", L"-look_ahead", L"0",
                         L"-async_depth", L"1"});
            intraRefresh = {L"-g",
                            L"600",
                            L"-int_ref_type",
                            L"vertical",
                            L"-int_ref_cycle_size",
                            num(s.intraRefreshFrames)};
            break;
        case EncoderProfile::X264:
            append(out, {L"-vf", L"hwdownload,format=bgra", L"-pix_fmt", L"yuv420p", L"-c:v",
                         L"libx264", L"-preset", L"ultrafast", L"-tune", L"zerolatency"});
            intraRefresh = {L"-g", num(s.intraRefreshFrames), L"-intra-refresh", L"1"};
            break;
    }

    append(out, rateArgs(s));
    if (variant == EncoderVariant::IntraRefresh) {
        append(out, intraRefresh);
    } else {
        append(out, {L"-g", num(s.fps)});
    }
    append(out, {L"-profile:v", L"high"});
    return out;
}

std::vector<std::wstring> runSuffixArgs(const std::filesystem::path& dataDir,
                                        std::uint16_t rtpPort) {
    return {L"-an",
            L"-flush_packets",
            L"1",
            L"-max_delay",
            L"0",
            L"-sdp_file",
            (dataDir / L"stream.sdp").wstring(),
            L"-f",
            L"rtp",
            L"rtp://127.0.0.1:" + num(rtpPort) + L"?pkt_size=1400"};
}

std::vector<std::wstring> encoderProbeSuffixArgs() {
    return {L"-frames:v", L"30", L"-f", L"null", L"-"};
}

std::vector<std::wstring> runArgs(EncoderProfile profile, EncoderVariant variant,
                                  const EncodeSettings& s, const std::filesystem::path& dataDir,
                                  std::uint16_t rtpPort) {
    std::vector<std::wstring> out = commonPrefixArgs(s);
    append(out, encoderArgs(profile, variant, s));
    append(out, runSuffixArgs(dataDir, rtpPort));
    return out;
}

std::vector<std::wstring> encoderProbeArgs(EncoderProfile profile, EncoderVariant variant,
                                           const EncodeSettings& s) {
    std::vector<std::wstring> out = commonPrefixArgs(s);
    append(out, encoderArgs(profile, variant, s));
    append(out, encoderProbeSuffixArgs());
    return out;
}

std::vector<std::wstring> captureProbeArgs(int outputIdx, int fps) {
    return {L"-hide_banner",
            L"-loglevel",
            L"warning",
            L"-nostdin",
            L"-f",
            L"lavfi",
            L"-i",
            L"ddagrab=output_idx=" + num(outputIdx) + L":framerate=" + num(fps),
            L"-vf",
            L"hwdownload,format=bgra",
            L"-frames:v",
            L"1",
            L"-f",
            L"null",
            L"-"};
}

}  // namespace lanrd::host
