#pragma once

#include <span>
#include <string>
#include <string_view>

namespace lanrd::host {

// Quotes one argument so that the MSVCRT (and MinGW) command-line parser, and
// CommandLineToArgvW, recover it exactly (PLAN.md 6.1.2). Arguments without spaces, tabs,
// newlines, vertical tabs, or double quotes, and not empty, are returned unchanged.
std::wstring quoteArgument(std::wstring_view arg);

// Program name followed by each quoted argument, separated by spaces. The program name follows
// the CRT's argv[0] rules: it's wrapped in quotes if it contains a space or tab, and it may not
// contain a double quote (throws std::invalid_argument).
std::wstring buildCommandLine(std::wstring_view program, std::span<const std::wstring> args);

}  // namespace lanrd::host
