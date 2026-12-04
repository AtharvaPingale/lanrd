#include "lanrd/wire.h"

#include <cstring>
#include <type_traits>

#include "lanrd/bytes.h"

namespace lanrd::wire {
namespace {

// Size of each message body (type byte included) excluding variable-length string bytes.
constexpr std::size_t kHelloFixed = 1 + 2 + kNonceSize + kDeviceIdSize + 2 + 2 + 2 + 1;  // + name
constexpr std::size_t kHelloAckSize = 1 + 2 + kNonceSize + kProofSize;
constexpr std::size_t kAuthSize = 1 + kProofSize;
constexpr std::size_t kPairRequestFixed = 1 + 2 + kProofSize + kProofSize + 1;  // + name
constexpr std::size_t kPairHostKeySize = 1 + kPairPublicKeySize + kProofSize;
constexpr std::size_t kPairRevealSize = 1 + kPairPublicKeySize + kNonceSize;
constexpr std::size_t kPairResultDenied = 1 + 1;
constexpr std::size_t kPairResultApproved = 1 + 1 + kDeviceIdSize + 2 + kPairSealedSecretSize;
constexpr std::size_t kStreamConfigSize = 1 + 1 + 4 + 2 + 2 + 1 + 4 + 1 + 2;
constexpr std::size_t kStartSize = 1 + 1;
constexpr std::size_t kStopSize = 1;
constexpr std::size_t kPingSize = 1 + 4 + 8;
constexpr std::size_t kPongSize = 1 + 4 + 8 + 8;
constexpr std::size_t kRestartEncoderSize = 1 + 1;
constexpr std::size_t kClientStatsSize = 1 + 4 * 4 + 2 + 2;
constexpr std::size_t kMouseButtonSize = 1 + 1 + 1 + 2 + 2;
constexpr std::size_t kKeySize = 1 + 2 + 2 + 1;
constexpr std::size_t kTextFixed = 1 + 2;  // + text
constexpr std::size_t kReleaseAllSize = 1;
constexpr std::size_t kErrorFixed = 1 + 2 + 1;  // + message

std::span<const std::uint8_t> asBytes(const std::string& s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

std::string toString(std::span<const std::uint8_t> b) {
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

template <typename T>
constexpr ControlType typeOf() {
    if constexpr (std::is_same_v<T, Hello>)
        return ControlType::Hello;
    else if constexpr (std::is_same_v<T, HelloAck>)
        return ControlType::HelloAck;
    else if constexpr (std::is_same_v<T, Auth>)
        return ControlType::Auth;
    else if constexpr (std::is_same_v<T, PairRequest>)
        return ControlType::PairRequest;
    else if constexpr (std::is_same_v<T, PairHostKey>)
        return ControlType::PairHostKey;
    else if constexpr (std::is_same_v<T, PairReveal>)
        return ControlType::PairReveal;
    else if constexpr (std::is_same_v<T, PairResult>)
        return ControlType::PairResult;
    else if constexpr (std::is_same_v<T, StreamConfig>)
        return ControlType::StreamConfig;
    else if constexpr (std::is_same_v<T, Start>)
        return ControlType::Start;
    else if constexpr (std::is_same_v<T, Stop>)
        return ControlType::Stop;
    else if constexpr (std::is_same_v<T, Ping>)
        return ControlType::Ping;
    else if constexpr (std::is_same_v<T, Pong>)
        return ControlType::Pong;
    else if constexpr (std::is_same_v<T, RestartEncoder>)
        return ControlType::RestartEncoder;
    else if constexpr (std::is_same_v<T, ClientStats>)
        return ControlType::ClientStats;
    else if constexpr (std::is_same_v<T, MouseButton>)
        return ControlType::MouseButton;
    else if constexpr (std::is_same_v<T, Key>)
        return ControlType::Key;
    else if constexpr (std::is_same_v<T, Text>)
        return ControlType::Text;
    else if constexpr (std::is_same_v<T, ReleaseAll>)
        return ControlType::ReleaseAll;
    else {
        static_assert(std::is_same_v<T, Error>);
        return ControlType::Error;
    }
}

std::size_t encodedSize(const ControlMessage& m) {
    return std::visit(
        [](const auto& v) -> std::size_t {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, Hello>)
                return kHelloFixed + v.deviceName.size();
            else if constexpr (std::is_same_v<T, HelloAck>)
                return kHelloAckSize;
            else if constexpr (std::is_same_v<T, Auth>)
                return kAuthSize;
            else if constexpr (std::is_same_v<T, PairRequest>)
                return kPairRequestFixed + v.deviceName.size();
            else if constexpr (std::is_same_v<T, PairHostKey>)
                return kPairHostKeySize;
            else if constexpr (std::is_same_v<T, PairReveal>)
                return kPairRevealSize;
            else if constexpr (std::is_same_v<T, PairResult>)
                return v.approved ? kPairResultApproved : kPairResultDenied;
            else if constexpr (std::is_same_v<T, StreamConfig>)
                return kStreamConfigSize;
            else if constexpr (std::is_same_v<T, Start>)
                return kStartSize;
            else if constexpr (std::is_same_v<T, Stop>)
                return kStopSize;
            else if constexpr (std::is_same_v<T, Ping>)
                return kPingSize;
            else if constexpr (std::is_same_v<T, Pong>)
                return kPongSize;
            else if constexpr (std::is_same_v<T, RestartEncoder>)
                return kRestartEncoderSize;
            else if constexpr (std::is_same_v<T, ClientStats>)
                return kClientStatsSize;
            else if constexpr (std::is_same_v<T, MouseButton>)
                return kMouseButtonSize;
            else if constexpr (std::is_same_v<T, Key>)
                return kKeySize;
            else if constexpr (std::is_same_v<T, Text>)
                return kTextFixed + v.utf8.size();
            else if constexpr (std::is_same_v<T, ReleaseAll>)
                return kReleaseAllSize;
            else
                return kErrorFixed + v.message.size();
        },
        m);
}

bool stringsFit(const ControlMessage& m) {
    if (const auto* h = std::get_if<Hello>(&m))
        return h->deviceName.size() <= kMaxShortString;
    if (const auto* p = std::get_if<PairRequest>(&m))
        return p->deviceName.size() <= kMaxShortString;
    if (const auto* t = std::get_if<Text>(&m))
        return t->utf8.size() <= kMaxTextBytes;
    if (const auto* e = std::get_if<Error>(&m))
        return e->message.size() <= kMaxShortString;
    return true;
}

void writeFields(ByteWriter& w, const ControlMessage& m) {
    std::visit(
        [&w](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            w.u8(static_cast<std::uint8_t>(typeOf<T>()));
            if constexpr (std::is_same_v<T, Hello>) {
                w.u16(v.version);
                w.bytes(v.nc);
                w.bytes(v.deviceId);
                w.u16(v.videoPort);
                w.u16(v.clientScreenW);
                w.u16(v.clientScreenH);
                w.u8(static_cast<std::uint8_t>(v.deviceName.size()));
                w.bytes(asBytes(v.deviceName));
            } else if constexpr (std::is_same_v<T, HelloAck>) {
                w.u16(v.version);
                w.bytes(v.nh);
                w.bytes(v.hostProof);
            } else if constexpr (std::is_same_v<T, Auth>) {
                w.bytes(v.clientProof);
            } else if constexpr (std::is_same_v<T, PairRequest>) {
                w.u16(v.version);
                w.bytes(v.commit);
                w.bytes(v.tokenProof);
                w.u8(static_cast<std::uint8_t>(v.deviceName.size()));
                w.bytes(asBytes(v.deviceName));
            } else if constexpr (std::is_same_v<T, PairHostKey>) {
                w.bytes(v.hostKey);
                w.bytes(v.hostProof);
            } else if constexpr (std::is_same_v<T, PairReveal>) {
                w.bytes(v.clientKey);
                w.bytes(v.nc);
            } else if constexpr (std::is_same_v<T, PairResult>) {
                w.u8(v.approved ? 1 : 0);
                if (v.approved) {
                    w.bytes(v.deviceId);
                    w.u16(v.controlPort);
                    w.bytes(v.sealedSecret);
                }
            } else if constexpr (std::is_same_v<T, StreamConfig>) {
                w.u8(v.epoch);
                w.u32(v.firstFrameId);
                w.u16(v.width);
                w.u16(v.height);
                w.u8(v.fps);
                w.u32(v.bitrateKbps);
                w.u8(v.codec);
                w.u16(v.inputPort);
            } else if constexpr (std::is_same_v<T, Start>) {
                w.u8(v.epoch);
            } else if constexpr (std::is_same_v<T, Ping>) {
                w.u32(v.pingId);
                w.u64(v.clientTsUs);
            } else if constexpr (std::is_same_v<T, Pong>) {
                w.u32(v.pingId);
                w.u64(v.clientTsUs);
                w.u64(v.hostTsUs);
            } else if constexpr (std::is_same_v<T, RestartEncoder>) {
                w.u8(v.epoch);
            } else if constexpr (std::is_same_v<T, ClientStats>) {
                w.u32(v.framesRendered);
                w.u32(v.framesUnrecovered);
                w.u32(v.packetsLost);
                w.u32(v.packetsRecovered);
                w.u16(v.decodeP50);
                w.u16(v.netP50);
            } else if constexpr (std::is_same_v<T, MouseButton>) {
                w.u8(v.button);
                w.u8(v.down);
                w.u16(v.x);
                w.u16(v.y);
            } else if constexpr (std::is_same_v<T, Key>) {
                w.u16(v.vk);
                w.u16(v.scan);
                w.u8(v.flags);
            } else if constexpr (std::is_same_v<T, Text>) {
                w.u16(static_cast<std::uint16_t>(v.utf8.size()));
                w.bytes(asBytes(v.utf8));
            } else if constexpr (std::is_same_v<T, Error>) {
                w.u16(v.code);
                w.u8(static_cast<std::uint8_t>(v.message.size()));
                w.bytes(asBytes(v.message));
            }
            // Stop and ReleaseAll have no fields.
        },
        m);
}

// Wraps a decoded message, Malformed unless the reader consumed the body exactly.
template <typename T>
ControlDecodeResult finish(const ByteReader& r, std::uint8_t type, T&& message) {
    ControlDecodeResult out;
    out.type = type;
    if (r.consumedExactly()) {
        out.status = DecodeStatus::Ok;
        out.message = std::forward<T>(message);
    }
    return out;
}

}  // namespace

ControlType controlType(const ControlMessage& message) {
    return std::visit([](const auto& v) { return typeOf<std::decay_t<decltype(v)>>(); }, message);
}

bool encodeControl(const ControlMessage& message, std::vector<std::uint8_t>& out) {
    if (!stringsFit(message)) {
        return false;
    }
    out.assign(encodedSize(message), 0);
    ByteWriter w(out);
    writeFields(w, message);
    return w.ok() && w.size() == out.size();
}

ControlDecodeResult decodeControl(std::span<const std::uint8_t> body) {
    ControlDecodeResult result;
    if (body.empty()) {
        return result;  // Malformed: no type byte.
    }
    ByteReader r(body);
    const std::uint8_t type = r.u8();
    result.type = type;

    switch (static_cast<ControlType>(type)) {
        case ControlType::Hello: {
            Hello m;
            m.version = r.u16();
            r.copyTo(m.nc);
            r.copyTo(m.deviceId);
            m.videoPort = r.u16();
            m.clientScreenW = r.u16();
            m.clientScreenH = r.u16();
            const std::uint8_t nameLen = r.u8();
            m.deviceName = toString(r.bytes(nameLen));
            return finish(r, type, std::move(m));
        }
        case ControlType::HelloAck: {
            HelloAck m;
            m.version = r.u16();
            r.copyTo(m.nh);
            r.copyTo(m.hostProof);
            return finish(r, type, m);
        }
        case ControlType::Auth: {
            Auth m;
            r.copyTo(m.clientProof);
            return finish(r, type, m);
        }
        case ControlType::PairRequest: {
            PairRequest m;
            m.version = r.u16();
            r.copyTo(m.commit);
            r.copyTo(m.tokenProof);
            const std::uint8_t nameLen = r.u8();
            m.deviceName = toString(r.bytes(nameLen));
            return finish(r, type, std::move(m));
        }
        case ControlType::PairHostKey: {
            PairHostKey m;
            r.copyTo(m.hostKey);
            r.copyTo(m.hostProof);
            return finish(r, type, m);
        }
        case ControlType::PairReveal: {
            PairReveal m;
            r.copyTo(m.clientKey);
            r.copyTo(m.nc);
            return finish(r, type, m);
        }
        case ControlType::PairResult: {
            PairResult m;
            const std::uint8_t status = r.u8();
            if (status > 1) {
                return result;  // Malformed
            }
            m.approved = status == 1;
            if (m.approved) {
                r.copyTo(m.deviceId);
                m.controlPort = r.u16();
                r.copyTo(m.sealedSecret);
            }
            return finish(r, type, m);
        }
        case ControlType::StreamConfig: {
            StreamConfig m;
            m.epoch = r.u8();
            m.firstFrameId = r.u32();
            m.width = r.u16();
            m.height = r.u16();
            m.fps = r.u8();
            m.bitrateKbps = r.u32();
            m.codec = r.u8();
            m.inputPort = r.u16();
            return finish(r, type, m);
        }
        case ControlType::Start: {
            Start m;
            m.epoch = r.u8();
            return finish(r, type, m);
        }
        case ControlType::Stop:
            return finish(r, type, Stop{});
        case ControlType::Ping: {
            Ping m;
            m.pingId = r.u32();
            m.clientTsUs = r.u64();
            return finish(r, type, m);
        }
        case ControlType::Pong: {
            Pong m;
            m.pingId = r.u32();
            m.clientTsUs = r.u64();
            m.hostTsUs = r.u64();
            return finish(r, type, m);
        }
        case ControlType::RestartEncoder: {
            RestartEncoder m;
            m.epoch = r.u8();
            return finish(r, type, m);
        }
        case ControlType::ClientStats: {
            ClientStats m;
            m.framesRendered = r.u32();
            m.framesUnrecovered = r.u32();
            m.packetsLost = r.u32();
            m.packetsRecovered = r.u32();
            m.decodeP50 = r.u16();
            m.netP50 = r.u16();
            return finish(r, type, m);
        }
        case ControlType::MouseButton: {
            MouseButton m;
            m.button = r.u8();
            m.down = r.u8();
            m.x = r.u16();
            m.y = r.u16();
            return finish(r, type, m);
        }
        case ControlType::Key: {
            Key m;
            m.vk = r.u16();
            m.scan = r.u16();
            m.flags = r.u8();
            return finish(r, type, m);
        }
        case ControlType::Text: {
            const std::uint16_t len = r.u16();
            if (len > kMaxTextBytes) {
                return result;  // Malformed
            }
            Text m;
            m.utf8 = toString(r.bytes(len));
            return finish(r, type, std::move(m));
        }
        case ControlType::ReleaseAll:
            return finish(r, type, ReleaseAll{});
        case ControlType::Error: {
            Error m;
            m.code = r.u16();
            const std::uint8_t len = r.u8();
            m.message = toString(r.bytes(len));
            return finish(r, type, std::move(m));
        }
    }
    result.status = DecodeStatus::UnknownType;
    return result;
}

void writeFrameLength(std::span<std::uint8_t, kControlLengthPrefix> out, std::uint32_t length) {
    ByteWriter w(out);
    w.u32(length);
}

std::uint32_t readFrameLength(std::span<const std::uint8_t, kControlLengthPrefix> in) {
    ByteReader r(in);
    return r.u32();
}

void writeVideoHeader(std::span<std::uint8_t, kVideoHeaderSize> out, const VideoHeader& h) {
    ByteWriter w(out);
    w.u8(kPacketVersion);
    w.u8(kKindVideo);
    w.u8(h.flags);
    w.u8(h.epoch);
    w.u64(h.seq);
    w.u32(h.frameId);
    w.u16(h.packetIndex);
    w.u16(h.packetCount);
    w.u32(h.hostSendTsUs);
}

std::optional<ParsedVideo> parseVideoDatagram(std::span<const std::uint8_t> datagram) {
    if (datagram.size() < kVideoHeaderSize + 1 + kGcmTag || datagram.size() > kMaxVideoDatagram) {
        return std::nullopt;
    }
    ByteReader r(datagram.first(kVideoHeaderSize));
    if (r.u8() != kPacketVersion || r.u8() != kKindVideo) {
        return std::nullopt;
    }
    VideoHeader h;
    h.flags = r.u8();
    h.epoch = r.u8();
    h.seq = r.u64();
    h.frameId = r.u32();
    h.packetIndex = r.u16();
    h.packetCount = r.u16();
    h.hostSendTsUs = r.u32();

    if (h.packetCount == 0 || h.packetCount > kMaxPacketsPerFrame ||
        h.packetIndex >= h.packetCount) {
        return std::nullopt;
    }
    const bool isLastIndex = h.packetIndex == h.packetCount - 1;
    if (h.last() != isLastIndex) {
        return std::nullopt;
    }
    const std::size_t ciphertext = datagram.size() - kVideoHeaderSize - kGcmTag;
    if (!isLastIndex && ciphertext != kVideoChunk) {
        return std::nullopt;  // Every packet but the last carries exactly 1200 bytes.
    }
    return ParsedVideo{h, datagram.first(kVideoHeaderSize), datagram.subspan(kVideoHeaderSize)};
}

void writeClientUdpHeader(std::span<std::uint8_t, kClientUdpHeaderSize> out,
                          const ClientUdpHeader& h) {
    ByteWriter w(out);
    w.u8(kPacketVersion);
    w.u8(static_cast<std::uint8_t>(h.kind));
    w.u16(0);  // reserved
    w.u64(h.seq);
}

std::optional<ParsedClientUdp> parseClientUdpDatagram(std::span<const std::uint8_t> datagram) {
    if (datagram.size() < kClientUdpHeaderSize + 1 + kGcmTag) {
        return std::nullopt;
    }
    ByteReader r(datagram.first(kClientUdpHeaderSize));
    if (r.u8() != kPacketVersion) {
        return std::nullopt;
    }
    const std::uint8_t kind = r.u8();
    if (r.u16() != 0) {
        return std::nullopt;  // reserved must be zero
    }
    const std::uint64_t seq = r.u64();
    const std::size_t plaintext = datagram.size() - kClientUdpHeaderSize - kGcmTag;

    ClientUdpHeader h;
    h.seq = seq;
    if (kind == static_cast<std::uint8_t>(ClientKind::Input)) {
        h.kind = ClientKind::Input;
        if (plaintext != kInputPlaintextSize) {
            return std::nullopt;
        }
    } else if (kind == static_cast<std::uint8_t>(ClientKind::Nack)) {
        h.kind = ClientKind::Nack;
        if (plaintext < kNackHeaderSize + 4 || plaintext > kMaxNackPlaintext) {
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }
    return ParsedClientUdp{h, datagram.first(kClientUdpHeaderSize),
                           datagram.subspan(kClientUdpHeaderSize)};
}

std::size_t encodeInput(const InputEvent& event, std::span<std::uint8_t> out) {
    ByteWriter w(out);
    if (const auto* m = std::get_if<MouseAbs>(&event)) {
        w.u8(static_cast<std::uint8_t>(InputType::MouseAbs));
        w.u16(m->x);
        w.u16(m->y);
    } else {
        const auto& s = std::get<Scroll>(event);
        w.u8(static_cast<std::uint8_t>(InputType::Scroll));
        w.i16(s.dx);
        w.i16(s.dy);
    }
    return w.ok() ? w.size() : 0;
}

InputDecodeResult decodeInput(std::span<const std::uint8_t> plaintext) {
    InputDecodeResult result;
    if (plaintext.empty()) {
        return result;
    }
    ByteReader r(plaintext);
    const std::uint8_t type = r.u8();
    if (type == static_cast<std::uint8_t>(InputType::MouseAbs)) {
        MouseAbs m;
        m.x = r.u16();
        m.y = r.u16();
        if (r.consumedExactly()) {
            result.status = DecodeStatus::Ok;
            result.event = m;
        }
    } else if (type == static_cast<std::uint8_t>(InputType::Scroll)) {
        Scroll s;
        s.dx = r.i16();
        s.dy = r.i16();
        if (r.consumedExactly()) {
            result.status = DecodeStatus::Ok;
            result.event = s;
        }
    } else {
        result.status = DecodeStatus::UnknownType;  // Includes the reserved MOUSE_REL (0x02).
    }
    return result;
}

std::size_t encodeNack(const Nack& nack, std::span<std::uint8_t> out) {
    if (nack.rangeCount == 0 || nack.rangeCount > kMaxNackRanges) {
        return 0;
    }
    ByteWriter w(out);
    w.u8(nack.epoch);
    w.u32(nack.frameId);
    w.u8(nack.rangeCount);
    for (const NackRange& range : nack.activeRanges()) {
        w.u16(range.firstIndex);
        w.u16(range.count);
    }
    return w.ok() ? w.size() : 0;
}

std::optional<Nack> decodeNack(std::span<const std::uint8_t> plaintext) {
    ByteReader r(plaintext);
    Nack n;
    n.epoch = r.u8();
    n.frameId = r.u32();
    n.rangeCount = r.u8();
    if (!r.ok() || n.rangeCount == 0 || n.rangeCount > kMaxNackRanges) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < n.rangeCount; ++i) {
        n.ranges[i].firstIndex = r.u16();
        n.ranges[i].count = r.u16();
        if (n.ranges[i].count == 0) {
            return std::nullopt;
        }
    }
    if (!r.consumedExactly()) {
        return std::nullopt;
    }
    return n;
}

}  // namespace lanrd::wire
