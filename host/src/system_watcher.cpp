#include "system_watcher.h"

#include <exception>
#include <memory>
#include <type_traits>
#include <utility>

#include <spdlog/spdlog.h>
#include <wtsapi32.h>

#include "utf.h"
#include "win_util.h"

namespace lanrd::host {
namespace {

constexpr wchar_t kWindowClass[] = L"lanrd.SystemWatcher";
constexpr UINT_PTR kPollTimer = 1;
constexpr UINT_PTR kDisplayTimer = 2;

}  // namespace

HDESK WinDesktopApi::openInput() {
    return ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
}

std::optional<std::wstring> WinDesktopApi::name(HDESK desktop) {
    wchar_t buffer[256] = {};
    DWORD needed = 0;
    if (!::GetUserObjectInformationW(desktop, UOI_NAME, buffer, sizeof(buffer) - sizeof(wchar_t),
                                     &needed)) {
        return std::nullopt;
    }
    return std::wstring(buffer);
}

void WinDesktopApi::close(HDESK desktop) {
    ::CloseDesktop(desktop);
}

bool secureDesktopActive(DesktopApi& api) {
    const auto closer = [&api](HDESK d) { api.close(d); };
    const std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(closer)> desktop(api.openInput(),
                                                                                  closer);
    if (!desktop) {
        return true;
    }
    const auto name = api.name(desktop.get());
    return !name || *name != L"Default";
}

void pumpMessages() {
    MSG msg;
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        ::DispatchMessageW(&msg);
    }
}

SystemWatcher::SystemWatcher(Post post, DesktopApi& desktop, Options options)
    : post_(std::move(post)), desktop_(desktop), options_(options) {}

SystemWatcher::~SystemWatcher() {
    if (window_ == nullptr) {
        return;
    }
    if (sessionNotifications_) {
        ::WTSUnRegisterSessionNotification(window_);
    }
    ::DestroyWindow(window_);  // Also ends its timers.
}

bool SystemWatcher::start(std::wstring& error) {
    const HINSTANCE instance = ::GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = &SystemWatcher::windowProc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    if (!::RegisterClassW(&wc) && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = win::lastErrorMessage(L"RegisterClass");
        return false;
    }
    // A hidden top-level window: message-only windows don't get WM_DISPLAYCHANGE.
    window_ = ::CreateWindowExW(0, kWindowClass, L"lanrd", WS_OVERLAPPED, 0, 0, 0, 0, nullptr,
                                nullptr, instance, nullptr);
    if (window_ == nullptr) {
        error = win::lastErrorMessage(L"CreateWindowEx");
        return false;
    }
    // Set after creation, so messages sent during it are ignored.
    ::SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    sessionNotifications_ =
        ::WTSRegisterSessionNotification(window_, NOTIFY_FOR_THIS_SESSION) != FALSE;
    if (!sessionNotifications_) {
        // The secure-desktop poll still sees a locked screen.
        spdlog::warn("system watcher: {}",
                     toUtf8(win::lastErrorMessage(L"WTSRegisterSessionNotification")));
    }
    if (!::SetTimer(window_, kPollTimer, static_cast<UINT>(options_.pollInterval.count()),
                    nullptr)) {
        error = win::lastErrorMessage(L"SetTimer");
        return false;
    }
    poll();
    return true;
}

LRESULT CALLBACK SystemWatcher::windowProc(HWND window, UINT message, WPARAM wParam,
                                           LPARAM lParam) {
    auto* self = reinterpret_cast<SystemWatcher*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self != nullptr) {
        try {
            self->onMessage(message, wParam);
        } catch (const std::exception& e) {
            spdlog::critical("system watcher: {}", e.what());
        } catch (...) {
            spdlog::critical("system watcher: unknown exception");
        }
    }
    return ::DefWindowProcW(window, message, wParam, lParam);
}

void SystemWatcher::onMessage(UINT message, WPARAM wParam) {
    switch (message) {
        case WM_DISPLAYCHANGE:
            // Recorded at once, for exit classification; the restart waits for the debounce.
            post_(event::CaptureTransition{});
            ::SetTimer(window_, kDisplayTimer, static_cast<UINT>(options_.displayDebounce.count()),
                       nullptr);
            break;
        case WM_WTSSESSION_CHANGE:
            if (wParam == WTS_SESSION_LOCK || wParam == WTS_SESSION_UNLOCK) {
                const bool locked = wParam == WTS_SESSION_LOCK;
                spdlog::info("system watcher: session {}", locked ? "locked" : "unlocked");
                post_(event::Lock{LockSource::Session, locked});
            }
            break;
        case WM_TIMER:
            if (wParam == kPollTimer) {
                poll();
            } else if (wParam == kDisplayTimer) {
                ::KillTimer(window_, kDisplayTimer);
                spdlog::info("system watcher: display changed");
                post_(event::DisplayChanged{});
            }
            break;
        default:
            break;
    }
}

void SystemWatcher::poll() {
    const bool secure = secureDesktopActive(desktop_);
    if (secure != secureDesktop_) {
        secureDesktop_ = secure;
        spdlog::info("system watcher: secure desktop {}", secure ? "active" : "gone");
        post_(event::Lock{LockSource::SecureDesktop, secure});
    }
}

}  // namespace lanrd::host
