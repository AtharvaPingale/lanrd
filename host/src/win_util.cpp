#include "win_util.h"

namespace lanrd::win {

std::wstring errorMessage(std::wstring_view what, DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD length = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring text = length != 0 ? std::wstring(buffer, length) : L"unknown error";
    if (buffer != nullptr) {
        ::LocalFree(buffer);
    }
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    return std::wstring(what) + L" failed: " + text + L" (" + std::to_wstring(code) + L")";
}

std::wstring lastErrorMessage(std::wstring_view what) {
    return errorMessage(what, ::GetLastError());
}

void setCurrentThreadName(const wchar_t* name) noexcept {
    ::SetThreadDescription(::GetCurrentThread(), name);
}

}  // namespace lanrd::win
