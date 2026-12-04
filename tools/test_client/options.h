#pragma once

// Command line of lanrd-test-client (PLAN.md 9.3).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace lanrd::testclient {

enum class Scenario {
    Plain,
    Restart,          // --restart-test
    Replace,          // --replace-test
    AbruptReconnect,  // --abrupt-reconnect
    Input,            // --input-test (moves the real cursor)
};

struct Options {
    std::string uri;       // --uri: the pairing URI (pairing mode, with --pair-out).
    std::wstring pairOut;  // --pair-out: write the phone credentials here.
    std::wstring device;   // --device: the credentials file to stream with.
    int seconds = 10;
    std::wstring out;  // Annex-B output file; empty: don't write one.
    double dropPct = 0.0;
    int dropBurst = 1;
    double dropFramePct = 0.0;
    bool noNack = false;
    Scenario scenario = Scenario::Plain;
    std::uint64_t seed = 1;  // For the loss simulation, so runs are repeatable.
};

struct ParseResult {
    std::optional<Options> options;
    std::string error;  // Set when options is empty; "help" for --help.
};

ParseResult parseOptions(std::span<const std::wstring_view> args);

std::string usage();

}  // namespace lanrd::testclient
