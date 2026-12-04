#pragma once

// `lanrd-host pair` (PLAN.md 6.1.1, D-068): host IP selection, the QR code in Unicode half
// blocks, and the command itself, which waits for a phone and asks the user to approve it
// (D-069). The URI and its token are printed to stdout only, never logged (PLAN.md 7.7).

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lanrd::host {

struct LocalAddress {
    std::uint32_t ip = 0;  // Host byte order.
    std::uint32_t ifIndex = 0;
    std::uint32_t ifType = 0;  // IF_TYPE_* (6 = Ethernet, 71 = Wi-Fi).
    std::wstring adapter;      // Friendly name, e.g. "Wi-Fi".
};

// IPv4 addresses of every interface that is up, except loopback.
std::vector<LocalAddress> localIpv4Addresses(std::wstring& error);

// The interface index of the default route (GetBestInterfaceEx for 0.0.0.0), if there is one.
std::optional<std::uint32_t> defaultRouteInterface();

struct HostIpChoice {
    std::uint32_t ip = 0;
    std::wstring adapter;  // Empty if the address isn't one of this PC's.
    std::vector<std::string> warnings;
};

// With `requested` (from --ip): that address, which must be dotted-quad IPv4; a warning if it
// isn't one of `addresses` (the emulator pairs with 10.0.2.2, the E2E tests with 127.0.0.1).
// Otherwise: the address of the default-route interface, or else the first private address of
// an Ethernet or Wi-Fi interface. Warns if the choice is on a virtual adapter (a VPN, for
// example) or is not a private address.
std::optional<HostIpChoice> chooseHostIp(std::span<const LocalAddress> addresses,
                                         std::optional<std::uint32_t> defaultInterface,
                                         std::optional<std::string_view> requested,
                                         std::string& error);

// Renders a square module grid two rows per line: U+2588 (both dark), U+2580 (top dark), U+2584
// (bottom dark) or a space, with a light border of `border` modules. Dark modules are drawn as
// the foreground, so the code reads correctly as dark-on-light.
std::vector<std::string> renderHalfBlocks(int size, const std::function<bool(int x, int y)>& dark,
                                          int border);

// The QR code (error correction M, 4-module border) of `text`.
std::vector<std::string> qrCodeLines(std::string_view text);

struct PairOptions {
    std::filesystem::path deviceFile;  // devices.bin
    std::optional<std::wstring> ip;
    std::uint16_t controlPort = 0;  // Where the phone connects (and where this listens).
    bool allowLoopback = false;
    bool yes = false;  // Approve without asking (scripts and tests).
    int waitSeconds = 300;
};

// Runs the command, printing to stdout. Returns the process exit code.
int runPairCommand(const PairOptions& options);

}  // namespace lanrd::host
