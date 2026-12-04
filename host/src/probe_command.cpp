#include "probe_command.h"

#include <chrono>
#include <format>
#include <sstream>

#include <nlohmann/json.hpp>

#include "utf.h"

namespace lanrd::host {
namespace {

constexpr size_t kMaxErrorLines = 3;
constexpr size_t kMaxErrorChars = 400;

// The first few non-empty lines of FFmpeg's output: with -loglevel warning, these are the errors.
std::string errorExcerpt(const std::string& output) {
    std::istringstream in(output);
    std::string line;
    std::string excerpt;
    size_t lines = 0;
    while (lines < kMaxErrorLines && std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (!excerpt.empty()) {
            excerpt += " | ";
        }
        excerpt += line;
        ++lines;
    }
    if (excerpt.size() > kMaxErrorChars) {
        excerpt.resize(kMaxErrorChars);
        excerpt += "...";
    }
    return excerpt;
}

ProbeAttempt attempt(const ProcessRunner& runner, const std::wstring& ffmpeg,
                     const std::vector<std::wstring>& args, std::chrono::milliseconds timeout) {
    const ProcessResult r = runner(ffmpeg, args, timeout);
    ProbeAttempt a;
    a.ok = r.succeeded();
    a.timedOut = r.timedOut;
    a.exitCode = r.exitCode;
    if (!a.ok) {
        if (!r.started) {
            a.error = toUtf8(r.launchError);
        } else if (r.timedOut) {
            a.error = std::format("timed out after {} ms", timeout.count());
            if (const std::string e = errorExcerpt(r.output); !e.empty()) {
                a.error += ": " + e;
            }
        } else {
            a.error = errorExcerpt(r.output);
            if (a.error.empty()) {
                a.error = std::format("exit code {}", r.exitCode);
            }
        }
    }
    return a;
}

nlohmann::ordered_json attemptJson(const ProbeAttempt& a) {
    nlohmann::ordered_json j;
    j["ok"] = a.ok;
    if (!a.ok) {
        j["timed_out"] = a.timedOut;
        j["exit_code"] = a.exitCode;
        j["error"] = a.error;
    }
    return j;
}

std::string status(const ProbeAttempt& a) {
    return a.ok ? "OK" : (a.timedOut ? "TIMEOUT" : "FAIL");
}

}  // namespace

ProbeReport runProbe(const std::wstring& ffmpeg, const EncodeSettings& settings,
                     const ProcessRunner& runner) {
    ProbeReport report;
    report.settings = settings;
    report.capture = attempt(runner, ffmpeg, captureProbeArgs(settings.outputIdx, settings.fps),
                             kCaptureProbeTimeout);
    if (!report.capture.ok) {
        return report;
    }

    for (EncoderProfile profile : kAutoProfileOrder) {
        ProfileProbe p;
        p.profile = profile;
        p.intraRefresh = attempt(runner, ffmpeg,
                                 encoderProbeArgs(profile, EncoderVariant::IntraRefresh, settings),
                                 kEncoderProbeTimeout);
        p.gop = attempt(runner, ffmpeg, encoderProbeArgs(profile, EncoderVariant::Gop, settings),
                        kEncoderProbeTimeout);
        if (!report.autoChoice && (p.intraRefresh.ok || p.gop.ok)) {
            report.autoChoice = ProbeReport::Choice{
                profile, p.intraRefresh.ok ? EncoderVariant::IntraRefresh : EncoderVariant::Gop};
        }
        report.profiles.push_back(std::move(p));
    }
    return report;
}

std::string probeReportToJson(const ProbeReport& report, const std::wstring& ffmpeg) {
    using nlohmann::ordered_json;
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());

    ordered_json j;
    j["generated_at"] = std::format("{:%FT%TZ}", now);
    j["ffmpeg"] = toUtf8(ffmpeg);
    j["settings"] = {{"output_idx", report.settings.outputIdx},
                     {"width", report.settings.width},
                     {"height", report.settings.height},
                     {"fps", report.settings.fps},
                     {"bitrate_kbps", report.settings.bitrateKbps},
                     {"intra_refresh_frames", report.settings.intraRefreshFrames}};
    j["capture"] = attemptJson(report.capture);

    ordered_json profiles = ordered_json::array();
    for (const ProfileProbe& p : report.profiles) {
        ordered_json pj;
        pj["profile"] = std::string(profileName(p.profile));
        pj["intra_refresh"] = attemptJson(p.intraRefresh);
        pj["gop"] = attemptJson(p.gop);
        profiles.push_back(std::move(pj));
    }
    j["profiles"] = std::move(profiles);

    if (report.autoChoice) {
        j["auto"] = {{"profile", std::string(profileName(report.autoChoice->profile))},
                     {"variant", std::string(variantName(report.autoChoice->variant))}};
    } else {
        j["auto"] = nullptr;
    }
    return j.dump(2) + "\n";
}

std::string formatProbeReport(const ProbeReport& report) {
    const EncodeSettings& s = report.settings;
    std::string out = std::format("Capture (output {}, {}x{} @ {} fps): {}\n", s.outputIdx, s.width,
                                  s.height, s.fps, status(report.capture));
    if (!report.capture.ok) {
        out += "  " + report.capture.error + "\n";
        out += "Screen capture is unavailable, so the encoders were not tested.\n";
        return out;
    }

    out += std::format("\n{:<8} {:<14} {:<8}\n", "Profile", "Intra-refresh", "GOP");
    for (const ProfileProbe& p : report.profiles) {
        out += std::format("{:<8} {:<14} {:<8}\n", profileName(p.profile), status(p.intraRefresh),
                           status(p.gop));
    }
    std::string errors;
    for (const ProfileProbe& p : report.profiles) {
        if (!p.intraRefresh.ok) {
            errors += std::format("  {} intra_refresh: {}\n", profileName(p.profile),
                                  p.intraRefresh.error);
        }
        if (!p.gop.ok) {
            errors += std::format("  {} gop: {}\n", profileName(p.profile), p.gop.error);
        }
    }
    if (!errors.empty()) {
        out += "\nErrors:\n" + errors;
    }
    if (report.autoChoice) {
        out += std::format("\nauto -> {} ({})\n", profileName(report.autoChoice->profile),
                           variantName(report.autoChoice->variant));
    } else {
        out += "\nNo encoder works.\n";
    }
    return out;
}

std::optional<ProbeReport::Choice> chooseEncoder(std::string_view probeJson, EncoderChoice choice,
                                                 std::string& error) {
    const nlohmann::json j = nlohmann::json::parse(probeJson, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        error = "probe.json is not valid JSON";
        return std::nullopt;
    }
    if (choice == EncoderChoice::Auto) {
        const auto it = j.find("auto");
        if (it == j.end() || !it->is_object()) {
            error = "probe.json found no working encoder";
            return std::nullopt;
        }
        const auto profile = parseProfileName(it->value("profile", std::string()));
        const auto variant = parseVariantName(it->value("variant", std::string()));
        if (!profile || !variant) {
            error = "probe.json has an invalid \"auto\" entry";
            return std::nullopt;
        }
        return ProbeReport::Choice{*profile, *variant};
    }

    const std::string_view name = encoderChoiceName(choice);
    const auto profiles = j.find("profiles");
    if (profiles != j.end() && profiles->is_array()) {
        for (const auto& p : *profiles) {
            if (!p.is_object() || p.value("profile", std::string()) != name) {
                continue;
            }
            const auto worked = [&](const char* key) {
                const auto a = p.find(key);
                return a != p.end() && a->is_object() && a->value("ok", false);
            };
            const auto profile = parseProfileName(name);
            if (profile && worked("intra_refresh")) {
                return ProbeReport::Choice{*profile, EncoderVariant::IntraRefresh};
            }
            if (profile && worked("gop")) {
                return ProbeReport::Choice{*profile, EncoderVariant::Gop};
            }
        }
    }
    error = "the '" + std::string(name) + "' encoder did not work when probed";
    return std::nullopt;
}

std::vector<ProbeReport::Choice> fallbackEncoders(std::string_view probeJson,
                                                  const ProbeReport::Choice& first) {
    std::vector<ProbeReport::Choice> others;
    const nlohmann::json j = nlohmann::json::parse(probeJson, nullptr, false);
    if (!j.is_object()) {
        return others;
    }
    const auto profiles = j.find("profiles");
    if (profiles == j.end() || !profiles->is_array()) {
        return others;
    }
    for (const EncoderProfile profile : kAutoProfileOrder) {
        for (const auto& p : *profiles) {
            if (!p.is_object() || p.value("profile", std::string()) != profileName(profile)) {
                continue;
            }
            for (const EncoderVariant variant :
                 {EncoderVariant::IntraRefresh, EncoderVariant::Gop}) {
                const auto a =
                    p.find(variant == EncoderVariant::IntraRefresh ? "intra_refresh" : "gop");
                const bool worked = a != p.end() && a->is_object() && a->value("ok", false);
                if (worked && (profile != first.profile || variant != first.variant)) {
                    others.push_back({profile, variant});
                }
            }
        }
    }
    return others;
}

}  // namespace lanrd::host
