#include <windows.h>

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string_view>
#include <vector>

#include <spdlog/spdlog.h>

#include "cli.h"
#include "config.h"
#include "device_directory.h"
#include "dxgi_outputs.h"
#include "encoder_process.h"
#include "logging.h"
#include "pairing.h"
#include "power.h"
#include "probe_command.h"
#include "run_command.h"
#include "utf.h"
#include "win_util.h"

namespace {

namespace fs = std::filesystem;
using namespace lanrd::host;

// Switches the console to UTF-8 for this process and restores the previous code page on exit,
// so the setting doesn't leak into the user's terminal.
class ConsoleUtf8 {
public:
    ConsoleUtf8() : previous_(::GetConsoleOutputCP()) { ::SetConsoleOutputCP(CP_UTF8); }
    ~ConsoleUtf8() {
        if (previous_ != 0) {
            ::SetConsoleOutputCP(previous_);
        }
    }
    ConsoleUtf8(const ConsoleUtf8&) = delete;
    ConsoleUtf8& operator=(const ConsoleUtf8&) = delete;

private:
    UINT previous_;
};

void applyProcessSettings() {
    // PLAN.md 6.1.7: also declared in the manifest; this call fails harmlessly with
    // ERROR_ACCESS_DENIED when the manifest already set it.
    if (!::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        ::GetLastError() != ERROR_ACCESS_DENIED) {
        spdlog::warn("SetProcessDpiAwarenessContext failed ({})", ::GetLastError());
    }
    if (!disablePowerThrottling(::GetCurrentProcess())) {
        spdlog::warn("could not opt out of power throttling ({})", ::GetLastError());
    }
    // PLAN.md 6.1.3: the host and FFmpeg both run at HIGH_PRIORITY_CLASS.
    if (!::SetPriorityClass(::GetCurrentProcess(), HIGH_PRIORITY_CLASS)) {
        spdlog::warn("could not raise the process priority ({})", ::GetLastError());
    }
}

int runProbeCommand(const Config& config, const fs::path& dataDir) {
    const auto ffmpeg = resolveExecutable(config.ffmpegPath);
    if (!ffmpeg) {
        spdlog::error("FFmpeg not found: '{}'. Install it or set ffmpeg_path in {}",
                      lanrd::toUtf8(config.ffmpegPath),
                      lanrd::toUtf8((dataDir / L"config.json").wstring()));
        return 1;
    }

    std::wstring dxgiError;
    const auto rect = outputDesktopRect(config.outputIdx, &dxgiError);
    if (!rect) {
        spdlog::error("cannot read output {}: {}", config.outputIdx, lanrd::toUtf8(dxgiError));
        std::fputs("Screen capture is unavailable, so the encoders were not tested.\n", stdout);
        return 1;
    }

    EncodeSettings settings;
    settings.outputIdx = config.outputIdx;
    settings.fps = config.fps;
    settings.bitrateKbps = config.bitrateKbps;
    settings.intraRefreshFrames = config.intraRefreshFrames;
    settings.width = rect->width();
    settings.height = rect->height();

    std::printf("Probing with %s\n\n", lanrd::toUtf8(*ffmpeg).c_str());
    std::fflush(stdout);
    const ProbeReport report = runProbe(*ffmpeg, settings, runProcessToCompletion);
    std::fputs(formatProbeReport(report).c_str(), stdout);

    const fs::path probeFile = dataDir / L"probe.json";
    std::ofstream out(probeFile, std::ios::binary | std::ios::trunc);
    out << probeReportToJson(report, *ffmpeg);
    if (!out) {
        spdlog::error("cannot write {}", lanrd::toUtf8(probeFile.wstring()));
        return 1;
    }
    std::printf("\nWrote %s\n", lanrd::toUtf8(probeFile.wstring()).c_str());
    return report.autoChoice ? 0 : 1;
}

// Ctrl+C, Ctrl+Break and closing the console window stop `run` cleanly.
HANDLE g_stopEvent = nullptr;

BOOL WINAPI onConsoleControl(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        if (g_stopEvent != nullptr) {
            ::SetEvent(g_stopEvent);
        }
        return TRUE;
    }
    return FALSE;
}

int runRunCommand(const Config& config, const fs::path& dataDir) {
    RunOptions o;
    o.config = config;
    o.dataDir = dataDir;

    const fs::path deviceFile = dataDir / L"devices.bin";
    const DeviceLoadResult devices = loadDeviceFile(deviceFile);
    if (devices.status == DeviceLoadStatus::Missing ||
        (devices.file && devices.file->devices.empty())) {
        spdlog::error("no phone is paired yet: run 'lanrd-host pair' first");
        return 1;
    }
    if (devices.status != DeviceLoadStatus::Ok) {
        spdlog::error(
            "cannot read the list of paired phones: {}. Run 'lanrd-host pair' to pair again "
            "(delete {} first to start over)",
            lanrd::toUtf8(devices.error), lanrd::toUtf8(deviceFile.wstring()));
        return 1;
    }
    FileDeviceDirectory directory(deviceFile);
    std::wstring directoryError;
    if (!directory.reload(directoryError)) {
        spdlog::error("cannot read the list of paired phones: {}", lanrd::toUtf8(directoryError));
        return 1;
    }
    o.hostId = devices.file->hostId;
    o.devices = &directory;
    spdlog::info("{} paired phone(s)", devices.file->devices.size());

    const auto ffmpeg = resolveExecutable(config.ffmpegPath);
    if (!ffmpeg) {
        spdlog::error("FFmpeg not found: '{}'. Install it or set ffmpeg_path in {}",
                      lanrd::toUtf8(config.ffmpegPath),
                      lanrd::toUtf8((dataDir / L"config.json").wstring()));
        return 1;
    }
    o.ffmpeg = *ffmpeg;

    std::ifstream probeFile(dataDir / L"probe.json", std::ios::binary);
    if (!probeFile) {
        spdlog::error("no probe.json yet: run 'lanrd-host probe' first");
        return 1;
    }
    std::stringstream probeText;
    probeText << probeFile.rdbuf();
    std::string error;
    const auto choice = chooseEncoder(probeText.str(), config.encoder, error);
    if (!choice) {
        spdlog::error("{}; run 'lanrd-host probe' again or change 'encoder' in config.json", error);
        return 1;
    }
    o.profile = choice->profile;
    o.variant = choice->variant;
    o.fallbacks = lanrd::host::fallbackEncoders(probeText.str(), *choice);
    spdlog::info("encoder: {} ({}), {} fallback(s)", profileName(o.profile), variantName(o.variant),
                 o.fallbacks.size());

    const auto stopEvent = lanrd::win::makeHandle(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stopEvent) {
        spdlog::error("CreateEvent failed ({})", ::GetLastError());
        return 1;
    }
    g_stopEvent = stopEvent.get();
    ::SetConsoleCtrlHandler(onConsoleControl, TRUE);
    const int code = runHost(o, stopEvent.get());
    ::SetConsoleCtrlHandler(onConsoleControl, FALSE);
    g_stopEvent = nullptr;
    return code;
}

int runCommand(const CliResult& cli) {
    const fs::path dataDir = cli.dataDir ? fs::path(*cli.dataDir) : defaultDataDir();
    const LoadedConfig loaded = loadOrCreateConfig(dataDir / L"config.json");

    initLogging(dataDir / L"logs", loaded.config.logLevel);
    if (loaded.created) {
        spdlog::info("created {} with default settings",
                     lanrd::toUtf8((dataDir / L"config.json").wstring()));
    }
    for (const std::string& w : loaded.warnings) {
        spdlog::warn("config.json: {}", w);
    }
    applyProcessSettings();

    switch (cli.command) {
        case CliCommand::Probe:
            return runProbeCommand(loaded.config, dataDir);
        case CliCommand::Run:
            return runRunCommand(loaded.config, dataDir);
        case CliCommand::Pair:
            return runPairCommand(
                PairOptions{dataDir / L"devices.bin", cli.ip, loaded.config.controlPort,
                            loaded.config.allowLoopback, cli.yes, cli.waitSeconds.value_or(300)});
        default:
            return 1;
    }
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    // Every entry point catches everything at the top (PLAN.md section 8).
    try {
        const ConsoleUtf8 consoleUtf8;
        const std::vector<std::wstring_view> args(argv + 1, argv + argc);
        const CliResult cli = parseCommandLine(args);

        switch (cli.command) {
            case CliCommand::Version:
                std::printf("%s\n", versionString().c_str());
                return 0;
            case CliCommand::Help:
                std::fputs(usageText().c_str(), stdout);
                return 0;
            case CliCommand::Error:
                std::fprintf(stderr, "lanrd-host: %s\n", lanrd::toUtf8(cli.error).c_str());
                std::fputs(usageText().c_str(), stderr);
                return 2;
            default:
                try {
                    return runCommand(cli);
                } catch (const ConfigError& e) {
                    std::fprintf(stderr, "lanrd-host: config error: %s\n", e.what());
                    return 2;
                }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "lanrd-host: fatal error: %s\n", e.what());
        return 1;
    } catch (...) {
        std::fputs("lanrd-host: fatal error: unknown exception\n", stderr);
        return 1;
    }
}
