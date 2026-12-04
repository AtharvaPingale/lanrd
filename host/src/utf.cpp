#include "utf.h"

#include <windows.h>

#include <climits>
#include <stdexcept>

namespace lanrd {

std::string toUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    if (text.size() > static_cast<size_t>(INT_MAX)) {
        throw std::length_error("toUtf8: input too long");
    }
    const int inLen = static_cast<int>(text.size());
    const int outLen =
        ::WideCharToMultiByte(CP_UTF8, 0, text.data(), inLen, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(outLen), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), inLen, out.data(), outLen, nullptr, nullptr);
    return out;
}

std::wstring fromUtf8(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    if (text.size() > static_cast<size_t>(INT_MAX)) {
        throw std::length_error("fromUtf8: input too long");
    }
    const int inLen = static_cast<int>(text.size());
    const int outLen =
        ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), inLen, nullptr, 0);
    if (outLen == 0) {
        throw std::invalid_argument("invalid UTF-8");
    }
    std::wstring out(static_cast<size_t>(outLen), L'\0');
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), inLen, out.data(), outLen);
    return out;
}

}  // namespace lanrd
