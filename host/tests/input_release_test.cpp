// PLAN.md P4.5: every session-end path releases held input, checked with a real InputInjector
// on a recording sink, driven through StreamController on a fake clock.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "input_injector.h"
#include "stream_controller.h"

namespace {

using namespace std::chrono_literals;
using namespace lanrd;
using namespace lanrd::host;

class RecordingSink : public IInputSink {
public:
    void send(std::span<INPUT> inputs) override {
        all.insert(all.end(), inputs.begin(), inputs.end());
    }
    int keyUps(WORD vk) const {
        int n = 0;
        for (const INPUT& in : all) {
            n += in.type == INPUT_KEYBOARD && in.ki.wVk == vk && (in.ki.dwFlags & KEYEVENTF_KEYUP)
                     ? 1
                     : 0;
        }
        return n;
    }
    int leftUps() const {
        int n = 0;
        for (const INPUT& in : all) {
            n += in.type == INPUT_MOUSE && (in.mi.dwFlags & MOUSEEVENTF_LEFTUP) ? 1 : 0;
        }
        return n;
    }
    std::vector<INPUT> all;
};

struct Quiet : EncoderControl, VideoControl, CaptureProbe, DisplayInfo {
    bool fallBack() override { return false; }
    std::optional<std::uint64_t> start(std::uint16_t, std::uint16_t) override { return 1; }
    void stop() override {}
    std::uint32_t resetVideo(std::uint64_t) override { return 0; }
    void beginEpoch(std::uint8_t) override {}
    void start(std::uint64_t) override {}
    void cancel() override {}
    std::optional<Size> outputSize() override { return Size{1920, 1080}; }
};

class Releaser : public InputReleaser {
public:
    explicit Releaser(InputInjector& i) : injector(i) {}
    void releaseAll() override { injector.releaseAll(); }
    InputInjector& injector;
};

class NullLink : public SessionLink {
public:
    bool send(wire::ControlMessage) override { return true; }
    void close(CloseReason) override {}
    void markStreaming() override {}
};

class InputReleaseTest : public ::testing::Test {
protected:
    InputReleaseTest()
        : injector_(sink_, CoordMapper({0, 0, 1920, 1080}, {0, 0, 1920, 1080}),
                    [](std::uint16_t vk) { return vk; }),
          releaser_(injector_),
          controller_(StreamController::Deps{quiet_, quiet_, quiet_, quiet_, releaser_, sessions_},
                      StreamController::Settings{}) {}

    std::shared_ptr<NullLink> install() {
        auto l = std::make_shared<NullLink>();
        AuthenticatedInfo info;
        info.hello.videoPort = 9000;
        controller_.post(event::SessionAuthenticated{l, info});
        controller_.process(now_);
        return l;
    }

    // What a client might be holding when its session ends: Ctrl and a dragged left button.
    void hold() {
        sink_.all.clear();
        injector_.key(VK_CONTROL, 0x1D, true, false);
        injector_.button(1, true, 100, 100);
        ASSERT_EQ(injector_.heldKeys(), 1u);
        ASSERT_EQ(injector_.heldButtons(), 1u);
    }

    void expectReleased() {
        EXPECT_EQ(sink_.keyUps(VK_CONTROL), 1);
        EXPECT_EQ(sink_.leftUps(), 1);
        EXPECT_EQ(injector_.heldKeys(), 0u);
        EXPECT_EQ(injector_.heldButtons(), 0u);
    }

    RecordingSink sink_;
    InputInjector injector_;
    Releaser releaser_;
    Quiet quiet_;
    ActiveSessionSlot sessions_;
    StreamController controller_;
    SteadyTime now_ = SteadyTime(100s);
};

// STOP, a socket close and a keepalive timeout all reach StreamController as LinkClosed.
TEST_F(InputReleaseTest, StopSocketCloseAndKeepaliveTimeoutRelease) {
    for (const CloseReason reason :
         {CloseReason::Stop, CloseReason::PeerClosed, CloseReason::KeepaliveTimeout}) {
        auto l = install();
        hold();
        controller_.post(event::LinkClosed{l, reason});
        controller_.process(now_);
        expectReleased();
        EXPECT_FALSE(controller_.hasSession()) << closeReasonName(reason);
    }
}

TEST_F(InputReleaseTest, ReplacementReleasesTheOldSessionsInput) {
    install();
    hold();
    install();  // A second client authenticates.
    expectReleased();
    EXPECT_EQ(controller_.sessionGen(), 2u);
}

TEST_F(InputReleaseTest, StartTimeoutReleases) {
    install();
    hold();
    now_ += kStartTimeout;
    controller_.process(now_);
    expectReleased();
    EXPECT_FALSE(controller_.hasSession());
}

TEST_F(InputReleaseTest, NothingHeldSendsNothing) {
    auto l = install();
    sink_.all.clear();
    controller_.post(event::LinkClosed{l, CloseReason::Stop});
    controller_.process(now_);
    EXPECT_TRUE(sink_.all.empty());
}

}  // namespace
