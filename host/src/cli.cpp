#include "cli.h"

#ifndef LANRD_VERSION
#error "LANRD_VERSION must be defined by the build system"
#endif

namespace lanrd::host {
namespace {

CliResult error(std::wstring message) {
    CliResult r;
    r.command = CliCommand::Error;
    r.error = std::move(message);
    return r;
}

std::wstring quoted(std::wstring_view s) {
    return L"'" + std::wstring(s) + L"'";
}

}  // namespace

CliResult parseCommandLine(std::span<const std::wstring_view> args) {
    CliResult r;
    std::optional<CliCommand> command;  // run, pair, or probe
    std::optional<CliCommand> flag;     // --version or --help
    bool ipGiven = false;
    bool waitGiven = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring_view a = args[i];

        if (a == L"--data-dir" || a == L"--ip" || a == L"--wait") {
            if (i + 1 >= args.size()) {
                return error(quoted(a) + L" needs a value");
            }
            const std::wstring value(args[++i]);
            if (value.empty()) {
                return error(quoted(a) + L" needs a non-empty value");
            }
            if (a == L"--data-dir") {
                if (r.dataDir) {
                    return error(L"'--data-dir' given more than once");
                }
                r.dataDir = value;
            } else if (a == L"--wait") {
                if (waitGiven) {
                    return error(L"'--wait' given more than once");
                }
                waitGiven = true;
                int seconds = 0;
                for (const wchar_t c : value) {
                    if (c < L'0' || c > L'9' || seconds > 100000) {
                        return error(L"'--wait' needs a number of seconds, not " + quoted(value));
                    }
                    seconds = seconds * 10 + (c - L'0');
                }
                if (seconds < 1 || seconds > 3600) {
                    return error(L"'--wait' must be between 1 and 3600 seconds");
                }
                r.waitSeconds = seconds;
            } else {
                if (ipGiven) {
                    return error(L"'--ip' given more than once");
                }
                ipGiven = true;
                r.ip = value;
            }
        } else if (a == L"--yes") {
            r.yes = true;
        } else if (a == L"--version" || a == L"--help" || a == L"-h") {
            const CliCommand f = a == L"--version" ? CliCommand::Version : CliCommand::Help;
            if (flag && *flag != f) {
                return error(L"'--version' and '--help' can't be combined");
            }
            flag = f;
        } else if (a.starts_with(L"-")) {
            return error(L"unknown option " + quoted(a));
        } else {
            CliCommand c;
            if (a == L"run") {
                c = CliCommand::Run;
            } else if (a == L"pair") {
                c = CliCommand::Pair;
            } else if (a == L"probe") {
                c = CliCommand::Probe;
            } else {
                return error(command || flag ? L"unexpected argument " + quoted(a)
                                             : L"unknown command " + quoted(a));
            }
            if (command) {
                return error(L"unexpected argument " + quoted(a) + L" (only one command allowed)");
            }
            command = c;
        }
    }

    if (flag && command) {
        return error(std::wstring(*flag == CliCommand::Version ? L"'--version'" : L"'--help'") +
                     L" can't be combined with a command");
    }
    const CliCommand chosen = flag ? *flag : command.value_or(CliCommand::Help);
    if ((ipGiven || waitGiven || r.yes) && chosen != CliCommand::Pair) {
        return error(std::wstring(ipGiven     ? L"'--ip'"
                                  : waitGiven ? L"'--wait'"
                                              : L"'--yes'") +
                     L" is only valid with the 'pair' command");
    }
    r.command = chosen;
    return r;
}

std::string versionString() {
    return "lanrd-host " LANRD_VERSION;
}

std::string usageText() {
    return "Usage: lanrd-host [--data-dir <path>] <command>\n"
           "\n"
           "Commands:\n"
           "  run                     Run the host.\n"
           "  pair [--ip <addr>]      Pair a phone: show a QR code, then approve the phone here.\n"
           "                          Stop `run` first.\n"
           "                          [--wait <seconds>] [--yes: approve without asking]\n"
           "  probe                   Test screen capture and each encoder; write probe.json.\n"
           "  --version               Print the version.\n"
           "  --help                  Print this help.\n"
           "\n"
           "--data-dir defaults to %APPDATA%\\lanrd.\n";
}

}  // namespace lanrd::host
