#include "cmdline_quote.h"

#include <stdexcept>

namespace lanrd::host {

std::wstring quoteArgument(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(arg);
    }

    std::wstring out;
    out.reserve(arg.size() + 2);
    out.push_back(L'"');
    for (size_t i = 0;; ++i) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++i;
            ++backslashes;
        }
        if (i == arg.size()) {
            // Double trailing backslashes so they don't escape the closing quote.
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            // Double the backslashes before a quote, then escape the quote itself.
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            // Backslashes not followed by a quote are literal.
            out.append(backslashes, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}

std::wstring buildCommandLine(std::wstring_view program, std::span<const std::wstring> args) {
    if (program.empty()) {
        throw std::invalid_argument("buildCommandLine: empty program name");
    }
    if (program.find(L'"') != std::wstring_view::npos) {
        throw std::invalid_argument("buildCommandLine: program name contains a double quote");
    }
    std::wstring line;
    if (program.find_first_of(L" \t") != std::wstring_view::npos) {
        line = L"\"" + std::wstring(program) + L"\"";
    } else {
        line = std::wstring(program);
    }
    for (const std::wstring& a : args) {
        line.push_back(L' ');
        line += quoteArgument(a);
    }
    return line;
}

}  // namespace lanrd::host
