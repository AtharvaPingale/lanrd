// PLAN.md P5.1 and 9.1: the secure-desktop poll closes every handle it opens, and the hidden
// window turns messages into StreamController events (display changes debounced).

#include "system_watcher.h"

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <wtsapi32.h>

namespace {

using namespace std::chrono_literals;
using namespace lanrd::host;
using Log = std::vector<std::string>;

class FakeDesktop : public DesktopApi {
public:
    HDESK openInput() override {
        if (!openable) {
            return nullptr;
        }
        ++opened;
        return reinterpret_cast<HDESK>(static_cast<INT_PTR>(1));
    }
    std::optional<std::wstring> name(HDESK) override { return desktopName; }
    void close(HDESK) override { ++closed; }

    bool openable = true;
    std::optional<std::wstring> desktopName = L"Default";
    int opened = 0;
    int closed = 0;
};

std::string describe(const StreamEvent& e) {
    if (const auto* l = std::get_if<event::Lock>(&e)) {
        return std::string(l->source == LockSource::Session ? "session " : "secure ") +
               (l->locked ? "locked" : "unlocked");
    }
    if (std::holds_alternative<event::CaptureTransition>(e)) {
        return "transition";
    }
    return std::holds_alternative<event::DisplayChanged>(e) ? "display" : "other";
}

TEST(SecureDesktop, ClosesEveryHandleOnEveryPath) {
    FakeDesktop d;
    EXPECT_FALSE(secureDesktopActive(d));
    d.desktopName = L"Winlogon";
    EXPECT_TRUE(secureDesktopActive(d));
    d.desktopName.reset();  // The name can't be read.
    EXPECT_TRUE(secureDesktopActive(d));
    EXPECT_EQ(d.opened, 3);
    EXPECT_EQ(d.closed, 3);
    d.openable = false;
    EXPECT_TRUE(secureDesktopActive(d));
    EXPECT_EQ(d.closed, 3);  // Nothing to close.
}

class SystemWatcherTest : public ::testing::Test {
protected:
    SystemWatcherTest()
        : watcher_([this](StreamEvent e) { log_.push_back(describe(e)); }, desktop_,
                   SystemWatcher::Options{20ms, 80ms}) {
        std::wstring error;
        started_ = watcher_.start(error);
    }

    // Pumps messages until `count` events are logged, or `timeout`.
    void pumpUntil(std::size_t count, std::chrono::milliseconds timeout) {
        const auto end = std::chrono::steady_clock::now() + timeout;
        while (log_.size() < count && std::chrono::steady_clock::now() < end) {
            pumpMessages();
            std::this_thread::sleep_for(2ms);
        }
    }

    Log log_;
    FakeDesktop desktop_;
    SystemWatcher watcher_;
    bool started_ = false;
};

TEST_F(SystemWatcherTest, SessionLockAndUnlockArePosted) {
    ASSERT_TRUE(started_);
    ::SendMessageW(watcher_.window(), WM_WTSSESSION_CHANGE, WTS_SESSION_LOCK, 0);
    ::SendMessageW(watcher_.window(), WM_WTSSESSION_CHANGE, WTS_SESSION_LOGON, 0);  // Ignored.
    ::SendMessageW(watcher_.window(), WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0);
    EXPECT_EQ(log_, (Log{"session locked", "session unlocked"}));
}

TEST_F(SystemWatcherTest, ThePollPostsOnlyChanges) {
    ASSERT_TRUE(started_);
    EXPECT_TRUE(log_.empty());
    desktop_.openable = false;  // A UAC prompt.
    pumpUntil(1, 2s);
    pumpUntil(2, 100ms);  // Further polls post nothing.
    EXPECT_EQ(log_, (Log{"secure locked"}));
    desktop_.openable = true;
    pumpUntil(2, 2s);
    EXPECT_EQ(log_, (Log{"secure locked", "secure unlocked"}));
    EXPECT_EQ(desktop_.opened, desktop_.closed);
}

TEST_F(SystemWatcherTest, DisplayChangesAreRecordedAtOnceAndRestartOnce) {
    ASSERT_TRUE(started_);
    ::SendMessageW(watcher_.window(), WM_DISPLAYCHANGE, 32, 0);
    ::SendMessageW(watcher_.window(), WM_DISPLAYCHANGE, 32, 0);
    EXPECT_EQ(log_, (Log{"transition", "transition"}));
    pumpUntil(3, 2s);
    pumpUntil(4, 200ms);  // One restart for both.
    EXPECT_EQ(log_, (Log{"transition", "transition", "display"}));
}

}  // namespace
