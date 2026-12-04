#pragma once

// RetransmitRing and the retransmission budget (PLAN.md 6.1.5, 5.6 "NACK handling").
//
// The ring keeps the sealed datagrams of the last RTX_RING_FRAMES frames, indexed by
// frame_id % 32, so a NACK is answered by resending the original bytes. rtp-rx (VideoSender) is
// the only writer; input-rx collects retransmissions. Each slot has its own mutex, held only
// while copying, never during a socket call.
//
// Datagrams sit in the slot at a fixed stride of kMaxVideoDatagram bytes, so a packet's offset
// is index * stride and its length follows from the access unit length: every packet but the
// last carries exactly VIDEO_CHUNK bytes.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

#include "lanrd/constants.h"
#include "lanrd/wire.h"

namespace lanrd::host {

// Number of packets for an access unit of `auBytes` (> 0) bytes.
constexpr std::uint16_t videoPacketCount(std::size_t auBytes) {
    return static_cast<std::uint16_t>((auBytes + kVideoChunk - 1) / kVideoChunk);
}

// Length of datagram `index` (header + chunk + tag) of an access unit of `auBytes` bytes.
constexpr std::size_t videoDatagramSize(std::size_t auBytes, std::uint16_t index) {
    const std::size_t start = std::size_t{index} * kVideoChunk;
    const std::size_t chunk = auBytes - start < kVideoChunk ? auBytes - start : kVideoChunk;
    return kVideoHeaderSize + chunk + kGcmTag;
}

// RTX_BUDGET: retransmitted bytes <= 50% of the video bitrate over any 100 ms window. Bytes are
// counted in 10 ms buckets; a charge is allowed only if the current bucket plus the ten before
// it stay within the limit. Every 100 ms window ending at a charge lies inside those eleven
// buckets, so the limit holds for every window. Owned by input-rx; not thread-safe.
class RtxBudget {
public:
    using Clock = std::chrono::steady_clock;

    explicit RtxBudget(std::uint32_t bitrateKbps = 0) { setBitrate(bitrateKbps); }

    void setBitrate(std::uint32_t bitrateKbps);
    std::size_t limitBytes() const { return limit_; }

    // Charges `bytes` at `now` if the budget allows it.
    bool tryCharge(std::size_t bytes, Clock::time_point now);

private:
    static constexpr auto kBucket = std::chrono::milliseconds(10);
    static constexpr int kBuckets = 11;

    std::size_t limit_ = 0;
    std::array<std::int64_t, kBuckets> bucketId_{};
    std::array<std::size_t, kBuckets> bucketBytes_{};
};

// input-rx's buffer for the datagrams one NACK asks for, copied out of a slot under its lock
// and sent after it is released. Preallocated; holds at most kCapacity datagrams, more than
// RTX_BUDGET allows in one window at the highest configurable bitrate (50 Mbps: 252 packets).
class RtxScratch {
public:
    static constexpr std::size_t kCapacity = 512;

    RtxScratch() : data_(kCapacity * kMaxVideoDatagram) {}

    std::size_t size() const { return count_; }
    std::span<const std::uint8_t> datagram(std::size_t i) const {
        return {data_.data() + i * kMaxVideoDatagram, lengths_[i]};
    }

private:
    friend class RetransmitRing;
    std::vector<std::uint8_t> data_;
    std::array<std::uint16_t, kCapacity> lengths_{};
    std::size_t count_ = 0;
};

enum class RtxStatus {
    Collected,  // The frame is in the ring; see the counts for what was copied.
    RingMiss,   // No slot holds this (session_gen, epoch, frame_id): too old, or never sent.
    EmptySlot,  // The host discarded this access unit (onAccessUnitLost); nothing to resend.
};

struct RtxResult {
    RtxStatus status = RtxStatus::RingMiss;
    std::uint32_t packets = 0;     // Copied into the scratch buffer.
    std::uint32_t capped = 0;      // Refused: already resent RTX_MAX_RESENDS times.
    std::uint32_t overBudget = 0;  // Refused: RTX_BUDGET (or the scratch buffer) exhausted.
};

class RetransmitRing {
public:
    static constexpr std::size_t kSlots = kRtxRingFrames;

    // --- rtp-rx only ---

    // Forgets every frame (a new session_gen).
    void clear();

    // Records that frame_id was consumed by an access unit the host discarded.
    void markEmpty(std::uint64_t sessionGen, std::uint8_t epoch, std::uint32_t frameId);

    // Locks the frame's slot, sizes it for an access unit of `auBytes` bytes (1..MAX_FRAME_BYTES)
    // and calls fill(index, datagram) for each packet in order; `datagram` is exactly
    // videoDatagramSize(auBytes, index) bytes and fill must write all of it. If fill returns
    // false the slot is left empty and store() returns false.
    template <typename Fill>
    bool store(std::uint64_t sessionGen, std::uint8_t epoch, std::uint32_t frameId,
               std::size_t auBytes, Fill&& fill);

    // Datagram `index` of the frame most recently stored for `frameId`. For rtp-rx only, right
    // after store(): reading without the lock is safe because only rtp-rx writes slots and it
    // won't reuse this slot for another kSlots frames.
    std::span<const std::uint8_t> storedDatagram(std::uint32_t frameId, std::uint16_t index) const;

    // --- input-rx ---

    // Copies the requested packets of (sessionGen, epoch, frameId) into `out` (replacing its
    // contents). Each range, WHOLE_FRAME included, is clamped to the frame's packet count. A
    // packet is copied only if it was resent fewer than RTX_MAX_RESENDS times and `budget`
    // accepts its bytes; its resend count is then incremented.
    RtxResult collect(std::uint64_t sessionGen, std::uint8_t epoch, std::uint32_t frameId,
                      std::span<const wire::NackRange> ranges, RtxBudget& budget,
                      RtxBudget::Clock::time_point now, RtxScratch& out);

private:
    struct Slot {
        mutable std::mutex mutex;
        bool valid = false;  // Holds some frame's identity (false after clear()).
        bool empty = true;   // No datagrams: discarded access unit, or a failed store.
        std::uint64_t sessionGen = 0;
        std::uint8_t epoch = 0;
        std::uint32_t frameId = 0;
        std::size_t auBytes = 0;
        std::uint16_t packetCount = 0;
        std::vector<std::uint8_t> data;  // Grows to the largest frame seen, never shrinks.
        std::array<std::uint8_t, kMaxPacketsPerFrame> resends{};
    };

    Slot& slotFor(std::uint32_t frameId) { return slots_[frameId % kSlots]; }
    const Slot& slotFor(std::uint32_t frameId) const { return slots_[frameId % kSlots]; }

    std::array<Slot, kSlots> slots_;
};

template <typename Fill>
bool RetransmitRing::store(std::uint64_t sessionGen, std::uint8_t epoch, std::uint32_t frameId,
                           std::size_t auBytes, Fill&& fill) {
    Slot& s = slotFor(frameId);
    std::lock_guard lock(s.mutex);
    s.valid = true;
    s.empty = true;
    s.sessionGen = sessionGen;
    s.epoch = epoch;
    s.frameId = frameId;
    s.auBytes = 0;
    s.packetCount = 0;
    if (auBytes == 0 || auBytes > kMaxFrameBytes) {
        return false;
    }
    const std::uint16_t count = videoPacketCount(auBytes);
    const std::size_t needed = std::size_t{count} * kMaxVideoDatagram;
    if (s.data.size() < needed) {
        s.data.resize(needed);
    }
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::span<std::uint8_t> d(s.data.data() + std::size_t{i} * kMaxVideoDatagram,
                                        videoDatagramSize(auBytes, i));
        if (!fill(i, d)) {
            return false;
        }
    }
    std::fill_n(s.resends.begin(), count, std::uint8_t{0});
    s.auBytes = auBytes;
    s.packetCount = count;
    s.empty = false;
    return true;
}

}  // namespace lanrd::host
