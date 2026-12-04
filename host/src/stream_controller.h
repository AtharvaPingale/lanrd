#pragma once

// StreamController (PLAN.md 5.7, 6.1.3, 6.1.6, 6.1.9): the encoder-supervisor thread. Every
// request (session installed or closed, START, RESTART_ENCODER, lock/unlock, display change,
// FFmpeg exit, capture-probe result) is posted to it as an event, so stream flows never
// overlap. It owns session_gen, the epoch, the locked and restart-pending flags, exit
// classification, backoff and the RESTART_ENCODER rate limit, and publishes the ActiveSession.
//
// The core is synchronous: post() queues events and process(now) handles them and any due
// timers. Tests drive it with a fake clock; StreamControllerThread runs it for real. Only S1
// (bounded by FFMPEG_STOP_TIMEOUT) and S2 (one rtp-rx loop iteration) may block it.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>

#include "lanrd/constants.h"
#include "lanrd/wire.h"

#include "active_session.h"
#include "connection.h"
#include "session_link.h"

namespace lanrd::host {

using SteadyTime = std::chrono::steady_clock::time_point;

// --- What StreamController drives ---

class EncoderControl {
public:
    virtual ~EncoderControl() = default;
    // Launches FFmpeg for this output size; the launch id, or nullopt if it couldn't start.
    virtual std::optional<std::uint64_t> start(std::uint16_t width, std::uint16_t height) = 0;
    // S1: terminate the current launch and wait up to FFMPEG_STOP_TIMEOUT.
    virtual void stop() = 0;
    // Selects the next working encoder for later launches. False if none is left; the
    // selection then goes back to the first, for the next session.
    virtual bool fallBack() = 0;
};

class VideoControl {
public:
    virtual ~VideoControl() = default;
    // S2: rtp-rx ResetVideo; returns the next frame_id.
    virtual std::uint32_t resetVideo(std::uint64_t sessionGen) = 0;
    virtual void beginEpoch(std::uint8_t epoch) = 0;
};

class CaptureProbe {
public:
    virtual ~CaptureProbe() = default;
    // Starts the capture probe without blocking; its result is posted as ProbeFinished.
    virtual void start(std::uint64_t probeId) = 0;
    // Terminates an outstanding probe (its result, if any, will be ignored).
    virtual void cancel() = 0;
};

class DisplayInfo {
public:
    virtual ~DisplayInfo() = default;
    struct Size {
        std::uint16_t width = 0;
        std::uint16_t height = 0;
    };
    // The captured output's current size, or nullopt if DXGI can't read it.
    virtual std::optional<Size> outputSize() = 0;
};

class InputReleaser {
public:
    virtual ~InputReleaser() = default;
    virtual void releaseAll() = 0;
};

// --- Events ---

enum class LockSource { Session, SecureDesktop };

namespace event {
struct SessionAuthenticated {
    std::shared_ptr<SessionLink> link;
    AuthenticatedInfo info;
};
struct LinkClosed {
    std::shared_ptr<SessionLink> link;
    CloseReason reason;
};
struct Start {
    std::shared_ptr<SessionLink> link;
    std::uint8_t epoch;
};
struct RestartEncoder {
    std::shared_ptr<SessionLink> link;
    std::uint8_t epoch;
};
struct Lock {
    LockSource source;
    bool locked;
};
struct CaptureTransition {};  // A display change was just seen.
struct DisplayChanged {};     // Debounced: restart the stream.
struct EncoderExited {
    std::uint64_t launchId;
    std::uint32_t exitCode;
    bool stopRequested;
};
struct ProbeFinished {
    std::uint64_t probeId;
    bool captureWorks;
};
}  // namespace event

using StreamEvent = std::variant<event::SessionAuthenticated, event::LinkClosed, event::Start,
                                 event::RestartEncoder, event::Lock, event::CaptureTransition,
                                 event::DisplayChanged, event::EncoderExited, event::ProbeFinished>;

class StreamController {
public:
    struct Settings {
        std::uint8_t fps = 60;
        std::uint32_t bitrateKbps = 20000;
        std::uint16_t inputPort = kHostInputPort;
    };

    struct Deps {
        EncoderControl& encoder;
        VideoControl& video;
        CaptureProbe& probe;
        DisplayInfo& display;
        InputReleaser& input;
        ActiveSessionSlot& sessions;
    };

    enum class Phase {
        Idle,           // No session, or waiting for unlock.
        AwaitingStart,  // STREAM_CONFIG sent; waiting for START(epoch).
        Streaming,      // FFmpeg running for the current epoch.
        Classifying,    // FFmpeg exited; the capture probe is running.
        Backoff,        // Waiting to retry the stream flow.
        Failed,         // ENCODER_FAILED was sent; nothing more is streamed to this session.
    };

    // Retry delays after an unexpected FFmpeg exit (PLAN.md 6.1.3).
    static constexpr std::chrono::milliseconds kBackoff[] = {
        std::chrono::milliseconds(250), std::chrono::milliseconds(500),
        std::chrono::milliseconds(1000), std::chrono::milliseconds(2000),
        std::chrono::milliseconds(5000)};
    static constexpr auto kHealthyStreaming = std::chrono::seconds(10);
    // Encoder failures in a row before the next encoder is tried (PLAN.md P5.3).
    static constexpr int kEncoderFailureLimit = 3;
    // How long the client has to disconnect after ENCODER_FAILED before the host does.
    static constexpr auto kEncoderFailedCloseDelay = std::chrono::seconds(2);

    StreamController(Deps deps, Settings settings);

    // Thread-safe. Wakes the thread wrapper, if any.
    void post(StreamEvent event);

    // Handles every queued event, then every timer due at `now`. Controller thread only.
    void process(SteadyTime now);

    // The earliest pending timer, if any.
    std::optional<SteadyTime> nextDeadline() const;

    // Blocks until an event is posted or `deadline` passes (for the thread wrapper).
    void waitForWork(std::optional<SteadyTime> deadline);
    void interruptWait();

    // True if `link` is the active session's connection. Thread-safe: SessionManager uses it to
    // apply TCP input only from the active session (PLAN.md 7.1).
    bool isActiveLink(const SessionLink* link) const {
        return link != nullptr && activeLink_.load().get() == link;
    }

    // --- State, for tests and the stats log (controller thread only) ---
    Phase phase() const { return phase_; }
    bool hasSession() const { return session_ != nullptr; }
    std::uint64_t sessionGen() const { return sessionGen_; }
    std::uint8_t epoch() const { return epoch_; }
    std::uint32_t firstFrameId() const { return firstFrameId_; }
    bool locked() const { return sessionLocked_ || secureDesktop_; }
    bool restartPending() const { return restartPending_; }
    int encoderFailures() const { return encoderFailures_; }
    std::uint64_t currentProbeId() const { return probeId_; }
    bool probeRunning() const { return probeRunning_; }

private:
    void handle(event::SessionAuthenticated& e, SteadyTime now);
    void handle(event::LinkClosed& e, SteadyTime now);
    void handle(event::Start& e, SteadyTime now);
    void handle(event::RestartEncoder& e, SteadyTime now);
    void handle(event::Lock& e, SteadyTime now);
    void handle(event::CaptureTransition& e, SteadyTime now);
    void handle(event::DisplayChanged& e, SteadyTime now);
    void handle(event::EncoderExited& e, SteadyTime now);
    void handle(event::ProbeFinished& e, SteadyTime now);
    void runTimers(SteadyTime now);

    void streamFlow(SteadyTime now);
    void stopSequence();  // S1-S3
    void endSession(CloseReason reason);
    void cancelProbe();
    void captureFailure(SteadyTime now);
    void encoderFailure(SteadyTime now);
    void giveUpEncoding(SteadyTime now);
    void scheduleRetry(SteadyTime now);
    void sendCaptureLostOnce();
    void clearTimers();
    bool isCurrent(const std::shared_ptr<SessionLink>& link) const;

    Deps deps_;
    Settings settings_;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<StreamEvent> events_;  // Guarded by mutex_.
    bool interrupted_ = false;        // Guarded by mutex_.

    // Controller thread only.
    std::shared_ptr<SessionLink> session_;
    std::atomic<std::shared_ptr<SessionLink>> activeLink_;  // session_, readable from any thread.
    std::uint64_t sessionGen_ = 0;
    std::uint8_t epoch_ = 0;
    std::uint32_t firstFrameId_ = 0;
    DisplayInfo::Size streamSize_;
    Phase phase_ = Phase::Idle;
    std::optional<std::uint64_t> launchId_;
    bool sessionLocked_ = false;
    bool secureDesktop_ = false;
    bool restartPending_ = false;
    bool captureLostSent_ = false;
    std::optional<SteadyTime> lastCaptureEvent_;  // Display change, lock/unlock transition.
    std::optional<SteadyTime> lastRestart_;       // Start of the last stream flow.
    std::optional<std::uint8_t> deferredEpoch_;
    std::size_t backoffIndex_ = 0;
    int encoderFailures_ = 0;
    std::uint64_t probeId_ = 0;
    bool probeRunning_ = false;

    std::optional<SteadyTime> startDeadline_;
    std::optional<SteadyTime> deferredAt_;
    std::optional<SteadyTime> backoffAt_;
    std::optional<SteadyTime> healthyAt_;
    std::optional<SteadyTime> probeDeadline_;
    std::optional<SteadyTime> failedCloseAt_;  // Not in clearTimers(): a lock must keep it.
};

// Runs a StreamController on the "encoder-supervisor" thread.
class StreamControllerThread {
public:
    explicit StreamControllerThread(StreamController& controller);
    ~StreamControllerThread();  // Stops and joins.
    void stop();

private:
    void run() noexcept;

    StreamController& controller_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace lanrd::host
