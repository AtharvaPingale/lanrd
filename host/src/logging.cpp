#include "logging.h"

#include <memory>
#include <vector>

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include "utf.h"

namespace lanrd::host {

bool initLogging(const std::filesystem::path& logDir, const std::string& level) {
    std::vector<spdlog::sink_ptr> sinks;
    sinks.push_back(std::make_shared<spdlog::sinks::stderr_color_sink_mt>());

    bool fileOk = true;
    std::string fileError;
    try {
        std::filesystem::create_directories(logDir);
        // spdlog takes a narrow path. The manifest sets the process code page to UTF-8, so a
        // UTF-8 path opens correctly even under a non-ASCII user profile.
        const std::string file = toUtf8((logDir / L"lanrd-host.log").wstring());
        sinks.push_back(
            std::make_shared<spdlog::sinks::rotating_file_sink_mt>(file, 5 * 1024 * 1024, 3));
    } catch (const std::exception& e) {
        fileOk = false;
        fileError = e.what();
    }

    auto logger = std::make_shared<spdlog::logger>("lanrd", sinks.begin(), sinks.end());
    logger->set_level(spdlog::level::from_str(level));
    logger->set_pattern("%Y-%m-%d %H:%M:%S.%e %^%-5l%$ %v");
    logger->flush_on(spdlog::level::warn);
    spdlog::set_default_logger(logger);
    // The host may be stopped by closing its console or killed; keep the file at most 1 s
    // behind (PLAN.md 6.1.8 asks for the log to be usable for diagnosis).
    spdlog::flush_every(std::chrono::seconds(1));

    if (!fileOk) {
        spdlog::warn("logging to the console only; cannot open the log file: {}", fileError);
    }
    return fileOk;
}

}  // namespace lanrd::host
