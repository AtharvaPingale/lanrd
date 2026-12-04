#include "stream_controller.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace std::chrono_literals;
using namespace lanrd;
using namespace lanrd::host;
using Log = std::vector<std::string>;
using Phase = StreamController::Phase;

// Every fake appends to one log, so tests can check the exact order of calls.
struct Fakes : EncoderControl, VideoControl, CaptureProbe, DisplayInfo, InputReleaser {
    std::optional<std::uint64_t> start(std::uint16_t w, std::uint16_t h) override {
        log.push_back("encoder.start " + std::to_string(w) + "x" + std::to_string(h));
        if (failLaunch) {
            return std::nullopt;
        }
        return ++launches;
    }
    void stop() override { log.push_back("encoder.stop"); }
    bool fallBack() override {
        log.push_back("encoder.fallBack");
        return fallbacksLeft-- > 0;
    }
    std::uint32_t resetVideo(std::uint64_t gen) override {
        log.push_back("video.reset " + std::to_string(gen));
        return nextFrameId;
    }
    void beginEpoch(std::uint8_t epoch) override {
        log.push_back("video.begin " + std::to_string(epoch));
    }
    void start(std::uint64_t probeId) override {
        log.push_back("probe.start " + std::to_string(probeId));
    }
    void cancel() override { log.push_back("probe.cancel"); }
    std::optional<Size> outputSize() override {
        if (!displayOk) {
            return std::nullopt;
        }
        return Size{3440, 1440};
    }
    void releaseAll() override { log.push_back("input.releaseAll"); }

    Log log;
    std::uint64_t launches = 0;
    std::uint32_t nextFrameId = 0;
    bool failLaunch = false;
    bool displayOk = true;
    int fallbacksLeft = 10;
};

class FakeLink : public SessionLink {
public:
    FakeLink(Log& log, std::string name) : log_(log), name_(std::move(name)) {}
    bool send(wire::ControlMessage m) override {
        if (const auto* sc = std::get_if<wire::StreamConfig>(&m)) {
            log_.push_back(name_ + ".STREAM_CONFIG " + std::to_string(sc->epoch) + " " +
                           std::to_string(sc->firstFrameId) + " " + std::to_string(sc->width) +
                           "x" + std::to_string(sc->height));
            configs.push_back(*sc);
        } else if (const auto* e = std::get_if<wire::Error>(&m)) {
            log_.push_back(name_ + ".ERROR " + std::to_string(e->code));
        } else {
            log_.push_back(name_ + ".other");
        }
        return true;
    }
    void close(CloseReason r) override {
        log_.push_back(name_ + ".close " + std::string(closeReasonName(r)));
    }
    void markStreaming() override { log_.push_back(name_ + ".streaming"); }

    std::vector<wire::StreamConfig> configs;

private:
    Log& log_;
    std::string name_;
};

const std::string kCaptureLost =
    ".ERROR " + std::to_string(static_cast<int>(wire::ErrorCode::CaptureLost));

class StreamControllerTest : public ::testing::Test {
protected:
    StreamControllerTest()
        : controller_(StreamController::Deps{fakes_, fakes_, fakes_, fakes_, fakes_, sessions_},
                      StreamController::Settings{60, 20000, 9001}) {}

    std::shared_ptr<FakeLink> link(const std::string& name) {
        return std::make_shared<FakeLink>(fakes_.log, name);
    }

    AuthenticatedInfo info(std::uint16_t videoPort = 9000) {
        AuthenticatedInfo i;
        i.hello.videoPort = videoPort;
        i.peerIp = 0xC0A80117;
        i.localIp = 0xC0A80105;
        i.keys.video.fill(0x33);
        return i;
    }

    // Posts and processes at the current fake time; returns the calls it made.
    template <typename E>
    Log run(E event) {
        controller_.post(std::move(event));
        return step();
    }
    Log step() {
        const std::size_t before = fakes_.log.size();
        controller_.process(now_);
        return Log(fakes_.log.begin() + static_cast<std::ptrdiff_t>(before), fakes_.log.end());
    }
    Log advance(std::chrono::milliseconds d) {
        now_ += d;
        return step();
    }

    // A session that is streaming epoch 1, with the log cleared.
    std::shared_ptr<FakeLink> streaming() {
        auto a = link("a");
        run(event::SessionAuthenticated{a, info()});
        run(event::Start{a, 1});
        EXPECT_EQ(controller_.phase(), Phase::Streaming);
        fakes_.log.clear();
        return a;
    }

    Fakes fakes_;
    ActiveSessionSlot sessions_;
    StreamController controller_;
    SteadyTime now_ = SteadyTime(100s);
};

TEST_F(StreamControllerTest, InstallRunsTheStopSequenceThenTheStreamFlow) {
    fakes_.nextFrameId = 0;
    auto a = link("a");
    EXPECT_EQ(run(event::SessionAuthenticated{a, info()}),
              (Log{"encoder.stop", "video.reset 1", "a.STREAM_CONFIG 1 0 3440x1440"}));
    EXPECT_EQ(controller_.phase(), Phase::AwaitingStart);
    EXPECT_EQ(controller_.sessionGen(), 1u);
    const auto s = sessions_.load();
    ASSERT_TRUE(s);  // Published before S2, so VideoSender can pick up the new keys.
    EXPECT_EQ(s->sessionGen, 1u);
    EXPECT_EQ(s->clientIp, 0xC0A80117u);
    EXPECT_EQ(s->videoPort, 9000);
    EXPECT_EQ(s->localIp, 0xC0A80105u);
    EXPECT_EQ(s->keys.video, info().keys.video);
    ASSERT_EQ(a->configs.size(), 1u);
    EXPECT_EQ(a->configs[0].fps, 60);
    EXPECT_EQ(a->configs[0].bitrateKbps, 20000u);
    EXPECT_EQ(a->configs[0].inputPort, 9001);
    EXPECT_EQ(a->configs[0].codec, wire::kCodecH264);

    EXPECT_EQ(run(event::Start{a, 1}),
              (Log{"video.begin 1", "encoder.start 3440x1440", "a.streaming"}));
    EXPECT_EQ(controller_.phase(), Phase::Streaming);
}

TEST_F(StreamControllerTest, StartWithAStaleEpochOrFromAnotherLinkIsIgnored) {
    auto a = link("a");
    run(event::SessionAuthenticated{a, info()});
    EXPECT_TRUE(run(event::Start{a, 2}).empty());
    EXPECT_TRUE(run(event::Start{link("x"), 1}).empty());
    EXPECT_EQ(controller_.phase(), Phase::AwaitingStart);
    EXPECT_FALSE(run(event::Start{a, 1}).empty());
    EXPECT_TRUE(run(event::Start{a, 1}).empty());  // Already streaming.
}

TEST_F(StreamControllerTest, StartTimeoutEndsTheSession) {
    auto a = link("a");
    run(event::SessionAuthenticated{a, info()});
    EXPECT_EQ(controller_.nextDeadline(), now_ + kStartTimeout);
    EXPECT_TRUE(advance(kStartTimeout - 1ms).empty());
    EXPECT_EQ(advance(1ms),
              (Log{"encoder.stop", "video.reset 1", "input.releaseAll", "a.close host closed"}));
    EXPECT_FALSE(controller_.hasSession());
    EXPECT_FALSE(sessions_.load());
    EXPECT_TRUE(run(event::LinkClosed{a, CloseReason::HostClosed}).empty());
}

TEST_F(StreamControllerTest, SessionEnd) {
    auto a = streaming();
    EXPECT_EQ(run(event::LinkClosed{a, CloseReason::Stop}),
              (Log{"encoder.stop", "video.reset 1", "input.releaseAll", "a.close stop"}));
    EXPECT_FALSE(controller_.hasSession());
    EXPECT_FALSE(sessions_.load());
    EXPECT_EQ(controller_.phase(), Phase::Idle);
    EXPECT_FALSE(controller_.nextDeadline());
}

TEST_F(StreamControllerTest, ReplacementStopsTheOldSessionAndIncrementsSessionGen) {
    auto a = streaming();
    fakes_.nextFrameId = 0;
    auto b = link("b");
    EXPECT_EQ(run(event::SessionAuthenticated{b, info(9100)}),
              (Log{"encoder.stop", "video.reset 1", "input.releaseAll", "a.close replaced",
                   "encoder.stop", "video.reset 2", "b.STREAM_CONFIG 1 0 3440x1440"}));
    EXPECT_EQ(controller_.sessionGen(), 2u);
    EXPECT_EQ(sessions_.load()->sessionGen, 2u);
    EXPECT_EQ(sessions_.load()->videoPort, 9100);
    // The old connection's close is no longer the session's.
    EXPECT_TRUE(run(event::LinkClosed{a, CloseReason::Replaced}).empty());
    EXPECT_TRUE(run(event::Start{a, 1}).empty());
    EXPECT_EQ(run(event::Start{b, 1}),
              (Log{"video.begin 1", "encoder.start 3440x1440", "b.streaming"}));
}

TEST_F(StreamControllerTest, FirstFrameIdComesFromResetVideo) {
    auto a = streaming();
    fakes_.nextFrameId = 1234;
    run(event::DisplayChanged{});
    ASSERT_EQ(a->configs.size(), 2u);
    EXPECT_EQ(a->configs[1].epoch, 2);
    EXPECT_EQ(a->configs[1].firstFrameId, 1234u);
    EXPECT_EQ(controller_.firstFrameId(), 1234u);
}

TEST_F(StreamControllerTest, VideoPortZeroIsRefused) {
    auto a = link("a");
    EXPECT_EQ(run(event::SessionAuthenticated{a, info(0)}), (Log{"a.close protocol error"}));
    EXPECT_FALSE(controller_.hasSession());
}

TEST_F(StreamControllerTest, WhileLockedTriggersOnlySetRestartPending) {
    auto a = streaming();
    const std::string lost = "a" + kCaptureLost;
    EXPECT_EQ(run(event::Lock{LockSource::Session, true}),
              (Log{"encoder.stop", "video.reset 1", lost}));
    EXPECT_TRUE(controller_.locked());
    EXPECT_TRUE(controller_.restartPending());

    // Restart triggers while locked: S1-S3 only, no STREAM_CONFIG, no launch, no second ERROR.
    EXPECT_EQ(run(event::DisplayChanged{}), (Log{"encoder.stop", "video.reset 1"}));
    now_ += 3s;  // Past RESTART_MIN_INTERVAL, so the restart isn't deferred.
    EXPECT_EQ(run(event::RestartEncoder{a, 1}), (Log{"encoder.stop", "video.reset 1"}));
    EXPECT_EQ(run(event::Lock{LockSource::SecureDesktop, true}), Log{});
    EXPECT_EQ(run(event::Lock{LockSource::Session, false}), Log{});  // Secure desktop still on.

    // Unlock runs the flow exactly once.
    EXPECT_EQ(run(event::Lock{LockSource::SecureDesktop, false}),
              (Log{"encoder.stop", "video.reset 1", "a.STREAM_CONFIG 2 0 3440x1440"}));
    EXPECT_FALSE(controller_.restartPending());
    EXPECT_EQ(run(event::Start{a, 2}),
              (Log{"video.begin 2", "encoder.start 3440x1440", "a.streaming"}));
}

TEST_F(StreamControllerTest, InstallWhileLockedWaitsForUnlock) {
    run(event::Lock{LockSource::Session, true});
    EXPECT_FALSE(controller_.hasSession());
    auto a = link("a");
    EXPECT_EQ(run(event::SessionAuthenticated{a, info()}),
              (Log{"encoder.stop", "video.reset 1", "a" + kCaptureLost}));
    EXPECT_TRUE(controller_.restartPending());
    EXPECT_EQ(run(event::Lock{LockSource::Session, false}),
              (Log{"encoder.stop", "video.reset 1", "a.STREAM_CONFIG 1 0 3440x1440"}));
}

TEST_F(StreamControllerTest, ProbeFailureIsACaptureFailure) {
    auto a = streaming();
    EXPECT_EQ(run(event::EncoderExited{1, 1, false}), (Log{"probe.start 1"}));
    EXPECT_EQ(controller_.phase(), Phase::Classifying);
    EXPECT_EQ(run(event::ProbeFinished{1, false}), (Log{"a" + kCaptureLost}));
    EXPECT_EQ(controller_.encoderFailures(), 0);
    EXPECT_EQ(controller_.phase(), Phase::Backoff);
    EXPECT_EQ(controller_.nextDeadline(), now_ + 250ms);
    EXPECT_EQ(advance(250ms),
              (Log{"encoder.stop", "video.reset 1", "a.STREAM_CONFIG 2 0 3440x1440"}));
}

TEST_F(StreamControllerTest, ProbeSuccessIsAnEncoderFailure) {
    auto a = streaming();
    run(event::EncoderExited{1, 1, false});
    EXPECT_EQ(run(event::ProbeFinished{1, true}), Log{});  // No CAPTURE_LOST.
    EXPECT_EQ(controller_.encoderFailures(), 1);
    EXPECT_EQ(controller_.phase(), Phase::Backoff);
}

TEST_F(StreamControllerTest, ExitsWeCausedOrFromOldLaunchesAreIgnored) {
    streaming();
    EXPECT_TRUE(run(event::EncoderExited{1, 1, true}).empty());   // stopRequested
    EXPECT_TRUE(run(event::EncoderExited{7, 1, false}).empty());  // another launch
    EXPECT_EQ(controller_.phase(), Phase::Streaming);
}

TEST_F(StreamControllerTest, ExitSoonAfterADisplayChangeIsACaptureFailureWithoutAProbe) {
    auto a = streaming();
    run(event::DisplayChanged{});
    run(event::Start{a, 2});
    fakes_.log.clear();
    now_ += kCaptureEventWindow - 1ms;
    EXPECT_EQ(run(event::EncoderExited{2, 1, false}), (Log{"a" + kCaptureLost}));
    EXPECT_EQ(controller_.phase(), Phase::Backoff);
    EXPECT_EQ(controller_.encoderFailures(), 0);

    // Outside the window, the probe decides.
    advance(250ms);
    run(event::Start{a, 3});
    fakes_.log.clear();
    now_ += kCaptureEventWindow;
    EXPECT_EQ(run(event::EncoderExited{3, 1, false}), (Log{"probe.start 1"}));
}

TEST_F(StreamControllerTest, ADisplayChangeDuringTheProbeCancelsItAndCountsAsCapture) {
    auto a = streaming();
    run(event::EncoderExited{1, 1, false});
    const auto id = controller_.currentProbeId();
    EXPECT_EQ(run(event::CaptureTransition{}), (Log{"probe.cancel", "a" + kCaptureLost}));
    EXPECT_TRUE(run(event::ProbeFinished{id, true}).empty());
    EXPECT_EQ(controller_.encoderFailures(), 0);
    EXPECT_EQ(controller_.phase(), Phase::Backoff);
}

TEST_F(StreamControllerTest, ExitSoonAfterACaptureTransitionNeedsNoProbe) {
    auto a = streaming();
    EXPECT_TRUE(run(event::CaptureTransition{}).empty());  // The restart comes later.
    now_ += 100ms;
    EXPECT_EQ(run(event::EncoderExited{1, 1, false}), (Log{"a" + kCaptureLost}));
    EXPECT_EQ(controller_.encoderFailures(), 0);
}

TEST_F(StreamControllerTest, ANewStreamFlowMakesTheProbeStale) {
    auto a = streaming();
    run(event::EncoderExited{1, 1, false});
    const auto probeId = controller_.currentProbeId();
    now_ += 3s;  // Past RESTART_MIN_INTERVAL: the restart runs at once.
    const Log restart = run(event::RestartEncoder{a, 1});
    ASSERT_FALSE(restart.empty());
    EXPECT_EQ(restart[0], "probe.cancel");
    EXPECT_FALSE(controller_.probeRunning());
    EXPECT_TRUE(run(event::ProbeFinished{probeId, true}).empty());  // Late and stale.
    EXPECT_EQ(controller_.encoderFailures(), 0);
    EXPECT_EQ(controller_.phase(), Phase::AwaitingStart);
}

TEST_F(StreamControllerTest, ReplacementAndSessionEndMakeTheProbeStale) {
    auto a = streaming();
    run(event::EncoderExited{1, 1, false});
    auto id = controller_.currentProbeId();
    auto b = link("b");
    EXPECT_EQ(run(event::SessionAuthenticated{b, info()})[0], "probe.cancel");
    EXPECT_TRUE(run(event::ProbeFinished{id, true}).empty());
    EXPECT_EQ(controller_.encoderFailures(), 0);

    run(event::Start{b, 1});
    run(event::EncoderExited{2, 1, false});
    id = controller_.currentProbeId();
    EXPECT_EQ(run(event::LinkClosed{b, CloseReason::PeerClosed})[0], "probe.cancel");
    EXPECT_TRUE(run(event::ProbeFinished{id, false}).empty());
}

TEST_F(StreamControllerTest, ALockDuringTheProbeCancelsItAndCountsAsCapture) {
    auto a = streaming();
    run(event::EncoderExited{1, 1, false});
    const auto id = controller_.currentProbeId();
    EXPECT_EQ(run(event::Lock{LockSource::SecureDesktop, true}),
              (Log{"probe.cancel", "encoder.stop", "video.reset 1", "a" + kCaptureLost}));
    EXPECT_TRUE(run(event::ProbeFinished{id, true}).empty());
    EXPECT_EQ(controller_.encoderFailures(), 0);
    EXPECT_TRUE(controller_.restartPending());
}

TEST_F(StreamControllerTest, StartAndUnlockAreHandledWhileAProbeRuns) {
    auto a = streaming();
    run(event::Lock{LockSource::Session, true});
    run(event::Lock{LockSource::Session, false});
    run(event::Start{a, 2});
    fakes_.log.clear();
    now_ += kCaptureEventWindow;
    run(event::EncoderExited{2, 1, false});
    EXPECT_TRUE(controller_.probeRunning());
    EXPECT_TRUE(run(event::Start{a, 2}).empty());  // Handled (ignored), not blocked.
    run(event::Lock{LockSource::Session, true});
    EXPECT_FALSE(controller_.probeRunning());
    EXPECT_FALSE(run(event::Lock{LockSource::Session, false}).empty());
}

TEST_F(StreamControllerTest, AProbeThatTimesOutIsACaptureFailure) {
    auto a = streaming();
    run(event::EncoderExited{1, 1, false});
    EXPECT_EQ(controller_.nextDeadline(), now_ + kCaptureProbeTimeout);
    EXPECT_EQ(advance(kCaptureProbeTimeout), (Log{"probe.cancel", "a" + kCaptureLost}));
    EXPECT_EQ(controller_.phase(), Phase::Backoff);
}

TEST_F(StreamControllerTest, BackoffGrowsToFiveSecondsAndResetsAfterHealthyStreaming) {
    auto a = streaming();
    const std::chrono::milliseconds expected[] = {250ms, 500ms, 1000ms, 2000ms, 5000ms, 5000ms};
    std::uint64_t launch = 1;
    std::uint8_t epoch = 1;
    for (const auto delay : expected) {
        now_ += kCaptureEventWindow;
        run(event::EncoderExited{launch, 1, false});
        run(event::ProbeFinished{controller_.currentProbeId(), true});
        EXPECT_EQ(controller_.nextDeadline(), now_ + delay);
        advance(delay);
        ++epoch;
        run(event::Start{a, epoch});
        ++launch;
    }
    EXPECT_EQ(controller_.encoderFailures(), 0);  // Two fallbacks; the backoff kept growing.
    // CAPTURE_LOST was never sent: these were encoder failures.
    for (const auto& line : fakes_.log) {
        EXPECT_EQ(line.find("ERROR"), std::string::npos) << line;
    }
    advance(StreamController::kHealthyStreaming);
    EXPECT_EQ(controller_.encoderFailures(), 0);
    now_ += kCaptureEventWindow;
    run(event::EncoderExited{launch, 1, false});
    run(event::ProbeFinished{controller_.currentProbeId(), true});
    EXPECT_EQ(controller_.nextDeadline(), now_ + 250ms);
}

TEST_F(StreamControllerTest, ALaunchFailureIsAnEncoderFailure) {
    auto a = link("a");
    run(event::SessionAuthenticated{a, info()});
    fakes_.failLaunch = true;
    run(event::Start{a, 1});
    EXPECT_EQ(controller_.encoderFailures(), 1);
    EXPECT_EQ(controller_.phase(), Phase::Backoff);
}

TEST_F(StreamControllerTest, TheThirdEncoderFailureInARowFallsBack) {
    auto a = link("a");
    run(event::SessionAuthenticated{a, info()});
    fakes_.failLaunch = true;
    for (std::uint8_t epoch = 1; epoch <= 3; ++epoch) {
        const Log calls = run(event::Start{a, epoch});
        EXPECT_EQ(std::count(calls.begin(), calls.end(), "encoder.fallBack"), epoch == 3 ? 1 : 0);
        advance(5000ms);
    }
    EXPECT_EQ(controller_.encoderFailures(), 0);
    EXPECT_EQ(controller_.epoch(), 4);  // Still retrying, with the next encoder.
}

TEST_F(StreamControllerTest, CaptureFailuresNeverFallBack) {
    auto a = streaming();
    std::uint64_t launch = 1;
    std::uint8_t epoch = 1;
    for (int i = 0; i < 5; ++i) {
        now_ += kCaptureEventWindow;
        run(event::EncoderExited{launch++, 1, false});
        run(event::ProbeFinished{controller_.currentProbeId(), false});
        advance(5000ms);
        run(event::Start{a, ++epoch});
    }
    run(event::Lock{LockSource::Session, true});
    run(event::EncoderExited{launch, 1, false});
    EXPECT_EQ(std::count(fakes_.log.begin(), fakes_.log.end(), "encoder.fallBack"), 0);
    EXPECT_EQ(controller_.encoderFailures(), 0);
}

TEST_F(StreamControllerTest, WithNoEncoderLeftItSendsEncoderFailedAndStops) {
    const std::string failed =
        "a.ERROR " + std::to_string(static_cast<int>(wire::ErrorCode::EncoderFailed));
    fakes_.fallbacksLeft = 0;
    fakes_.failLaunch = true;
    auto a = link("a");
    run(event::SessionAuthenticated{a, info()});
    run(event::Start{a, 1});
    advance(5000ms);
    run(event::Start{a, 2});
    advance(5000ms);
    const Log calls = run(event::Start{a, 3});
    ASSERT_FALSE(calls.empty());
    EXPECT_EQ(calls.back(), failed);
    EXPECT_EQ(controller_.phase(), Phase::Failed);

    // Nothing restarts it, and the client is given time to disconnect.
    EXPECT_TRUE(run(event::RestartEncoder{a, 3}).empty());
    EXPECT_TRUE(run(event::DisplayChanged{}).empty());
    EXPECT_TRUE(run(event::Lock{LockSource::Session, true}).empty());
    EXPECT_TRUE(run(event::Lock{LockSource::Session, false}).empty());
    const Log closed = advance(StreamController::kEncoderFailedCloseDelay);
    ASSERT_FALSE(closed.empty());
    EXPECT_EQ(closed.back(), "a.close host closed");
    EXPECT_FALSE(controller_.hasSession());

    // A new session tries again.
    fakes_.failLaunch = false;
    auto b = link("b");
    run(event::SessionAuthenticated{b, info()});
    run(event::Start{b, 1});
    EXPECT_EQ(controller_.phase(), Phase::Streaming);
}

TEST_F(StreamControllerTest, AnUnreadableDisplayIsACaptureFailure) {
    auto a = link("a");
    fakes_.displayOk = false;
    EXPECT_EQ(run(event::SessionAuthenticated{a, info()}),
              (Log{"encoder.stop", "video.reset 1", "a" + kCaptureLost}));
    EXPECT_EQ(controller_.phase(), Phase::Backoff);
    fakes_.displayOk = true;
    EXPECT_EQ(advance(250ms),
              (Log{"encoder.stop", "video.reset 1", "a.STREAM_CONFIG 2 0 3440x1440"}));
}

TEST_F(StreamControllerTest, RestartEncoderIsDeferredAndMergedWithinTheMinInterval) {
    auto a = streaming();  // The flow for epoch 1 started at now_.
    now_ += 500ms;
    EXPECT_TRUE(run(event::RestartEncoder{a, 1}).empty());  // Deferred to +2000 ms.
    EXPECT_TRUE(run(event::RestartEncoder{a, 1}).empty());  // Merged.
    EXPECT_TRUE(advance(1499ms).empty());
    EXPECT_EQ(advance(1ms),
              (Log{"encoder.stop", "video.reset 1", "a.STREAM_CONFIG 2 0 3440x1440"}));
    EXPECT_TRUE(advance(1s).empty());  // Exactly once.
    EXPECT_EQ(a->configs.size(), 2u);
}

TEST_F(StreamControllerTest, RestartEncoderForAnotherEpochIsIgnored) {
    auto a = streaming();
    now_ += 3s;
    EXPECT_TRUE(run(event::RestartEncoder{a, 2}).empty());
    EXPECT_TRUE(run(event::RestartEncoder{a, 0}).empty());
    EXPECT_EQ(run(event::RestartEncoder{a, 1}),
              (Log{"encoder.stop", "video.reset 1", "a.STREAM_CONFIG 2 0 3440x1440"}));
}

TEST_F(StreamControllerTest, ADeferredRestartWhoseEpochWentStaleDoesNotRun) {
    auto a = streaming();
    now_ += 500ms;
    run(event::RestartEncoder{a, 1});  // Deferred.
    run(event::DisplayChanged{});      // A newer epoch (2) in the meantime.
    run(event::Start{a, 2});
    fakes_.log.clear();
    EXPECT_TRUE(advance(1500ms).empty());
    EXPECT_EQ(a->configs.size(), 2u);
}

TEST_F(StreamControllerTest, TheEpochWraps) {
    auto a = streaming();
    for (int i = 0; i < 255; ++i) {
        run(event::DisplayChanged{});
    }
    EXPECT_EQ(controller_.epoch(), 0);  // 1 + 255, wrapped.
    run(event::DisplayChanged{});
    EXPECT_EQ(controller_.epoch(), 1);
}

TEST(StreamControllerThreadTest, RunsPostedEventsAndTimers) {
    Fakes fakes;
    ActiveSessionSlot sessions;
    StreamController controller(StreamController::Deps{fakes, fakes, fakes, fakes, fakes, sessions},
                                StreamController::Settings{});
    Log linkLog;
    auto a = std::make_shared<FakeLink>(linkLog, "a");
    {
        StreamControllerThread thread(controller);
        AuthenticatedInfo info;
        info.hello.videoPort = 9000;
        controller.post(event::SessionAuthenticated{a, info});
        // The session is published and STREAM_CONFIG sent in one handler, so once the
        // (atomic) slot is set, stopping the thread leaves the config in place.
        const auto end = std::chrono::steady_clock::now() + 2s;
        while (!sessions.load() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(1ms);
        }
        thread.stop();
    }
    EXPECT_EQ(a->configs.size(), 1u);
}

TEST_F(StreamControllerTest, OnlyTheActiveSessionsLinkIsActive) {
    auto a = link("a");
    EXPECT_FALSE(controller_.isActiveLink(a.get()));
    run(event::SessionAuthenticated{a, info()});
    EXPECT_TRUE(controller_.isActiveLink(a.get()));
    auto b = link("b");
    EXPECT_FALSE(controller_.isActiveLink(b.get()));  // Authenticated, not yet installed.
    run(event::SessionAuthenticated{b, info()});
    EXPECT_FALSE(controller_.isActiveLink(a.get()));  // Replaced: its input is dropped now.
    EXPECT_TRUE(controller_.isActiveLink(b.get()));
    run(event::LinkClosed{b, CloseReason::Stop});
    EXPECT_FALSE(controller_.isActiveLink(b.get()));
    EXPECT_FALSE(controller_.isActiveLink(nullptr));
}

}  // namespace
