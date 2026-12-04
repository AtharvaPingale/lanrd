#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lanrd/constants.h"

#include "config.h"
#include "encoder_process.h"
#include "encoder_profiles.h"

namespace lanrd::host {

using lanrd::kCaptureProbeTimeout;  // CAPTURE_PROBE_TIMEOUT (PLAN.md 5.1)
inline constexpr std::chrono::milliseconds kEncoderProbeTimeout{10000};

struct ProbeAttempt {
    bool ok = false;
    bool timedOut = false;
    unsigned long exitCode = 0;
    std::string error;  // First lines of FFmpeg's output, or the launch error, when !ok.
};

struct ProfileProbe {
    EncoderProfile profile = EncoderProfile::Nvenc;
    ProbeAttempt intraRefresh;
    ProbeAttempt gop;
};

struct ProbeReport {
    EncodeSettings settings;
    ProbeAttempt capture;
    std::vector<ProfileProbe> profiles;  // In kAutoProfileOrder; empty if capture failed.

    struct Choice {
        EncoderProfile profile;
        EncoderVariant variant;
    };
    std::optional<Choice> autoChoice;  // First working profile, preferring intra refresh.
};

// PLAN.md 6.1.2 "Probe command": run the capture probe; if it works, try both variants of every
// profile with the encoder-probe suffix, and pick `auto`.
ProbeReport runProbe(const std::wstring& ffmpeg, const EncodeSettings& settings,
                     const ProcessRunner& runner);

// probe.json: settings, capture result, each profile's variants, and the auto choice.
std::string probeReportToJson(const ProbeReport& report, const std::wstring& ffmpeg);

// Human-readable results table for the console.
std::string formatProbeReport(const ProbeReport& report);

// The profile and variant `run` uses, from the text of probe.json (PLAN.md 6.1.2): for `auto`,
// the probe's auto choice; for a named encoder, its intra-refresh variant if that worked,
// otherwise its GOP variant. nullopt (with `error`) if probe.json is invalid or nothing usable
// was recorded.
std::optional<ProbeReport::Choice> chooseEncoder(std::string_view probeJson, EncoderChoice choice,
                                                 std::string& error);

// What `run` falls back to (PLAN.md P5.3): every other variant probe.json records as working,
// in kAutoProfileOrder, intra refresh before GOP.
std::vector<ProbeReport::Choice> fallbackEncoders(std::string_view probeJson,
                                                  const ProbeReport::Choice& first);

}  // namespace lanrd::host
