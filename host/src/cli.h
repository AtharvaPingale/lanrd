#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace lanrd::host {

enum class CliCommand {
    Help,
    Version,
    Run,
    Pair,
    Probe,
    Error,
};

struct CliResult {
    CliCommand command = CliCommand::Help;
    std::optional<std::wstring> dataDir;  // Global option --data-dir <path>.
    std::optional<std::wstring> ip;       // pair --ip <addr>.
    bool yes = false;                     // pair --yes: approve without asking (scripts, tests).
    std::optional<int> waitSeconds;       // pair --wait <seconds>: how long to wait for a phone.
    std::wstring error;                   // Set only when command == CliCommand::Error.
};

// Parses the command-line arguments that follow the program name (PLAN.md 6.1.1):
//   [--data-dir <path>] (run | pair [--ip <addr>] [--wait <s>] [--yes] | probe | --version |
//                        --help)
// --data-dir may appear anywhere. No arguments means --help.
CliResult parseCommandLine(std::span<const std::wstring_view> args);

// "lanrd-host <version>", printed by --version.
std::string versionString();

std::string usageText();

}  // namespace lanrd::host
