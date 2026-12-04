#include "run_command.h"

#include <atomic>
#include <future>
#include <memory>
#include <mutex>

#include <spdlog/spdlog.h>

#include "lanrd/pairing_uri.h"

#include "accept_server.h"
#include "active_session.h"
#include "discovery.h"
#include "dxgi_outputs.h"
#include "encoder_process.h"
#include "input_injector.h"
#include "input_rx.h"
#include "net.h"
#include "rate_limiter.h"
#include "retransmit_ring.h"
#include "rtp_rx.h"
#include "session_manager.h"
#include "stream_controller.h"
#include "system_watcher.h"
#include "utf.h"
#include "video_sender.h"

namespace lanrd::host {
namespace {

// Events from FFmpeg threads go to the controller only while it exists.
class EventTarget {
public:
    void set(StreamController* c) { target_.store(c); }
    void post(StreamEvent e) {
        if (StreamController* c = target_.load()) {
            c->post(std::move(e));
        }
    }

private:
    std::atomic<StreamController*> target_{nullptr};
};

class FfmpegEncoder final : public EncoderControl {
public:
    FfmpegEncoder(const RunOptions& o, EventTarget& target)
        : options_(o),
          encoders_(encoderOrder(o)),
          process_([](std::string_view line) { spdlog::info("ffmpeg: {}", line); },
                   [&target](const EncoderExit& e) {
                       target.post(event::EncoderExited{e.launchId, e.exitCode, e.stopRequested});
                   }) {}

    std::optional<std::uint64_t> start(std::uint16_t width, std::uint16_t height) override {
        EncodeSettings s;
        s.outputIdx = options_.config.outputIdx;
        s.fps = options_.config.fps;
        s.bitrateKbps = options_.config.bitrateKbps;
        s.intraRefreshFrames = options_.config.intraRefreshFrames;
        s.width = width;
        s.height = height;
        const auto [profile, variant] = encoders_[current_];
        const auto args = runArgs(profile, variant, s, options_.dataDir, options_.config.rtpPort);
        const auto r = process_.start(options_.ffmpeg, args, options_.dataDir / L"stream.sdp");
        if (!r.started) {
            spdlog::error("FFmpeg: {}", toUtf8(r.error));
            return std::nullopt;
        }
        spdlog::info("FFmpeg launch {}: {} ({}), {}x{}", r.launchId, profileName(profile),
                     variantName(variant), width, height);
        return r.launchId;
    }
    void stop() override { process_.stop(kFfmpegStopTimeout); }
    bool fallBack() override {
        if (current_ + 1 >= encoders_.size()) {
            current_ = 0;
            return false;
        }
        ++current_;
        spdlog::warn("encoder: falling back to {} ({})", profileName(encoders_[current_].profile),
                     variantName(encoders_[current_].variant));
        return true;
    }

private:
    static std::vector<ProbeReport::Choice> encoderOrder(const RunOptions& o) {
        std::vector<ProbeReport::Choice> order{{o.profile, o.variant}};
        order.insert(order.end(), o.fallbacks.begin(), o.fallbacks.end());
        return order;
    }

    const RunOptions& options_;
    const std::vector<ProbeReport::Choice> encoders_;  // The chosen one first.
    std::size_t current_ = 0;                          // Controller thread only.
    EncoderProcess process_;
};

// The capture probe as an EncoderProcess launch, so it never blocks the controller.
class FfmpegCaptureProbe final : public CaptureProbe {
public:
    FfmpegCaptureProbe(const RunOptions& o, EventTarget& target)
        : options_(o),
          process_([](std::string_view line) { spdlog::info("capture probe: {}", line); },
                   [this, &target](const EncoderExit& e) {
                       std::uint64_t probeId = 0;
                       {
                           std::lock_guard lock(mutex_);
                           if (e.launchId != launchId_) {
                               return;
                           }
                           probeId = probeId_;
                       }
                       if (!e.stopRequested) {
                           spdlog::info("capture probe: exit code {}", e.exitCode);
                           target.post(event::ProbeFinished{probeId, e.exitCode == 0});
                       }
                   }),
          target_(target) {}

    void start(std::uint64_t probeId) override {
        std::lock_guard lock(mutex_);
        probeId_ = probeId;
        const auto r = process_.start(
            options_.ffmpeg, captureProbeArgs(options_.config.outputIdx, options_.config.fps));
        launchId_ = r.started ? r.launchId : 0;
        if (!r.started) {
            spdlog::error("capture probe: {}", toUtf8(r.error));
            target_.post(event::ProbeFinished{probeId, false});
        }
    }
    void cancel() override { process_.stop(std::chrono::milliseconds(100)); }

private:
    const RunOptions& options_;
    std::mutex mutex_;
    std::uint64_t probeId_ = 0;   // Guarded by mutex_.
    std::uint64_t launchId_ = 0;  // Guarded by mutex_.
    EncoderProcess process_;
    EventTarget& target_;
};

class RtpRxVideo final : public VideoControl {
public:
    explicit RtpRxVideo(RtpRx& rx) : rx_(rx) {}
    std::uint32_t resetVideo(std::uint64_t sessionGen) override {
        try {
            return rx_.resetVideo(sessionGen).get();
        } catch (const std::future_error&) {
            spdlog::error("rtp-rx is not running");
            return 0;
        }
    }
    void beginEpoch(std::uint8_t epoch) override {
        try {
            rx_.beginEpoch(epoch).get();
        } catch (const std::future_error&) {
            spdlog::error("rtp-rx is not running");
        }
    }

private:
    RtpRx& rx_;
};

class DxgiDisplay final : public DisplayInfo {
public:
    DxgiDisplay(int outputIdx, InputInjector& injector)
        : outputIdx_(outputIdx), injector_(injector) {}
    std::optional<Size> outputSize() override {
        std::wstring error;
        const auto r = outputDesktopRect(outputIdx_, &error);
        if (!r || r->width() <= 0 || r->height() <= 0 || r->width() > 65535 ||
            r->height() > 65535) {
            spdlog::warn("display: {}", toUtf8(error));
            return std::nullopt;
        }
        // Every stream flow re-reads the output, so input maps onto what is being streamed.
        injector_.setMapper(
            CoordMapper({r->left, r->top, r->width(), r->height()}, virtualScreenRect()));
        return Size{static_cast<std::uint16_t>(r->width()),
                    static_cast<std::uint16_t>(r->height())};
    }

private:
    int outputIdx_;
    InputInjector& injector_;
};

// input-rx's INPUT events (MOUSE_ABS after its seq check, SCROLL) and session-end releases.
class InjectorAdapter final : public InputReleaser, public InputSink {
public:
    explicit InjectorAdapter(InputInjector& injector) : injector_(injector) {}
    void releaseAll() override { injector_.releaseAll(); }
    void onInput(const wire::InputEvent& e) override {
        if (const auto* m = std::get_if<wire::MouseAbs>(&e)) {
            injector_.moveAbs(m->x, m->y);
        } else if (const auto* sc = std::get_if<wire::Scroll>(&e)) {
            injector_.scroll(sc->dx, sc->dy);
        }
    }

private:
    InputInjector& injector_;
};

// One summary line per second while streaming (PLAN.md 6.1.8).
class StatsLogger {
public:
    StatsLogger(const VideoSender& sender, RtpRx& rx, const InputRx& input,
                const ActiveSessionSlot& sessions, const SessionManager& manager)
        : sender_(sender), rx_(rx), input_(input), sessions_(sessions), manager_(manager) {}

    void tick() {
        const VideoSender::Stats v = sender_.stats();
        const InputRx::Stats in = input_.stats();
        RtpRx::Stats r;
        try {
            r = rx_.stats().get();
        } catch (const std::future_error&) {
            return;
        }
        const auto session = sessions_.load();
        const std::uint64_t frames = v.framesSent - last_.framesSent;
        if (session && r.streaming && (frames > 0 || v.framesLost > last_.framesLost)) {
            const double mbps = static_cast<double>(v.bytesSent - last_.bytesSent) * 8 / 1e6;
            std::string client = "none";
            if (const auto cs = manager_.latestClientStats()) {
                client = fmt::format(
                    "{} rendered, {} unrecovered, {} lost, {} recovered, net p50 {:.1f} ms, "
                    "decode p50 {:.1f} ms",
                    cs->framesRendered, cs->framesUnrecovered, cs->packetsLost,
                    cs->packetsRecovered, cs->netP50 / 10.0, cs->decodeP50 / 10.0);
            }
            const std::uint64_t refused =
                (in.rtxRingMiss + in.rtxEmptySlot + in.rtxCapped + in.rtxOverBudget) -
                (lastIn_.rtxRingMiss + lastIn_.rtxEmptySlot + lastIn_.rtxCapped +
                 lastIn_.rtxOverBudget);
            spdlog::info(
                "stats: session {} epoch {} | {} fps {:.1f} Mbps | host AU lost {} | NACKs {} "
                "rtx {} refused {} (total: ring miss {}, empty {}, cap {}, budget {}) | ssrc "
                "mismatch {} | send errors {} | conn resets {} | input {}/s | client: {}",
                session->sessionGen, static_cast<int>(r.epoch), frames, mbps,
                v.framesLost - last_.framesLost, in.nacks - lastIn_.nacks,
                in.rtxPackets - lastIn_.rtxPackets, refused, in.rtxRingMiss, in.rtxEmptySlot,
                in.rtxCapped, in.rtxOverBudget, r.ssrcMismatch, v.sendErrors + in.sendErrors,
                in.connResets, in.inputs - lastIn_.inputs, client);
        }
        last_ = v;
        lastIn_ = in;
    }

private:
    const VideoSender& sender_;
    RtpRx& rx_;
    const InputRx& input_;
    const ActiveSessionSlot& sessions_;
    const SessionManager& manager_;
    VideoSender::Stats last_;
    InputRx::Stats lastIn_;
};

}  // namespace

int runHost(const RunOptions& o, HANDLE stopEvent) {
    const net::WinsockInit winsock;
    if (!winsock.ok()) {
        spdlog::error("Winsock could not be initialized");
        return 1;
    }

    std::wstring error;
    net::InputSocket input = net::openInputSocket(INADDR_ANY, o.config.inputPort, error);
    if (!input.socket) {
        spdlog::error("UDP input port {}: {}", o.config.inputPort, toUtf8(error));
        return 1;
    }
    spdlog::info("input socket on UDP {} (send buffer {} bytes)", o.config.inputPort,
                 input.grantedSendBuffer);

    ActiveSessionSlot sessions;
    auto ring = std::make_unique<RetransmitRing>();
    VideoSender sender(
        input.socket.get(), sessions, *ring,
        VideoSender::Options{o.config.pacingBurst, o.config.pacingGapUs, o.config.simLossPct});
    RtpRx rx(sender, RtpRx::Options{o.config.rtpPort, 8 * 1024 * 1024, o.dataDir / L"stream.sdp"});
    if (!rx.start(error)) {
        spdlog::error("rtp-rx: {}", toUtf8(error));
        return 1;
    }

    SendInputSink inputSink;
    InputInjector injector(inputSink, CoordMapper({}, virtualScreenRect()), [](std::uint16_t vk) {
        return static_cast<std::uint16_t>(::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    });
    InjectorAdapter injectorAdapter(injector);
    InputRx inputRx(
        input.socket.get(), sessions, *ring, injectorAdapter,
        InputRx::Options{static_cast<std::uint32_t>(o.config.bitrateKbps), o.config.simLossPct});
    inputRx.start();

    EventTarget target;
    FfmpegEncoder encoder(o, target);
    FfmpegCaptureProbe probe(o, target);
    RtpRxVideo video(rx);
    DxgiDisplay display(o.config.outputIdx, injector);

    StreamController controller(
        StreamController::Deps{encoder, video, probe, display, injectorAdapter, sessions},
        StreamController::Settings{static_cast<std::uint8_t>(o.config.fps),
                                   static_cast<std::uint32_t>(o.config.bitrateKbps),
                                   o.config.inputPort});
    target.set(&controller);
    SessionManager manager(controller, &injector);
    AuthRateLimiter limiter;
    int exitCode = 0;
    {
        StreamControllerThread controllerThread(controller);
        AcceptServer::Options ao;
        ao.port = o.config.controlPort;
        ao.allowLoopback = o.config.allowLoopback;
        AcceptServer server(*o.devices, limiter, manager, ao);
        if (!server.start(error)) {
            spdlog::error("TCP control port {}: {}", o.config.controlPort, toUtf8(error));
            exitCode = 1;
        } else {
            spdlog::info("listening on TCP {} (host id {}); press Ctrl+C to stop",
                         o.config.controlPort, pairing::hostIdHex(o.hostId));
            StatsLogger stats(sender, rx, inputRx, sessions, manager);
            // Announce on the LAN so the phone finds this PC after an IP change (D-066). Not
            // fatal: the phone then uses the address it was paired with.
            WinDnsSd dnsSd;
            Discovery discovery(dnsSd, o.hostId, o.config.controlPort, localComputerName());
            if (o.config.discovery) {
                std::wstring discoveryError;
                if (discovery.start(discoveryError)) {
                    spdlog::info("discovery: announcing _lanrd._tcp on the local network");
                } else {
                    spdlog::warn("discovery: {}; the phone will use the paired address",
                                 toUtf8(discoveryError));
                }
            }
            // SystemWatcher lives on this thread, whose messages the loop pumps.
            WinDesktopApi desktop;
            SystemWatcher watcher([&controller](StreamEvent e) { controller.post(std::move(e)); },
                                  desktop, SystemWatcher::Options{});
            if (o.watchSystem && !watcher.start(error)) {
                spdlog::error("system watcher: {}", toUtf8(error));
                exitCode = 1;
            }
            auto nextStats = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            while (exitCode == 0) {
                const auto wait = std::chrono::ceil<std::chrono::milliseconds>(
                    nextStats - std::chrono::steady_clock::now());
                const DWORD woke = ::MsgWaitForMultipleObjects(
                    1, &stopEvent, FALSE, wait.count() > 0 ? static_cast<DWORD>(wait.count()) : 0,
                    QS_ALLINPUT);
                if (woke == WAIT_OBJECT_0) {
                    break;
                }
                if (woke == WAIT_FAILED) {
                    spdlog::critical("MsgWaitForMultipleObjects failed ({})", ::GetLastError());
                    exitCode = 1;
                    break;
                }
                pumpMessages();
                if (std::chrono::steady_clock::now() < nextStats) {
                    continue;
                }
                nextStats = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                stats.tick();
                if (rx.failed() || inputRx.failed()) {
                    spdlog::critical("{} stopped; shutting down",
                                     rx.failed() ? "rtp-rx" : "input-rx");
                    exitCode = 1;
                    break;
                }
            }
            spdlog::info("stopping");
        }
        // Closing every connection posts LinkClosed: give the controller a moment to end the
        // session (S1-S2, releaseAll) before its thread stops.
        server.stop();
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (sessions.load() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        controllerThread.stop();
    }
    target.set(nullptr);
    injector.releaseAll();  // Whatever the session end didn't get to (PLAN.md 7.1, P4.5).
    encoder.stop();
    probe.cancel();
    inputRx.stop();
    rx.stop();
    return exitCode;
}

}  // namespace lanrd::host
