#include "pairing.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <condition_variable>
#include <cstdio>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>

#include <iphlpapi.h>
#include <qrcodegen.hpp>
#include <spdlog/spdlog.h>

#include "lanrd/pairing_uri.h"

#include "accept_server.h"
#include "device_store.h"
#include "net.h"
#include "pair_server.h"
#include "transport.h"
#include "utf.h"

namespace lanrd::host {
namespace {

constexpr const char* kFull = "\xE2\x96\x88";   // U+2588 FULL BLOCK
constexpr const char* kUpper = "\xE2\x96\x80";  // U+2580 UPPER HALF BLOCK
constexpr const char* kLower = "\xE2\x96\x84";  // U+2584 LOWER HALF BLOCK
constexpr const char* kNone = " ";
constexpr int kQrBorder = 4;  // The quiet zone the QR standard asks for.

bool isPhysical(std::uint32_t ifType) {
    return ifType == IF_TYPE_ETHERNET_CSMACD || ifType == IF_TYPE_IEEE80211;
}

// Writes UTF-8 to stdout. A console gets UTF-16 through WriteConsoleW, so multi-byte characters
// never get split between writes; a pipe or file gets the bytes unchanged.
void writeOut(std::string_view utf8) {
    const HANDLE h = ::GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (h != nullptr && h != INVALID_HANDLE_VALUE && ::GetConsoleMode(h, &mode)) {
        const std::wstring w = lanrd::fromUtf8(utf8);
        DWORD written = 0;
        ::WriteConsoleW(h, w.data(), static_cast<DWORD>(w.size()), &written, nullptr);
        return;
    }
    std::fwrite(utf8.data(), 1, utf8.size(), stdout);
    std::fflush(stdout);
}

// Turns on ANSI colors for the console (restored on destruction). False if stdout isn't a
// console or the console doesn't support them.
class ConsoleColors {
public:
    ConsoleColors() : handle_(::GetStdHandle(STD_OUTPUT_HANDLE)) {
        if (handle_ == nullptr || handle_ == INVALID_HANDLE_VALUE ||
            !::GetConsoleMode(handle_, &previous_)) {
            return;
        }
        enabled_ = (previous_ & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0 ||
                   ::SetConsoleMode(handle_, previous_ | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        restore_ = enabled_ && (previous_ & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0;
    }
    ~ConsoleColors() {
        if (restore_) {
            ::SetConsoleMode(handle_, previous_);
        }
    }
    ConsoleColors(const ConsoleColors&) = delete;
    ConsoleColors& operator=(const ConsoleColors&) = delete;
    bool enabled() const { return enabled_; }

private:
    HANDLE handle_;
    DWORD previous_ = 0;
    bool enabled_ = false;
    bool restore_ = false;
};

std::string addressList(std::span<const LocalAddress> addresses) {
    std::string out;
    for (const LocalAddress& a : addresses) {
        out += "\n    " + pairing::formatIpv4(a.ip) + " (" + lanrd::toUtf8(a.adapter) + ")";
    }
    return out;
}

}  // namespace

std::vector<LocalAddress> localIpv4Addresses(std::wstring& error) {
    std::vector<LocalAddress> result;
    ULONG size = 16 * 1024;
    std::vector<std::uint8_t> buffer;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 4 && rc == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        rc = ::GetAdaptersAddresses(
            AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (rc != NO_ERROR) {
        error = L"GetAdaptersAddresses failed (" + std::to_wstring(rc) + L")";
        return result;
    }
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a != nullptr;
         a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
            continue;
        }
        for (auto* u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (u->Address.lpSockaddr == nullptr || u->Address.lpSockaddr->sa_family != AF_INET) {
                continue;
            }
            const auto* sin = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
            LocalAddress l;
            l.ip = ::ntohl(sin->sin_addr.s_addr);
            l.ifIndex = a->IfIndex;
            l.ifType = a->IfType;
            l.adapter = a->FriendlyName != nullptr ? a->FriendlyName : L"";
            result.push_back(std::move(l));
        }
    }
    return result;
}

std::optional<std::uint32_t> defaultRouteInterface() {
    sockaddr_in any = net::makeAddress(0, 0);
    DWORD index = 0;
    if (::GetBestInterfaceEx(reinterpret_cast<sockaddr*>(&any), &index) != NO_ERROR) {
        return std::nullopt;
    }
    return index;
}

std::optional<HostIpChoice> chooseHostIp(std::span<const LocalAddress> addresses,
                                         std::optional<std::uint32_t> defaultInterface,
                                         std::optional<std::string_view> requested,
                                         std::string& error) {
    HostIpChoice c;
    const LocalAddress* chosen = nullptr;
    if (requested) {
        const auto ip = pairing::parseIpv4(*requested);
        if (!ip) {
            error = "'--ip' must be an IPv4 address such as 192.168.1.5, not '" +
                    std::string(*requested) + "'";
            return std::nullopt;
        }
        c.ip = *ip;
        for (const LocalAddress& a : addresses) {
            if (a.ip == *ip) {
                chosen = &a;
                break;
            }
        }
        if (chosen == nullptr && !net::isLoopbackIpv4(*ip)) {
            c.warnings.push_back(pairing::formatIpv4(*ip) +
                                 " is not an address of this PC. The phone must still reach the "
                                 "host there (an emulator uses 10.0.2.2).");
        }
    } else {
        if (defaultInterface) {
            for (const LocalAddress& a : addresses) {
                if (a.ifIndex == *defaultInterface) {
                    chosen = &a;
                    break;
                }
            }
        }
        if (chosen == nullptr) {
            for (const LocalAddress& a : addresses) {
                if (isPhysical(a.ifType) && net::isPrivateIpv4(a.ip)) {
                    chosen = &a;
                    break;
                }
            }
        }
        if (chosen == nullptr) {
            error =
                "no network connection with an IPv4 address was found; connect to the "
                "network the phone uses, or pass --ip <address>";
            return std::nullopt;
        }
        c.ip = chosen->ip;
    }
    if (chosen != nullptr) {
        c.adapter = chosen->adapter;
        if (!isPhysical(chosen->ifType)) {
            c.warnings.push_back(
                "'" + lanrd::toUtf8(chosen->adapter) +
                "' looks like a VPN or virtual adapter, which the phone usually can't reach. If "
                "it can't connect, disconnect the VPN (or allow LAN access) and run "
                "'lanrd-host pair --ip <address>' with one of:" +
                addressList(addresses));
        }
    }
    if (!net::isPrivateIpv4(c.ip) && !net::isLoopbackIpv4(c.ip)) {
        c.warnings.push_back(pairing::formatIpv4(c.ip) +
                             " is not a private (home network) address.");
    }
    return c;
}

std::vector<std::string> renderHalfBlocks(int size, const std::function<bool(int x, int y)>& dark,
                                          int border) {
    const int total = size + 2 * border;
    const auto at = [&](int x, int y) {
        x -= border;
        y -= border;
        return x >= 0 && y >= 0 && x < size && y < size && dark(x, y);
    };
    std::vector<std::string> lines;
    for (int y = 0; y < total; y += 2) {
        std::string line;
        for (int x = 0; x < total; ++x) {
            const bool top = at(x, y);
            const bool bottom = y + 1 < total && at(x, y + 1);
            line += top && bottom ? kFull : top ? kUpper : bottom ? kLower : kNone;
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

std::vector<std::string> qrCodeLines(std::string_view text) {
    const auto qr =
        qrcodegen::QrCode::encodeText(std::string(text).c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    return renderHalfBlocks(
        qr.getSize(), [&qr](int x, int y) { return qr.getModule(x, y); }, kQrBorder);
}

namespace {

// A line from stdin, or nothing if `timeout` passes first. The reading thread can't be
// interrupted, so it is detached; the process ends soon after anyway.
std::optional<std::string> readLineWithTimeout(std::chrono::seconds timeout) {
    struct State {
        std::mutex mutex;
        std::condition_variable done;
        bool finished = false;
        std::string line;
    };
    auto state = std::make_shared<State>();
    std::thread([state] {
        std::string line;
        std::getline(std::cin, line);
        {
            std::lock_guard lock(state->mutex);
            state->line = std::move(line);
            state->finished = true;
        }
        state->done.notify_all();
    }).detach();
    std::unique_lock lock(state->mutex);
    if (!state->done.wait_for(lock, timeout, [&] { return state->finished; })) {
        return std::nullopt;
    }
    return state->line;
}

class ConsoleApprover final : public PairApprover {
public:
    explicit ConsoleApprover(bool yes) : yes_(yes) {}

    // The six digits of the exchange are not shown (D-069): the person pairing their own phone
    // has just scanned the code, so there is nothing to compare.
    bool approve(const std::string& deviceName, const std::string&,
                 std::chrono::seconds timeout) override {
        std::string out = "\nA phone wants to pair:  \"" + deviceName + "\"\n";
        if (yes_) {
            out += "Approved without asking (--yes).\n";
            writeOut(out);
            return true;
        }
        out += "\nSay yes only if this is your phone.\n";
        out += "Let this phone control this PC? [y/N] ";
        writeOut(out);
        const auto line = readLineWithTimeout(timeout);
        if (!line) {
            writeOut("\n(no answer in " + std::to_string(timeout.count()) + " s: not approved)\n");
            return false;
        }
        return !line->empty() && ((*line)[0] == 'y' || (*line)[0] == 'Y');
    }

private:
    bool yes_;
};

net::UniqueSocket listenOn(std::uint16_t port, std::wstring& error) {
    net::UniqueSocket s(::WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                                     WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT));
    if (!s) {
        error = net::lastSocketError(L"socket");
        return {};
    }
    const BOOL exclusive = TRUE;
    ::setsockopt(s.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in addr = net::makeAddress(0, port);
    if (::bind(s.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        error = net::lastSocketError(L"bind");
        return {};
    }
    if (::listen(s.get(), 4) != 0) {
        error = net::lastSocketError(L"listen");
        return {};
    }
    return s;
}

}  // namespace

int runPairCommand(const PairOptions& options) {
    const net::WinsockInit winsock;

    // The host id stays the same across pairings, so phones can find this PC again by it.
    DeviceFile devices;
    const DeviceLoadResult loaded = loadDeviceFile(options.deviceFile);
    if (loaded.status == DeviceLoadStatus::Ok) {
        devices = *loaded.file;
    } else if (loaded.status == DeviceLoadStatus::Missing) {
        if (!generateDeviceFile(devices)) {
            spdlog::error("the random number generator failed; nothing was created");
            return 1;
        }
    } else {
        spdlog::error(
            "cannot read the list of paired phones: {}. Delete {} to start over (every phone "
            "must then pair again)",
            lanrd::toUtf8(loaded.error), lanrd::toUtf8(options.deviceFile.wstring()));
        return 1;
    }
    if (devices.devices.size() >= kMaxPairedDevices) {
        spdlog::error("{} phones are paired already, which is the most; delete {} to start over",
                      devices.devices.size(), lanrd::toUtf8(options.deviceFile.wstring()));
        return 1;
    }

    std::wstring wideError;
    const auto addresses = localIpv4Addresses(wideError);
    if (!wideError.empty()) {
        spdlog::warn("{}", lanrd::toUtf8(wideError));
    }
    std::optional<std::string> requested;
    if (options.ip) {
        requested = lanrd::toUtf8(*options.ip);
    }
    std::string error;
    const auto choice = chooseHostIp(addresses, defaultRouteInterface(), requested, error);
    if (!choice) {
        spdlog::error("{}", error);
        return 1;
    }

    // Listen on the control port (the firewall rule for it is already there), so `run` must be
    // stopped while pairing.
    const net::UniqueSocket listener = listenOn(options.controlPort, wideError);
    if (!listener) {
        spdlog::error(
            "cannot listen on port {} ({}). If lanrd-host is running, stop it (Ctrl+C), pair, and "
            "start it again",
            options.controlPort, lanrd::toUtf8(wideError));
        return 1;
    }

    crypto::Secret32 token{};
    if (!crypto::randomBytes(token)) {
        spdlog::error("the random number generator failed");
        return 1;
    }
    pairing::PairingUri uri;
    uri.hostIp = choice->ip;
    uri.port = options.controlPort;
    uri.hostId = devices.hostId;
    uri.token = token;
    std::string text = pairing::makeUri(uri);

    std::vector<std::string> qr;
    try {
        qr = qrCodeLines(text);
    } catch (const std::exception& e) {
        spdlog::error("cannot make the QR code: {}", e.what());
    }

    const ConsoleColors colors;
    std::string out = "\n";
    for (const std::string& line : qr) {
        // Black on bright white regardless of the terminal's theme.
        out += colors.enabled() ? "  \x1b[30;107m" + line + "\x1b[0m\n" : "  " + line + "\n";
    }
    out +=
        "\nScan the QR code with the lanrd app, or paste this URI into it:\n\n  " + text + "\n\n";
    out += "Host id:      " + pairing::hostIdHex(devices.hostId) + "\n";
    out += "Host address: " + pairing::formatIpv4(choice->ip) + ":" +
           std::to_string(options.controlPort);
    if (!choice->adapter.empty()) {
        out += " (" + lanrd::toUtf8(choice->adapter) + ")";
    }
    out += "\n";
    const std::string validFor =
        options.waitSeconds < 60 ? std::to_string(options.waitSeconds) + " second(s)"
                                 : std::to_string((options.waitSeconds + 59) / 60) + " minute(s)";
    out += "\nThe code works once, for " + validFor +
           " at most. When the phone has scanned it, you are asked here to approve it.\n";
    for (const std::string& w : choice->warnings) {
        out += "\nWarning: " + w + "\n";
    }
    out += "\nWaiting for the phone...\n";
    writeOut(out);
    ::SecureZeroMemory(text.data(), text.size());
    ::SecureZeroMemory(out.data(), out.size());

    ConsoleApprover approver(options.yes);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(options.waitSeconds);
    while (std::chrono::steady_clock::now() < deadline) {
        WSAPOLLFD fd{listener.get(), POLLRDNORM, 0};
        const int ready = ::WSAPoll(&fd, 1, 200);
        if (ready == SOCKET_ERROR) {
            spdlog::error("pair: {}", lanrd::toUtf8(net::lastSocketError(L"WSAPoll")));
            return 1;
        }
        if (ready == 0 || !(fd.revents & POLLRDNORM)) {
            continue;
        }
        sockaddr_in peer{};
        int peerLen = sizeof(peer);
        net::UniqueSocket s(::accept(listener.get(), reinterpret_cast<sockaddr*>(&peer), &peerLen));
        if (!s) {
            continue;
        }
        const std::uint32_t peerIp = ::ntohl(peer.sin_addr.s_addr);
        if (!peerAllowed(peerIp, options.allowLoopback)) {
            spdlog::warn("pair: refused {} (not a private address)", pairing::formatIpv4(peerIp));
            continue;
        }
        const BOOL noDelay = TRUE;
        ::setsockopt(s.get(), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay),
                     sizeof(noDelay));
        TcpTransport transport(std::move(s), kPairApprovalTimeout);
        const PairExchangeResult r = runHostPairing(
            transport, token, options.controlPort, approver, [&](const PairedDevice& device) {
                DeviceFile updated = devices;
                updated.devices.push_back(device);
                std::wstring saveError;
                if (!saveDeviceFile(options.deviceFile, updated, saveError)) {
                    spdlog::error("cannot save the paired phone: {}", lanrd::toUtf8(saveError));
                    return false;
                }
                return true;
            });
        transport.shutdown();
        switch (r.outcome) {
            case PairOutcome::Approved:
                writeOut("\nPaired \"" + r.deviceName +
                         "\". Start `lanrd-host run` (or restart it) to use it.\n");
                spdlog::info("pair: paired \"{}\" from {}", r.deviceName,
                             pairing::formatIpv4(peerIp));
                return 0;
            case PairOutcome::Denied:
                writeOut(
                    "\nNot approved. Nothing was paired. Run `lanrd-host pair` to try again.\n");
                spdlog::info("pair: \"{}\" from {} was not approved", r.deviceName,
                             pairing::formatIpv4(peerIp));
                return 1;
            case PairOutcome::StoreFailed:
                writeOut("\nPairing failed: " + r.detail + ".\n");
                return 1;
            case PairOutcome::BadRequest:
                // Not the phone with the code (or a broken attempt): keep waiting.
                spdlog::warn("pair: ignored a connection from {}: {}", pairing::formatIpv4(peerIp),
                             r.detail);
                break;
        }
    }
    writeOut("\nNo phone paired within " + std::to_string(options.waitSeconds) +
             " s. Run `lanrd-host pair` to try again.\n");
    return 1;
}

}  // namespace lanrd::host
