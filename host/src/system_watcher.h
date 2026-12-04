#pragma once

// SystemWatcher (PLAN.md 6.1.9): a hidden top-level window that turns display changes,
// session lock/unlock and the secure desktop (UAC prompts) into StreamController events. It
// belongs to the thread that calls start(), which must pump that thread's messages.

#include <windows.h>

#include <chrono>
#include <functional>
#include <optional>
#include <string>

#include "lanrd/constants.h"

#include "stream_controller.h"

namespace lanrd::host {

// WM_DISPLAYCHANGE often arrives several times for one change.
inline constexpr std::chrono::milliseconds kDisplayChangeDebounce{500};

// The three desktop calls the secure-desktop poll makes, so tests can fake them.
class DesktopApi {
public:
    virtual ~DesktopApi() = default;
    virtual HDESK openInput() = 0;  // nullptr if the input desktop can't be opened.
    virtual std::optional<std::wstring> name(HDESK desktop) = 0;
    virtual void close(HDESK desktop) = 0;
};

class WinDesktopApi final : public DesktopApi {
public:
    HDESK openInput() override;
    std::optional<std::wstring> name(HDESK desktop) override;
    void close(HDESK desktop) override;
};

// True unless the input desktop opens and is named "Default". Closes what it opens.
bool secureDesktopActive(DesktopApi& api);

// Dispatches every message waiting for this thread.
void pumpMessages();

class SystemWatcher {
public:
    using Post = std::function<void(StreamEvent)>;
    struct Options {
        std::chrono::milliseconds pollInterval = kDesktopPollInterval;
        std::chrono::milliseconds displayDebounce = kDisplayChangeDebounce;
    };

    SystemWatcher(Post post, DesktopApi& desktop, Options options);
    ~SystemWatcher();
    SystemWatcher(const SystemWatcher&) = delete;
    SystemWatcher& operator=(const SystemWatcher&) = delete;

    // Creates the window, registers for session notifications, polls once and starts the
    // poll timer. False if the window or the poll timer couldn't be created.
    bool start(std::wstring& error);

    HWND window() const { return window_; }

private:
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    void onMessage(UINT message, WPARAM wParam);
    void poll();

    Post post_;
    DesktopApi& desktop_;
    Options options_;
    HWND window_ = nullptr;
    bool sessionNotifications_ = false;
    bool secureDesktop_ = false;
};

}  // namespace lanrd::host
