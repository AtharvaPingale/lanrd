#pragma once

// `lanrd-host run` (PLAN.md 2, 6.1): the host itself. Wires the input socket, VideoSender,
// RetransmitRing, rtp-rx, EncoderProcess, the capture probe, StreamController, SessionManager
// and the accept thread, logs a stats line every second while streaming, and shuts down in
// order when `stopEvent` is signaled. SystemWatcher runs on the calling thread, whose messages
// runHost pumps.

#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

#include "config.h"
#include "device_directory.h"
#include "encoder_profiles.h"
#include "probe_command.h"

namespace lanrd::host {

struct RunOptions {
    Config config;
    std::filesystem::path dataDir;
    std::wstring ffmpeg;  // Resolved path.
    EncoderProfile profile = EncoderProfile::Nvenc;
    EncoderVariant variant = EncoderVariant::IntraRefresh;
    std::vector<ProbeReport::Choice> fallbacks;  // Tried in order if that one keeps failing.
    pairing::HostId hostId{};                    // For the discovery announcement.
    DeviceDirectory* devices = nullptr;          // The paired phones; must outlive runHost.
    bool watchSystem = true;  // SystemWatcher; off in tests that may lack a desktop.
};

// Runs until `stopEvent` is signaled. Returns the process exit code (non-zero if a socket
// couldn't be opened).
int runHost(const RunOptions& options, HANDLE stopEvent);

}  // namespace lanrd::host
