#pragma once

// RtpDepacketizer (PLAN.md 6.1.4): turns FFmpeg's RTP/H.264 datagrams (RFC 6184, packetization
// mode 1) back into Annex B access units. Pure logic with no I/O; nothing allocates per packet.
// Not thread-safe: it belongs to the rtp-rx thread.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace lanrd::host {

inline constexpr std::size_t kRtpHeaderSize = 12;

struct RtpPacket {
    bool marker = false;
    std::uint8_t payloadType = 0;
    std::uint16_t seq = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t ssrc = 0;
    std::span<const std::uint8_t> payload;  // After CSRCs and the extension, before padding.
};

// Parses the RTP header (big-endian, RFC 3550). nullopt for fewer than 12 bytes, version != 2,
// or a CSRC list, extension or padding that doesn't fit.
std::optional<RtpPacket> parseRtpPacket(std::span<const std::uint8_t> datagram);

class RtpDepacketizer {
public:
    // Receives finished access units, on the thread that calls feed().
    class Sink {
    public:
        virtual ~Sink() = default;
        // Annex B with 4-byte start codes; valid only during the call.
        virtual void onAccessUnit(std::span<const std::uint8_t> annexB, bool keyframe) = 0;
        // One or more access units were lost or corrupted (the exact number can't be known).
        virtual void onAccessUnitLost() = 0;
    };

    // Returns the SPS/PPS NAL units (no start codes) from the SDP file, or an empty list. Called
    // at most once between resets, the first time an IDR arrives with no SPS/PPS seen.
    using ParameterSetSource = std::function<std::vector<std::vector<std::uint8_t>>()>;

    // Parameter sets bigger than this aren't cached. Real ones are tens of bytes.
    static constexpr std::size_t kMaxParameterSet = 1024;

    struct Counters {
        std::uint64_t rejected = 0;              // Unparseable datagrams (dropped, like lost ones).
        std::uint64_t late = 0;                  // Duplicate or older sequence numbers (dropped).
        std::uint64_t gaps = 0;                  // Sequence gaps.
        std::uint64_t accessUnits = 0;           // Delivered with onAccessUnit.
        std::uint64_t lost = 0;                  // onAccessUnitLost calls.
        std::uint64_t unsupportedNal = 0;        // NAL types other than 1-24 and 28.
        std::uint64_t oversized = 0;             // Access units over MAX_FRAME_BYTES.
        std::uint64_t missingParameterSets = 0;  // IDRs delivered without any SPS/PPS known.
    };

    explicit RtpDepacketizer(Sink& sink, ParameterSetSource sdpFallback = {});

    // Processes one datagram.
    void feed(std::span<const std::uint8_t> datagram);

    // Forgets everything: sequence state, the partial access unit, the SPS/PPS cache, and
    // whether the SDP fallback was used. Counters are kept.
    void reset();

    const Counters& counters() const { return counters_; }

private:
    void append(std::span<const std::uint8_t> bytes);
    void appendNal(std::uint8_t header, std::span<const std::uint8_t> rest);
    void handlePayload(std::span<const std::uint8_t> payload);
    void finalize();
    void cacheParameterSets(std::span<const std::uint8_t> annexB, bool& hasIdr, bool& hasSps,
                            bool& hasPps);
    void seedFromSdp();
    void clearAccessUnit();

    struct ParameterSet {
        std::array<std::uint8_t, kMaxParameterSet> bytes{};
        std::size_t size = 0;
        void set(std::span<const std::uint8_t> nal);
        std::span<const std::uint8_t> view() const { return {bytes.data(), size}; }
    };

    Sink& sink_;
    ParameterSetSource sdpFallback_;
    Counters counters_;

    // Sequence state
    bool haveSeq_ = false;
    std::uint16_t expectedSeq_ = 0;

    // The access unit being assembled. buffer_ is sized once: MAX_FRAME_BYTES plus room to
    // prepend an SPS and a PPS.
    std::vector<std::uint8_t> buffer_;
    std::size_t length_ = 0;
    bool active_ = false;  // At least one packet of this access unit arrived.
    bool corrupt_ = false;
    bool oversized_ = false;
    bool fuInProgress_ = false;
    std::uint32_t timestamp_ = 0;

    ParameterSet sps_;
    ParameterSet pps_;
    bool sdpTried_ = false;
};

}  // namespace lanrd::host
