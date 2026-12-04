#pragma once

#include <windows.h>

#include <memory>
#include <string>
#include <string_view>
#include <type_traits>

namespace lanrd::win {

// RAII owner for a Win32 HANDLE (PLAN.md section 8). Treats INVALID_HANDLE_VALUE as empty.
struct HandleCloser {
    void operator()(HANDLE h) const noexcept {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            ::CloseHandle(h);
        }
    }
};
using UniqueHandle = std::unique_ptr<std::remove_pointer_t<HANDLE>, HandleCloser>;

inline UniqueHandle makeHandle(HANDLE h) noexcept {
    return UniqueHandle(h == INVALID_HANDLE_VALUE ? nullptr : h);
}

// "<what> failed: <system message> (<code>)" for the given Win32 error code.
std::wstring errorMessage(std::wstring_view what, DWORD code);

// errorMessage(what, GetLastError()).
std::wstring lastErrorMessage(std::wstring_view what);

// Names the calling thread for debuggers and crash dumps (PLAN.md section 8). Best effort.
void setCurrentThreadName(const wchar_t* name) noexcept;

}  // namespace lanrd::win
