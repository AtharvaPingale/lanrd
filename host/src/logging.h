#pragma once

#include <filesystem>
#include <string>

namespace lanrd::host {

// Sets up the default spdlog logger (PLAN.md 6.1.8): colored stderr plus a rotating file
// logs\lanrd-host.log (5 MiB x 3) under `logDir`, at `level` ("trace" ... "off").
// If the log file can't be opened, logs to stderr only and returns false.
bool initLogging(const std::filesystem::path& logDir, const std::string& level);

}  // namespace lanrd::host
