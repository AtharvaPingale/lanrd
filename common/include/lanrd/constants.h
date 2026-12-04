#pragma once

// Protocol version 2 constants (PLAN.md 5.1, protocol/PROTOCOL.md). Shared by the host and tools.
// Version 2 (D-068): per-phone secrets, a device id in HELLO, and the pairing exchange.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lanrd {

using namespace std::chrono_literals;

inline constexpr std::uint16_t kProtocolVersion = 2;

// Ports
inline constexpr std::uint16_t kHostControlPort = 9002;  // TCP
inline constexpr std::uint16_t kHostInputPort = 9001;    // UDP: INPUT, NACK in; video out
inline constexpr std::uint16_t kClientVideoPort = 9000;  // UDP default; the client reports its own
inline constexpr std::uint16_t kLocalRtpPort = 5004;     // 127.0.0.1 only; RTCP drain on +1

// Sizes
inline constexpr std::size_t kVideoChunk = 1200;
inline constexpr std::size_t kGcmTag = 16;
inline constexpr std::size_t kMaxFrameBytes = 4 * 1024 * 1024;
inline constexpr std::size_t kMaxControlFrame = 65536;
inline constexpr std::size_t kMinSealedControl = 1 + kGcmTag;  // type byte + tag
inline constexpr std::size_t kControlLengthPrefix = 4;
inline constexpr std::size_t kVideoHeaderSize = 24;
inline constexpr std::size_t kClientUdpHeaderSize = 12;
inline constexpr std::size_t kMaxVideoDatagram = kVideoHeaderSize + kVideoChunk + kGcmTag;  // 1240
inline constexpr std::size_t kMaxPacketsPerFrame = (kMaxFrameBytes + kVideoChunk - 1) / kVideoChunk;
inline constexpr std::size_t kMaxTextBytes = 1024;   // TEXT payload
inline constexpr std::size_t kMaxShortString = 255;  // u8-length strings (device name, ERROR)
inline constexpr std::size_t kNonceSize = 16;        // Nc, Nh
inline constexpr std::size_t kProofSize = 32;        // HMAC-SHA256
inline constexpr std::size_t kSecretSize = 32;       // S
inline constexpr std::size_t kHostIdSize = 8;
inline constexpr std::size_t kDeviceIdSize = 8;        // One per paired phone.
inline constexpr std::size_t kPairTokenSize = 32;      // The one-time token in the pairing QR code.
inline constexpr std::size_t kPairPublicKeySize = 65;  // Uncompressed P-256 point.
inline constexpr std::size_t kPairSealedSecretSize = kSecretSize + 16;  // Secret + GCM tag.
inline constexpr std::size_t kSessionKeySize = 16;                      // AES-128
inline constexpr std::size_t kAeadNonceSize = 12;

// Timing
inline constexpr auto kPingInterval = 1000ms;
inline constexpr auto kSessionTimeout = 3000ms;
inline constexpr auto kHandshakeTimeout = 5000ms;
inline constexpr auto kStartTimeout = 3000ms;
inline constexpr auto kNackHoldoff = 1ms;
inline constexpr auto kTailTimeout = 2ms;
inline constexpr auto kNackRetryMin = 3ms;     // NACK_RETRY = max(3 ms, 1.5 x min RTT)
inline constexpr auto kFrameGiveupMin = 10ms;  // FRAME_GIVEUP = max(10 ms, 3 x NACK_RETRY)
inline constexpr auto kKeyframeGiveup = 250ms;
inline constexpr int kDecoderInputWaitFrames = 2;
inline constexpr auto kFfmpegStopTimeout = 2000ms;
inline constexpr auto kCaptureProbeTimeout = 5000ms;
inline constexpr auto kCaptureEventWindow = 2000ms;
inline constexpr auto kRestartMinInterval = 2000ms;
inline constexpr auto kRestartResend = 2000ms;
inline constexpr auto kDesktopPollInterval = 500ms;
inline constexpr auto kPairTokenLifetime = 300s;   // How long a pairing QR code works.
inline constexpr auto kPairStepTimeout = 10s;      // Each step of the exchange, before the prompt.
inline constexpr auto kPairApprovalTimeout = 60s;  // How long the user has to approve.

// Limits
inline constexpr int kMaxPendingHandshakes = 4;
inline constexpr std::size_t kReplayWindow = 8192;
inline constexpr int kAssemblerSlots = 8;
inline constexpr int kNackMaxTries = 3;
inline constexpr std::size_t kMaxNackRanges = 32;
inline constexpr int kRtxRingFrames = 32;
inline constexpr int kRtxMaxResends = 3;
inline constexpr double kRtxBudgetFraction = 0.5;  // of the video bitrate...
inline constexpr auto kRtxBudgetWindow = 100ms;    // ...over any window this long
inline constexpr int kAuthFailureLimit = 5;        // failures per IP...
inline constexpr auto kAuthFailureWindow = 60s;    // ...within this window...
inline constexpr auto kAuthBanDuration = 60s;      // ...ban the IP this long

// Key schedule (PLAN.md 5.2)
inline constexpr std::string_view kHostProofLabel = "lanrd-v1-host";
inline constexpr std::string_view kClientProofLabel = "lanrd-v1-client";

// Pairing (D-068)
inline constexpr std::string_view kPairCommitLabel = "lanrd-v2-pair-commit";
inline constexpr std::string_view kPairRequestLabel = "lanrd-v2-pair-request";
inline constexpr std::string_view kPairHostLabel = "lanrd-v2-pair-host";
inline constexpr std::string_view kPairTranscriptLabel = "lanrd-v2-pair-transcript";
inline constexpr std::string_view kPairCodeLabel = "lanrd-v2-pair-code";

enum class Channel : std::uint32_t {
    CtrlC2H = 1,
    CtrlH2C = 2,
    Video = 3,
    Input = 4,
    Nack = 5,
    Pair = 6,  // The device secret sent at the end of pairing (not a session channel).
};

constexpr std::string_view keyLabel(Channel c) {
    switch (c) {
        case Channel::CtrlC2H:
            return "lanrd-v1-ctrl-c2h";
        case Channel::CtrlH2C:
            return "lanrd-v1-ctrl-h2c";
        case Channel::Video:
            return "lanrd-v1-video-h2c";
        case Channel::Input:
            return "lanrd-v1-input-c2h";
        case Channel::Nack:
            return "lanrd-v1-nack-c2h";
        case Channel::Pair:
            return "lanrd-v2-pair-secret";
    }
    return {};
}

}  // namespace lanrd
