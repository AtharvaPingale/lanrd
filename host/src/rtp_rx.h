#pragma once

// rtp-rx (PLAN.md 2, 6.1.4): receives FFmpeg's RTP on 127.0.0.1, drains its RTCP, runs
// StreamController's commands, depacketizes, and hands access units to the video sink inline.
// The sink (VideoSender, P2.4) and all video-path state belong to the rtp-rx thread.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "lanrd/constants.h"

#include "net.h"
#include "rtp_depacketizer.h"

namespace lanrd::host {

// What rtp-rx drives. Every call happens on the rtp-rx thread.
class VideoSink : public RtpDepacketizer::Sink {
public:
    // ResetVideo with a session_gen other than the last one: reset the K_video counter for the
    // new session's key, set frame_id to 0, and clear the RetransmitRing.
    virtual void resetSession(std::uint64_t sessionGen) = 0;
    // ResetVideo, before anything else: drop access units until the next beginEpoch.
    virtual void stopStreaming() = 0;
    // BeginEpoch: the epoch stamped on video packets from now on.
    virtual void beginEpoch(std::uint8_t epoch) = 0;
    // The frame_id the next access unit (or lost access unit) will get.
    virtual std::uint32_t nextFrameId() const = 0;
};

class RtpRx {
public:
    struct Options {
        std::uint16_t rtpPort = kLocalRtpPort;  // RTCP is drained on rtpPort + 1.
        int receiveBufferBytes = 8 * 1024 * 1024;
        std::filesystem::path sdpFile;  // For the sprop-parameter-sets fallback.
    };

    struct Stats {
        std::uint64_t datagrams = 0;     // RTP datagrams received from 127.0.0.1.
        std::uint64_t wrongSource = 0;   // Dropped: not from 127.0.0.1 (RTP or RTCP socket).
        std::uint64_t notStreaming = 0;  // Dropped: between ResetVideo and BeginEpoch.
        std::uint64_t ssrcMismatch = 0;  // Dropped: not the locked SSRC.
        std::uint64_t drainedOnReset = 0;
        std::uint64_t rtcpDatagrams = 0;
        std::uint64_t receiveErrors = 0;
        bool streaming = false;
        std::uint8_t epoch = 0;
        std::optional<std::uint32_t> lockedSsrc;
        RtpDepacketizer::Counters depacketizer;
    };

    RtpRx(VideoSink& sink, Options options);
    ~RtpRx();
    RtpRx(const RtpRx&) = delete;
    RtpRx& operator=(const RtpRx&) = delete;

    // Binds both sockets and starts the "rtp-rx" thread. False (with `error`) if a socket can't
    // be bound, for example because the port is taken.
    bool start(std::wstring& error);

    // Stops and joins the thread. Pending and later commands fail with std::future_error.
    void stop();

    // The receive buffer size Windows granted for the RTP socket (0 before start()).
    int grantedReceiveBuffer() const { return grantedReceiveBuffer_; }

    // Commands, executed at the top of the next loop iteration (within about 5 ms).
    // ResetVideo: stop streaming, drain both sockets, reset the depacketizer and SSRC lock, and
    // reset the session's video state if sessionGen changed. The future holds the next frame_id.
    std::future<std::uint32_t> resetVideo(std::uint64_t sessionGen);
    // BeginEpoch: start streaming the given epoch; the next SSRC seen gets locked.
    std::future<void> beginEpoch(std::uint8_t epoch);
    std::future<Stats> stats();

    // True if the thread stopped because of an unexpected exception (logged).
    bool failed() const { return failed_.load(); }

private:
    struct ResetCommand {
        std::uint64_t sessionGen;
        std::promise<std::uint32_t> reply;
    };
    struct BeginCommand {
        std::uint8_t epoch;
        std::promise<void> reply;
    };
    struct StatsCommand {
        std::promise<Stats> reply;
    };
    using Command = std::variant<ResetCommand, BeginCommand, StatsCommand>;

    void post(Command command);
    void run() noexcept;
    void loop();
    void runCommands();
    void execute(Command& command);
    void receiveRtp();
    void drainRtcp();
    std::uint64_t drain(SOCKET s);

    VideoSink& sink_;
    Options options_;
    RtpDepacketizer depacketizer_;
    net::UniqueSocket rtp_;
    net::UniqueSocket rtcp_;
    int grantedReceiveBuffer_ = 0;

    std::mutex mutex_;
    std::deque<Command> commands_;  // Guarded by mutex_.
    bool accepting_ = false;        // Guarded by mutex_: false before start() and after stop.
    std::atomic<bool> stopRequested_{false};
    std::atomic<bool> failed_{false};
    std::jthread thread_;

    // rtp-rx thread only.
    std::vector<std::uint8_t> datagram_;
    Stats stats_;
    std::optional<std::uint64_t> lastSessionGen_;
    std::uint64_t unsupportedLogged_ = 0;
    std::chrono::steady_clock::time_point lastUnsupportedLog_{};
};

}  // namespace lanrd::host
