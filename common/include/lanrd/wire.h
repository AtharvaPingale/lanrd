#pragma once

// Wire encoding for protocol version 2 (PLAN.md section 5, protocol/PROTOCOL.md).
// Decoders check structure only (sizes, counts, fixed fields); what a valid message means for
// the session is up to the caller. Nothing here allocates except control-message encoding and
// the string fields of decoded control messages, which are not on a hot path.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "lanrd/constants.h"

namespace lanrd::wire {

using Bytes8 = std::array<std::uint8_t, kDeviceIdSize>;
using Bytes16 = std::array<std::uint8_t, kNonceSize>;
using Bytes32 = std::array<std::uint8_t, kProofSize>;
using PublicKey65 = std::array<std::uint8_t, kPairPublicKeySize>;
using Sealed48 = std::array<std::uint8_t, kPairSealedSecretSize>;

// ---------------------------------------------------------------------------------------------
// Control channel (TCP)
// ---------------------------------------------------------------------------------------------

enum class ControlType : std::uint8_t {
    Hello = 0x01,
    HelloAck = 0x02,
    Auth = 0x03,
    PairRequest = 0x04,
    PairHostKey = 0x05,
    PairReveal = 0x06,
    PairResult = 0x07,
    StreamConfig = 0x10,
    Start = 0x11,
    Stop = 0x12,
    Ping = 0x13,
    Pong = 0x14,
    RestartEncoder = 0x15,
    ClientStats = 0x16,
    MouseButton = 0x20,
    Key = 0x21,
    Text = 0x22,
    ReleaseAll = 0x23,
    Error = 0x30,
};

enum class ErrorCode : std::uint16_t {
    VersionMismatch = 1,
    Busy = 2,
    EncoderFailed = 3,
    CaptureLost = 4,
    Internal = 5,
};

inline constexpr std::uint8_t kCodecH264 = 1;

struct Hello {
    std::uint16_t version = kProtocolVersion;
    Bytes16 nc{};
    Bytes8 deviceId{};  // Which paired phone this is; the host looks up its secret.
    std::uint16_t videoPort = 0;
    std::uint16_t clientScreenW = 0;
    std::uint16_t clientScreenH = 0;
    std::string deviceName;  // UTF-8, at most kMaxShortString bytes
    bool operator==(const Hello&) const = default;
};

struct HelloAck {
    std::uint16_t version = kProtocolVersion;
    Bytes16 nh{};
    Bytes32 hostProof{};
    bool operator==(const HelloAck&) const = default;
};

struct Auth {
    Bytes32 clientProof{};
    bool operator==(const Auth&) const = default;
};

// The pairing exchange (D-068), on its own connection, before there is any session:
//   C -> H PairRequest   (commits to the client key, proves it holds the QR token)
//   H -> C PairHostKey   (host key, proves it holds the QR token)
//   C -> H PairReveal    (client key and nonce; both sides now show the 6-digit code)
//   H -> C PairResult    (approved: the device id, control port and sealed device secret)
struct PairRequest {
    std::uint16_t version = kProtocolVersion;
    Bytes32 commit{};
    Bytes32 tokenProof{};
    std::string deviceName;  // UTF-8, at most kMaxShortString bytes
    bool operator==(const PairRequest&) const = default;
};

struct PairHostKey {
    PublicKey65 hostKey{};
    Bytes32 hostProof{};
    bool operator==(const PairHostKey&) const = default;
};

struct PairReveal {
    PublicKey65 clientKey{};
    Bytes16 nc{};
    bool operator==(const PairReveal&) const = default;
};

struct PairResult {
    bool approved = false;
    // The rest is meaningful (and on the wire) only when approved.
    Bytes8 deviceId{};
    std::uint16_t controlPort = 0;
    Sealed48 sealedSecret{};
    bool operator==(const PairResult&) const = default;
};

struct StreamConfig {
    std::uint8_t epoch = 0;
    std::uint32_t firstFrameId = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::uint8_t fps = 0;
    std::uint32_t bitrateKbps = 0;
    std::uint8_t codec = kCodecH264;
    std::uint16_t inputPort = 0;
    bool operator==(const StreamConfig&) const = default;
};

struct Start {
    std::uint8_t epoch = 0;
    bool operator==(const Start&) const = default;
};

struct Stop {
    bool operator==(const Stop&) const = default;
};

struct Ping {
    std::uint32_t pingId = 0;
    std::uint64_t clientTsUs = 0;
    bool operator==(const Ping&) const = default;
};

struct Pong {
    std::uint32_t pingId = 0;
    std::uint64_t clientTsUs = 0;
    std::uint64_t hostTsUs = 0;
    bool operator==(const Pong&) const = default;
};

struct RestartEncoder {
    std::uint8_t epoch = 0;  // The epoch the client wants replaced.
    bool operator==(const RestartEncoder&) const = default;
};

struct ClientStats {
    std::uint32_t framesRendered = 0;
    std::uint32_t framesUnrecovered = 0;
    std::uint32_t packetsLost = 0;
    std::uint32_t packetsRecovered = 0;
    std::uint16_t decodeP50 = 0;  // 0.1 ms units
    std::uint16_t netP50 = 0;     // 0.1 ms units
    bool operator==(const ClientStats&) const = default;
};

struct MouseButton {
    std::uint8_t button = 1;  // 1 = left, 2 = right, 3 = middle
    std::uint8_t down = 0;    // 0 or 1
    std::uint16_t x = 0;      // Normalized like MOUSE_ABS.
    std::uint16_t y = 0;
    bool operator==(const MouseButton&) const = default;
};

inline constexpr std::uint8_t kKeyFlagDown = 0x01;
inline constexpr std::uint8_t kKeyFlagExtended = 0x02;

struct Key {
    std::uint16_t vk = 0;
    std::uint16_t scan = 0;  // 0 = derive from vk
    std::uint8_t flags = 0;
    bool operator==(const Key&) const = default;
};

struct Text {
    std::string utf8;  // At most kMaxTextBytes bytes.
    bool operator==(const Text&) const = default;
};

struct ReleaseAll {
    bool operator==(const ReleaseAll&) const = default;
};

struct Error {
    std::uint16_t code = 0;  // An ErrorCode; unknown codes are kept as received.
    std::string message;     // UTF-8, at most kMaxShortString bytes
    bool operator==(const Error&) const = default;
};

using ControlMessage =
    std::variant<Hello, HelloAck, Auth, PairRequest, PairHostKey, PairReveal, PairResult,
                 StreamConfig, Start, Stop, Ping, Pong, RestartEncoder, ClientStats, MouseButton,
                 Key, Text, ReleaseAll, Error>;

ControlType controlType(const ControlMessage& message);

enum class DecodeStatus {
    Ok,
    Malformed,    // Wrong length or a bad count for its type: closes the session (control).
    UnknownType,  // Ignored after auth (forward compatibility).
};

struct ControlDecodeResult {
    DecodeStatus status = DecodeStatus::Malformed;
    std::uint8_t type = 0;  // The type byte, when one was present.
    ControlMessage message;
};

// The message body (type byte + fields, no length prefix): the plaintext of a control frame.
// Returns false, leaving `out` unspecified, if a string field is longer than its limit.
bool encodeControl(const ControlMessage& message, std::vector<std::uint8_t>& out);

ControlDecodeResult decodeControl(std::span<const std::uint8_t> body);

// Control frame length prefix (u32 LE). Valid lengths are 1..kMaxControlFrame; once sealing is
// on, at least kMinSealedControl.
constexpr bool isValidFrameLength(std::uint32_t length, bool sealed) {
    return length >= (sealed ? kMinSealedControl : 1) && length <= kMaxControlFrame;
}
void writeFrameLength(std::span<std::uint8_t, kControlLengthPrefix> out, std::uint32_t length);
std::uint32_t readFrameLength(std::span<const std::uint8_t, kControlLengthPrefix> in);

// ---------------------------------------------------------------------------------------------
// Video packet (UDP, host -> client)
// ---------------------------------------------------------------------------------------------

inline constexpr std::uint8_t kPacketVersion = 1;
inline constexpr std::uint8_t kKindVideo = 0x01;
inline constexpr std::uint8_t kVideoFlagKeyframe = 0x01;
inline constexpr std::uint8_t kVideoFlagLast = 0x02;

struct VideoHeader {
    std::uint8_t flags = 0;
    std::uint8_t epoch = 0;
    std::uint64_t seq = 0;
    std::uint32_t frameId = 0;
    std::uint16_t packetIndex = 0;
    std::uint16_t packetCount = 0;
    std::uint32_t hostSendTsUs = 0;

    bool keyframe() const { return (flags & kVideoFlagKeyframe) != 0; }
    bool last() const { return (flags & kVideoFlagLast) != 0; }
    bool operator==(const VideoHeader&) const = default;
};

// Writes the 24-byte header (version and kind included). This is also the AAD.
void writeVideoHeader(std::span<std::uint8_t, kVideoHeaderSize> out, const VideoHeader& header);

struct ParsedVideo {
    VideoHeader header;
    std::span<const std::uint8_t> aad;     // Bytes 0-23.
    std::span<const std::uint8_t> sealed;  // Ciphertext followed by the 16-byte tag.
};

// Checks the version, kind, sizes, index and count, and the LAST flag against the index.
// Returns nullopt for anything that must be dropped (PLAN.md 7.8).
std::optional<ParsedVideo> parseVideoDatagram(std::span<const std::uint8_t> datagram);

// ---------------------------------------------------------------------------------------------
// Client -> host UDP packets
// ---------------------------------------------------------------------------------------------

enum class ClientKind : std::uint8_t {
    Input = 0x02,
    Nack = 0x03,
};

struct ClientUdpHeader {
    ClientKind kind = ClientKind::Input;
    std::uint64_t seq = 0;
    bool operator==(const ClientUdpHeader&) const = default;
};

void writeClientUdpHeader(std::span<std::uint8_t, kClientUdpHeaderSize> out,
                          const ClientUdpHeader& header);

struct ParsedClientUdp {
    ClientUdpHeader header;
    std::span<const std::uint8_t> aad;     // Bytes 0-11.
    std::span<const std::uint8_t> sealed;  // Ciphertext followed by the 16-byte tag.
};

std::optional<ParsedClientUdp> parseClientUdpDatagram(std::span<const std::uint8_t> datagram);

// INPUT plaintext
enum class InputType : std::uint8_t {
    MouseAbs = 0x01,
    MouseRelReserved = 0x02,
    Scroll = 0x03,
};

struct MouseAbs {
    std::uint16_t x = 0;  // 0 = left edge, 65535 = right edge of the captured monitor
    std::uint16_t y = 0;
    bool operator==(const MouseAbs&) const = default;
};

struct Scroll {
    std::int16_t dx = 0;  // Wheel units (120 = one notch); +dx = scroll right
    std::int16_t dy = 0;  // +dy = wheel forward
    bool operator==(const Scroll&) const = default;
};

using InputEvent = std::variant<MouseAbs, Scroll>;

inline constexpr std::size_t kInputPlaintextSize = 5;

// Returns the number of bytes written (kInputPlaintextSize), or 0 if `out` is too small.
std::size_t encodeInput(const InputEvent& event, std::span<std::uint8_t> out);

struct InputDecodeResult {
    DecodeStatus status = DecodeStatus::Malformed;
    InputEvent event;
};

InputDecodeResult decodeInput(std::span<const std::uint8_t> plaintext);

// NACK plaintext
struct NackRange {
    std::uint16_t firstIndex = 0;
    std::uint16_t count = 0;
    bool operator==(const NackRange&) const = default;
};

// Every packet of a frame whose packet count the client doesn't know.
inline constexpr NackRange kWholeFrame{0, 0xFFFF};

struct Nack {
    std::uint8_t epoch = 0;
    std::uint32_t frameId = 0;
    std::uint8_t rangeCount = 0;  // 1..kMaxNackRanges
    std::array<NackRange, kMaxNackRanges> ranges{};

    std::span<const NackRange> activeRanges() const {
        return std::span<const NackRange>(ranges).first(rangeCount);
    }
};

inline constexpr std::size_t kNackHeaderSize = 6;  // epoch, frame_id, range_count
inline constexpr std::size_t kMaxNackPlaintext = kNackHeaderSize + 4 * kMaxNackRanges;

// Returns the number of bytes written, or 0 if rangeCount is out of range or `out` is too small.
std::size_t encodeNack(const Nack& nack, std::span<std::uint8_t> out);

// Rejects range_count outside 1..32, a zero-length range, or a size that doesn't match.
std::optional<Nack> decodeNack(std::span<const std::uint8_t> plaintext);

// ---------------------------------------------------------------------------------------------
// Serial arithmetic (PLAN.md 5.1): a is newer than b if (int32_t)(a - b) > 0.
// ---------------------------------------------------------------------------------------------

constexpr bool isNewer(std::uint32_t a, std::uint32_t b) {
    return static_cast<std::int32_t>(a - b) > 0;
}

}  // namespace lanrd::wire
