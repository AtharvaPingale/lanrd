#include "options.h"

#include <charconv>
#include <cwchar>

namespace lanrd::testclient {
namespace {

std::string narrow(std::wstring_view w) {
    std::string s;
    for (const wchar_t c : w) {
        s += c < 0x80 ? static_cast<char>(c) : '?';
    }
    return s;
}

std::optional<double> number(std::wstring_view v, double lo, double hi) {
    const std::string s = narrow(v);
    double d = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), d);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size() || d < lo || d > hi) {
        return std::nullopt;
    }
    return d;
}

std::optional<long long> integer(std::wstring_view v, long long lo, long long hi) {
    const std::string s = narrow(v);
    long long n = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size() || n < lo || n > hi) {
        return std::nullopt;
    }
    return n;
}

}  // namespace

std::string usage() {
    return "usage: lanrd-test-client --device <credentials file> [options]\n"
           "       lanrd-test-client --uri <lanrd://pair?...> --pair-out <credentials file>\n"
           "  --pair-out FILE     pair with the host in --uri and write the credentials to FILE\n"
           "  --seconds N         run for N seconds (default 10)\n"
           "  --out FILE          write the received Annex-B stream to FILE\n"
           "  --drop-pct P        drop each received datagram with probability P%\n"
           "  --drop-burst B      each drop removes B consecutive datagrams (with --drop-pct)\n"
           "  --drop-frame-pct P  drop every packet of P% of frames, and their first resend\n"
           "  --no-nack           never send NACKs\n"
           "  --restart-test      send RESTART_ENCODER after 3 s\n"
           "  --replace-test      authenticate a second connection after 3 s\n"
           "  --abrupt-reconnect  after 3 s close the UDP socket, wait 1 s, reconnect\n"
           "  --input-test        move the cursor to the corners and center (moves the real "
           "cursor)\n"
           "  --seed N            seed for the loss simulation (default 1)\n";
}

ParseResult parseOptions(std::span<const std::wstring_view> args) {
    ParseResult r;
    Options o;
    bool burstGiven = false;
    const auto fail = [&](std::string message) {
        r.error = std::move(message);
        return r;
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::wstring_view a = args[i];
        const auto value = [&]() -> std::optional<std::wstring_view> {
            if (i + 1 >= args.size()) {
                return std::nullopt;
            }
            return args[++i];
        };
        const auto scenario = [&](Scenario s) {
            if (o.scenario != Scenario::Plain) {
                return false;
            }
            o.scenario = s;
            return true;
        };
        if (a == L"--help" || a == L"-h") {
            return fail("help");
        } else if (a == L"--uri") {
            const auto v = value();
            if (!v) {
                return fail("--uri needs a value");
            }
            o.uri = narrow(*v);
        } else if (a == L"--device" || a == L"--pair-out") {
            const auto v = value();
            if (!v || v->empty()) {
                return fail(narrow(a) + " needs a file name");
            }
            (a == L"--device" ? o.device : o.pairOut) = std::wstring(*v);
        } else if (a == L"--seconds") {
            const auto v = value();
            const auto n = v ? integer(*v, 1, 3600) : std::nullopt;
            if (!n) {
                return fail("--seconds must be 1-3600");
            }
            o.seconds = static_cast<int>(*n);
        } else if (a == L"--out") {
            const auto v = value();
            if (!v || v->empty()) {
                return fail("--out needs a file name");
            }
            o.out = std::wstring(*v);
        } else if (a == L"--drop-pct" || a == L"--drop-frame-pct") {
            const auto v = value();
            const auto p = v ? number(*v, 0, 100) : std::nullopt;
            if (!p) {
                return fail(narrow(a) + " must be 0-100");
            }
            (a == L"--drop-pct" ? o.dropPct : o.dropFramePct) = *p;
        } else if (a == L"--drop-burst") {
            const auto v = value();
            const auto n = v ? integer(*v, 1, 1000) : std::nullopt;
            if (!n) {
                return fail("--drop-burst must be 1-1000");
            }
            o.dropBurst = static_cast<int>(*n);
            burstGiven = true;
        } else if (a == L"--seed") {
            const auto v = value();
            const auto n = v ? integer(*v, 0, (1LL << 62)) : std::nullopt;
            if (!n) {
                return fail("--seed must be a non-negative integer");
            }
            o.seed = static_cast<std::uint64_t>(*n);
        } else if (a == L"--no-nack") {
            o.noNack = true;
        } else if (a == L"--restart-test" || a == L"--replace-test" || a == L"--abrupt-reconnect") {
            const Scenario s = a == L"--restart-test"   ? Scenario::Restart
                               : a == L"--replace-test" ? Scenario::Replace
                                                        : Scenario::AbruptReconnect;
            if (!scenario(s)) {
                return fail("only one of --restart-test, --replace-test, --abrupt-reconnect");
            }
        } else if (a == L"--input-test") {
            if (!scenario(Scenario::Input)) {
                return fail("only one scenario option at a time");
            }
        } else {
            return fail("unknown option '" + narrow(a) + "'");
        }
    }
    if (!o.uri.empty() || !o.pairOut.empty()) {
        if (o.uri.empty() || o.pairOut.empty() || !o.device.empty()) {
            return fail("pairing needs --uri and --pair-out, and no --device");
        }
    } else if (o.device.empty()) {
        return fail("--device (or --uri with --pair-out) is required");
    }
    if (burstGiven && o.dropPct == 0.0) {
        return fail("--drop-burst needs --drop-pct");
    }
    r.options = o;
    return r;
}

}  // namespace lanrd::testclient
