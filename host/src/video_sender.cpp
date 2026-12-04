#include "video_sender.h"

#include <spdlog/spdlog.h>

#include "lanrd/wire.h"

#include "host_clock.h"
#include "net.h"
#include "utf.h"
#include "win_util.h"

namespace lanrd::host {
namespace {

constexpr auto kSendErrorLogInterval = std::chrono::seconds(1);

}  // namespace

VideoSender::VideoSender(SOCKET inputSocket, const ActiveSessionSlot& sessions,
                         RetransmitRing& ring, Options options)
    : socket_(inputSocket),
      sessions_(sessions),
      ring_(ring),
      options_(options),
      simLoss_(options.simLossPct, "video-sender") {}

void VideoSender::resetSession(std::uint64_t sessionGen) {
    streaming_ = false;
    sessionGen_ = sessionGen;
    videoCounter_ = 0;
    frameId_ = 0;
    ring_.clear();
    cipher_.reset();
    session_ = sessions_.load();
    if (!session_ || session_->sessionGen != sessionGen) {
        // StreamController publishes the session before ResetVideo; a mismatch means a newer
        // session replaced it and its own ResetVideo follows.
        spdlog::warn("video-sender: no active session with session_gen {}", sessionGen);
        session_.reset();
        return;
    }
    cipher_ = crypto::AeadChannel::create(session_->keys.video, Channel::Video);
    if (!cipher_) {
        spdlog::error("video-sender: can't create the K_video cipher");
        session_.reset();
        return;
    }
    destination_ = net::makeAddress(session_->clientIp, session_->videoPort);
}

void VideoSender::stopStreaming() {
    streaming_ = false;
}

void VideoSender::beginEpoch(std::uint8_t epoch) {
    epoch_ = epoch;
    streaming_ = true;
}

void VideoSender::onAccessUnitLost() {
    if (!streaming_) {
        bump(stats_.notStreaming);
        return;
    }
    // Consume a frame_id: the client sees the gap and counts the frame as lost.
    ring_.markEmpty(sessionGen_, epoch_, frameId_++);
    bump(stats_.framesLost);
}

void VideoSender::onAccessUnit(std::span<const std::uint8_t> annexB, bool keyframe) {
    if (!streaming_) {
        bump(stats_.notStreaming);
        return;
    }
    const std::uint32_t frameId = frameId_++;
    if (!session_ || !cipher_) {
        ring_.markEmpty(sessionGen_, epoch_, frameId);
        bump(stats_.noSession);
        return;
    }
    if (annexB.empty() || annexB.size() > kMaxFrameBytes) {
        ring_.markEmpty(sessionGen_, epoch_, frameId);  // The depacketizer never produces these.
        bump(stats_.framesLost);
        return;
    }

    wire::VideoHeader h;
    h.flags = keyframe ? wire::kVideoFlagKeyframe : 0;
    h.epoch = epoch_;
    h.frameId = frameId;
    h.packetCount = videoPacketCount(annexB.size());
    h.hostSendTsUs = static_cast<std::uint32_t>(hostClockUs());  // Once, before packet 0.

    const bool stored = ring_.store(
        sessionGen_, epoch_, frameId, annexB.size(),
        [&](std::uint16_t index, std::span<std::uint8_t> datagram) {
            h.packetIndex = index;
            h.seq = videoCounter_++;  // Consumed even if sealing fails: a nonce is never reused.
            h.flags =
                static_cast<std::uint8_t>((keyframe ? wire::kVideoFlagKeyframe : 0) |
                                          (index + 1 == h.packetCount ? wire::kVideoFlagLast : 0));
            const auto header = datagram.first<kVideoHeaderSize>();
            wire::writeVideoHeader(header, h);
            const std::size_t start = std::size_t{index} * kVideoChunk;
            const auto chunk = annexB.subspan(start, datagram.size() - kVideoHeaderSize - kGcmTag);
            return cipher_->seal(h.seq, header, chunk, datagram.subspan(kVideoHeaderSize));
        });
    if (!stored) {
        bump(stats_.sealErrors);
        return;
    }
    send(frameId, h.packetCount);
    bump(stats_.framesSent);
}

void VideoSender::send(std::uint32_t frameId, std::uint16_t packetCount) {
    std::uint64_t sent = 0;
    std::uint64_t bytes = 0;
    for (std::uint16_t i = 0; i < packetCount; ++i) {
        const auto datagram = ring_.storedDatagram(frameId, i);
        if (simLoss_.drop()) {
            bump(stats_.simDropped);
        } else if (const int error =
                       net::sendFrom(socket_, session_->localIp, destination_, datagram);
                   error != 0) {
            reportSendError(error);
        } else {
            ++sent;
            bytes += datagram.size();
        }
        if (options_.pacingBurst > 0 && (i + 1) % options_.pacingBurst == 0 &&
            i + 1 < packetCount) {
            busyWaitUs(static_cast<std::uint32_t>(options_.pacingGapUs));
        }
    }
    bump(stats_.packetsSent, sent);
    bump(stats_.bytesSent, bytes);
}

void VideoSender::reportSendError(int error) {
    bump(stats_.sendErrors);
    const auto now = std::chrono::steady_clock::now();
    if (now - lastSendErrorLog_ < kSendErrorLogInterval) {
        return;
    }
    const std::uint64_t total = stats_.sendErrors.load(std::memory_order_relaxed);
    spdlog::warn("video-sender: {} ({} send errors since the last report)",
                 lanrd::toUtf8(win::errorMessage(L"WSASendMsg", static_cast<DWORD>(error))),
                 total - sendErrorsLogged_);
    sendErrorsLogged_ = total;
    lastSendErrorLog_ = now;
}

VideoSender::Stats VideoSender::stats() const {
    constexpr auto r = std::memory_order_relaxed;
    Stats s;
    s.framesSent = stats_.framesSent.load(r);
    s.framesLost = stats_.framesLost.load(r);
    s.packetsSent = stats_.packetsSent.load(r);
    s.bytesSent = stats_.bytesSent.load(r);
    s.sendErrors = stats_.sendErrors.load(r);
    s.simDropped = stats_.simDropped.load(r);
    s.notStreaming = stats_.notStreaming.load(r);
    s.noSession = stats_.noSession.load(r);
    s.sealErrors = stats_.sealErrors.load(r);
    return s;
}

}  // namespace lanrd::host
