#include "stream_controller.h"

#include <algorithm>
#include <exception>

#include <spdlog/spdlog.h>

#include "lanrd/pairing_uri.h"

#include "win_util.h"

namespace lanrd::host {
namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

void earliest(std::optional<SteadyTime>& best, const std::optional<SteadyTime>& t) {
    if (t && (!best || *t < *best)) {
        best = t;
    }
}

// Fires `timer` if it is due: clears it and returns true.
bool due(std::optional<SteadyTime>& timer, SteadyTime now) {
    if (timer && *timer <= now) {
        timer.reset();
        return true;
    }
    return false;
}

}  // namespace

StreamController::StreamController(Deps deps, Settings settings)
    : deps_(deps), settings_(settings) {}

void StreamController::post(StreamEvent event) {
    {
        std::lock_guard lock(mutex_);
        events_.push_back(std::move(event));
    }
    wake_.notify_one();
}

void StreamController::waitForWork(std::optional<SteadyTime> deadline) {
    std::unique_lock lock(mutex_);
    const auto ready = [&] { return !events_.empty() || interrupted_; };
    if (deadline) {
        wake_.wait_until(lock, *deadline, ready);
    } else {
        wake_.wait(lock, ready);
    }
}

void StreamController::interruptWait() {
    {
        std::lock_guard lock(mutex_);
        interrupted_ = true;
    }
    wake_.notify_all();
}

void StreamController::process(SteadyTime now) {
    std::deque<StreamEvent> pending;
    {
        std::lock_guard lock(mutex_);
        pending.swap(events_);
    }
    for (StreamEvent& e : pending) {
        std::visit([&](auto& ev) { handle(ev, now); }, e);
    }
    runTimers(now);
}

std::optional<SteadyTime> StreamController::nextDeadline() const {
    std::optional<SteadyTime> t;
    earliest(t, startDeadline_);
    earliest(t, deferredAt_);
    earliest(t, backoffAt_);
    earliest(t, healthyAt_);
    earliest(t, probeDeadline_);
    earliest(t, failedCloseAt_);
    return t;
}

bool StreamController::isCurrent(const std::shared_ptr<SessionLink>& link) const {
    return session_ && link == session_;
}

// --- Sessions ---

void StreamController::handle(event::SessionAuthenticated& e, SteadyTime now) {
    const auto& hello = e.info.hello;
    if (hello.videoPort == 0) {
        spdlog::warn("session: HELLO has video_port 0; closing");
        e.link->close(CloseReason::ProtocolError);
        return;
    }
    if (session_) {
        // Session replacement (PLAN.md 5.7): stop the old stream, release input, close it.
        spdlog::info("session: replacing session {}", sessionGen_);
        cancelProbe();
        stopSequence();
        deps_.input.releaseAll();
        session_->close(CloseReason::Replaced);
        session_.reset();
        activeLink_.store(nullptr);
    }
    ++sessionGen_;
    auto active = std::make_shared<ActiveSession>();
    active->sessionGen = sessionGen_;
    active->clientIp = e.info.peerIp;
    active->videoPort = hello.videoPort;
    active->localIp = e.info.localIp;
    active->keys = e.info.keys;
    deps_.sessions.publish(std::move(active));
    session_ = e.link;
    activeLink_.store(session_);
    spdlog::info("session {}: '{}' from {}, video port {}, screen {}x{}", sessionGen_,
                 hello.deviceName, pairing::formatIpv4(e.info.peerIp), hello.videoPort,
                 hello.clientScreenW, hello.clientScreenH);

    epoch_ = 0;  // The first epoch of a session is 1.
    clearTimers();
    failedCloseAt_.reset();
    deferredEpoch_.reset();
    lastRestart_.reset();
    backoffIndex_ = 0;
    encoderFailures_ = 0;
    captureLostSent_ = false;
    restartPending_ = false;
    phase_ = Phase::Idle;
    streamFlow(now);
}

void StreamController::handle(event::LinkClosed& e, SteadyTime) {
    if (!isCurrent(e.link)) {
        return;  // A pending or already replaced connection.
    }
    spdlog::info("session {}: ended ({})", sessionGen_, closeReasonName(e.reason));
    endSession(e.reason);
}

void StreamController::endSession(CloseReason reason) {
    // Session end (PLAN.md 5.7): S1-S2, releaseAll, clear the active session, close.
    cancelProbe();
    stopSequence();
    deps_.input.releaseAll();
    deps_.sessions.publish(nullptr);
    const auto link = std::move(session_);
    session_.reset();
    activeLink_.store(nullptr);
    clearTimers();
    failedCloseAt_.reset();
    deferredEpoch_.reset();
    restartPending_ = false;
    phase_ = Phase::Idle;
    link->close(reason);
}

// --- The stream flow ---

void StreamController::stopSequence() {
    deps_.encoder.stop();  // S1
    launchId_.reset();
    healthyAt_.reset();
    firstFrameId_ = deps_.video.resetVideo(sessionGen_);  // S2, S3
}

void StreamController::streamFlow(SteadyTime now) {
    if (!session_ || phase_ == Phase::Failed) {
        return;
    }
    // Any stream-flow start makes an outstanding probe stale (PLAN.md 6.1.3).
    cancelProbe();
    startDeadline_.reset();
    backoffAt_.reset();

    if (locked()) {  // Step 1
        stopSequence();
        sendCaptureLostOnce();
        restartPending_ = true;
        phase_ = Phase::Idle;
        return;
    }
    stopSequence();  // Step 2
    ++epoch_;        // Step 3 (u8, wrapping)
    lastRestart_ = now;
    const auto size = deps_.display.outputSize();
    if (!size) {
        spdlog::warn("stream: cannot read the output size; treating it as a capture failure");
        captureFailure(now);
        return;
    }
    streamSize_ = *size;
    wire::StreamConfig sc;  // Step 4
    sc.epoch = epoch_;
    sc.firstFrameId = firstFrameId_;
    sc.width = size->width;
    sc.height = size->height;
    sc.fps = settings_.fps;
    sc.bitrateKbps = settings_.bitrateKbps;
    sc.codec = wire::kCodecH264;
    sc.inputPort = settings_.inputPort;
    session_->send(sc);
    phase_ = Phase::AwaitingStart;
    startDeadline_ = now + kStartTimeout;
    spdlog::info("stream: epoch {} ({}x{}, first frame {}), waiting for START", epoch_, sc.width,
                 sc.height, firstFrameId_);
}

void StreamController::handle(event::Start& e, SteadyTime now) {
    if (!isCurrent(e.link)) {
        return;
    }
    if (phase_ != Phase::AwaitingStart || e.epoch != epoch_) {
        spdlog::debug("stream: START({}) ignored (epoch {})", e.epoch, epoch_);
        return;  // A stale epoch, or not waiting for one.
    }
    startDeadline_.reset();
    deps_.video.beginEpoch(epoch_);  // Step 6
    const auto launch = deps_.encoder.start(streamSize_.width, streamSize_.height);
    if (!launch) {
        spdlog::error("stream: FFmpeg could not be started");
        encoderFailure(now);
        return;
    }
    launchId_ = *launch;
    phase_ = Phase::Streaming;
    healthyAt_ = now + kHealthyStreaming;
    session_->markStreaming();
    spdlog::info("stream: epoch {} streaming (launch {})", epoch_, *launch);
}

void StreamController::handle(event::RestartEncoder& e, SteadyTime now) {
    if (!isCurrent(e.link)) {
        return;
    }
    if (e.epoch != epoch_) {
        spdlog::debug("stream: RESTART_ENCODER({}) ignored: current epoch is {}", e.epoch, epoch_);
        return;  // It crossed a newer STREAM_CONFIG.
    }
    if (deferredEpoch_) {
        return;  // Merged into the deferred request.
    }
    if (lastRestart_ && now - *lastRestart_ < kRestartMinInterval) {
        deferredEpoch_ = e.epoch;
        deferredAt_ = *lastRestart_ + kRestartMinInterval;
        spdlog::info("stream: RESTART_ENCODER deferred");
        return;
    }
    spdlog::info("stream: RESTART_ENCODER({})", e.epoch);
    streamFlow(now);
}

// --- Lock, display, FFmpeg exits ---

void StreamController::handle(event::Lock& e, SteadyTime now) {
    const bool wasLocked = locked();
    (e.source == LockSource::Session ? sessionLocked_ : secureDesktop_) = e.locked;
    if (wasLocked == locked() || phase_ == Phase::Failed) {
        return;  // The other source holds the lock, nothing changed, or nothing streams.
    }
    lastCaptureEvent_ = now;
    if (locked()) {
        spdlog::info("stream: host locked");
        cancelProbe();  // A probe running now would classify a lock as a failure.
        clearTimers();
        deferredEpoch_.reset();
        if (session_) {
            stopSequence();
            sendCaptureLostOnce();
            restartPending_ = true;
        }
        phase_ = Phase::Idle;
        return;
    }
    spdlog::info("stream: host unlocked");
    captureLostSent_ = false;  // A new lock period starts counting again.
    restartPending_ = false;
    if (session_) {
        streamFlow(now);
    }
}

void StreamController::handle(event::CaptureTransition&, SteadyTime now) {
    lastCaptureEvent_ = now;
    if (probeRunning_) {
        cancelProbe();  // The exit being classified came from this change.
        captureFailure(now);
    }
}

void StreamController::handle(event::DisplayChanged&, SteadyTime now) {
    lastCaptureEvent_ = now;
    if (session_) {
        spdlog::info("stream: display changed; restarting");
        streamFlow(now);
    }
}

void StreamController::handle(event::EncoderExited& e, SteadyTime now) {
    if (!launchId_ || e.launchId != *launchId_ || e.stopRequested) {
        return;  // An exit we caused (S1), or a launch already replaced.
    }
    launchId_.reset();
    healthyAt_.reset();
    spdlog::warn("stream: FFmpeg exited unexpectedly (code {})", e.exitCode);
    if (locked()) {  // 1. Locked: the flow resumes on unlock.
        restartPending_ = true;
        phase_ = Phase::Idle;
        return;
    }
    if (lastCaptureEvent_ && now - *lastCaptureEvent_ < kCaptureEventWindow) {
        captureFailure(now);  // 2. Right after a display or lock transition.
        return;
    }
    // 3. Ask the capture probe, without blocking.
    ++probeId_;
    probeRunning_ = true;
    probeDeadline_ = now + kCaptureProbeTimeout;
    phase_ = Phase::Classifying;
    deps_.probe.start(probeId_);
}

void StreamController::handle(event::ProbeFinished& e, SteadyTime now) {
    if (!probeRunning_ || e.probeId != probeId_) {
        return;  // Stale: cancelled by a newer stream flow, a lock, or session end.
    }
    probeRunning_ = false;
    probeDeadline_.reset();
    if (e.captureWorks) {
        encoderFailure(now);
    } else {
        captureFailure(now);
    }
}

void StreamController::cancelProbe() {
    if (probeRunning_) {
        deps_.probe.cancel();
        probeRunning_ = false;
    }
    probeDeadline_.reset();
    // A late result is ignored: no probe is running, or a newer one has a higher id.
}

void StreamController::captureFailure(SteadyTime now) {
    spdlog::warn("stream: capture failure");
    sendCaptureLostOnce();
    scheduleRetry(now);
}

void StreamController::encoderFailure(SteadyTime now) {
    ++encoderFailures_;
    spdlog::warn("stream: encoder failure ({} in a row)", encoderFailures_);
    if (encoderFailures_ >= kEncoderFailureLimit) {
        encoderFailures_ = 0;  // The next encoder starts its own count.
        if (!deps_.encoder.fallBack()) {
            giveUpEncoding(now);
            return;
        }
    }
    scheduleRetry(now);
}

void StreamController::giveUpEncoding(SteadyTime now) {
    spdlog::error("stream: no working encoder is left; see the FFmpeg lines above");
    clearTimers();
    deferredEpoch_.reset();
    restartPending_ = false;
    stopSequence();
    session_->send(wire::Error{static_cast<std::uint16_t>(wire::ErrorCode::EncoderFailed),
                               "the host video encoder failed"});
    // close() drops queued messages, so the client is left to disconnect first.
    phase_ = Phase::Failed;
    failedCloseAt_ = now + kEncoderFailedCloseDelay;
}

void StreamController::scheduleRetry(SteadyTime now) {
    backoffAt_ = now + kBackoff[backoffIndex_];
    backoffIndex_ = std::min(backoffIndex_ + 1, std::size(kBackoff) - 1);
    phase_ = Phase::Backoff;
}

void StreamController::sendCaptureLostOnce() {
    if (captureLostSent_ || !session_) {
        return;
    }
    captureLostSent_ = true;
    session_->send(wire::Error{static_cast<std::uint16_t>(wire::ErrorCode::CaptureLost),
                               "the host screen is unavailable"});
}

void StreamController::clearTimers() {
    startDeadline_.reset();
    deferredAt_.reset();
    backoffAt_.reset();
    healthyAt_.reset();
    probeDeadline_.reset();
}

void StreamController::runTimers(SteadyTime now) {
    if (due(failedCloseAt_, now) && session_) {
        endSession(CloseReason::HostClosed);
    }
    if (due(startDeadline_, now) && session_ && phase_ == Phase::AwaitingStart) {
        spdlog::warn("stream: no START within START_TIMEOUT; ending the session");
        endSession(CloseReason::HostClosed);
    }
    if (due(probeDeadline_, now) && probeRunning_) {
        spdlog::warn("stream: the capture probe timed out");
        deps_.probe.cancel();
        probeRunning_ = false;
        captureFailure(now);
    }
    if (due(deferredAt_, now)) {
        const auto epoch = deferredEpoch_;
        deferredEpoch_.reset();
        if (session_ && epoch == epoch_) {
            spdlog::info("stream: running the deferred RESTART_ENCODER");
            streamFlow(now);
        }
    }
    if (due(backoffAt_, now) && session_) {
        streamFlow(now);
    }
    if (due(healthyAt_, now) && phase_ == Phase::Streaming) {
        backoffIndex_ = 0;  // 10 s of healthy streaming (PLAN.md 6.1.3 step 5).
        encoderFailures_ = 0;
        captureLostSent_ = false;
    }
}

// --- Thread wrapper ---

StreamControllerThread::StreamControllerThread(StreamController& controller)
    : controller_(controller), thread_([this] { run(); }) {}

StreamControllerThread::~StreamControllerThread() {
    stop();
}

void StreamControllerThread::stop() {
    stop_ = true;
    controller_.interruptWait();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void StreamControllerThread::run() noexcept {
    win::setCurrentThreadName(L"encoder-supervisor");
    while (!stop_.load()) {
        try {
            controller_.waitForWork(controller_.nextDeadline());
            if (stop_.load()) {
                break;
            }
            controller_.process(std::chrono::steady_clock::now());
        } catch (const std::exception& e) {
            spdlog::critical("encoder-supervisor: {}", e.what());
        } catch (...) {
            spdlog::critical("encoder-supervisor: unknown exception");
        }
    }
}

}  // namespace lanrd::host
