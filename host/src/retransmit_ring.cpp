#include "retransmit_ring.h"

#include <cstring>

namespace lanrd::host {

// --- RtxBudget ---

void RtxBudget::setBitrate(std::uint32_t bitrateKbps) {
    // bytes/s = kbps * 1000 / 8; times the fraction and the window length.
    const double window = std::chrono::duration<double>(kRtxBudgetWindow).count();
    limit_ = static_cast<std::size_t>(static_cast<double>(bitrateKbps) * 1000.0 / 8.0 *
                                      kRtxBudgetFraction * window);
}

bool RtxBudget::tryCharge(std::size_t bytes, Clock::time_point now) {
    const std::int64_t id =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() /
        kBucket.count();
    const auto current = static_cast<std::size_t>(((id % kBuckets) + kBuckets) % kBuckets);
    if (bucketId_[current] != id) {
        bucketId_[current] = id;
        bucketBytes_[current] = 0;
    }
    std::size_t used = 0;
    for (int i = 0; i < kBuckets; ++i) {
        if (bucketId_[i] > id - kBuckets && bucketId_[i] <= id) {
            used += bucketBytes_[i];
        }
    }
    if (bytes > limit_ || used > limit_ - bytes) {
        return false;
    }
    bucketBytes_[current] += bytes;
    return true;
}

// --- RetransmitRing ---

void RetransmitRing::clear() {
    for (Slot& s : slots_) {
        std::lock_guard lock(s.mutex);
        s.valid = false;
        s.empty = true;
        s.auBytes = 0;
        s.packetCount = 0;
    }
}

void RetransmitRing::markEmpty(std::uint64_t sessionGen, std::uint8_t epoch,
                               std::uint32_t frameId) {
    Slot& s = slotFor(frameId);
    std::lock_guard lock(s.mutex);
    s.valid = true;
    s.empty = true;
    s.sessionGen = sessionGen;
    s.epoch = epoch;
    s.frameId = frameId;
    s.auBytes = 0;
    s.packetCount = 0;
}

std::span<const std::uint8_t> RetransmitRing::storedDatagram(std::uint32_t frameId,
                                                             std::uint16_t index) const {
    const Slot& s = slotFor(frameId);
    if (s.empty || s.frameId != frameId || index >= s.packetCount) {
        return {};
    }
    return {s.data.data() + std::size_t{index} * kMaxVideoDatagram,
            videoDatagramSize(s.auBytes, index)};
}

RtxResult RetransmitRing::collect(std::uint64_t sessionGen, std::uint8_t epoch,
                                  std::uint32_t frameId, std::span<const wire::NackRange> ranges,
                                  RtxBudget& budget, RtxBudget::Clock::time_point now,
                                  RtxScratch& out) {
    out.count_ = 0;
    RtxResult r;
    Slot& s = slotFor(frameId);
    std::lock_guard lock(s.mutex);
    if (!s.valid || s.sessionGen != sessionGen || s.epoch != epoch || s.frameId != frameId) {
        r.status = RtxStatus::RingMiss;
        return r;
    }
    if (s.empty) {
        r.status = RtxStatus::EmptySlot;
        return r;
    }
    r.status = RtxStatus::Collected;
    for (const wire::NackRange& range : ranges) {
        // Clamp to the packet count; WHOLE_FRAME (0, 0xFFFF) becomes every packet.
        const std::uint32_t first = range.firstIndex;
        const std::uint32_t end = std::min<std::uint32_t>(first + range.count, s.packetCount);
        for (std::uint32_t i = first; i < end; ++i) {
            const auto index = static_cast<std::uint16_t>(i);
            if (s.resends[index] >= kRtxMaxResends) {
                ++r.capped;
                continue;
            }
            const std::size_t len = videoDatagramSize(s.auBytes, index);
            if (out.count_ == RtxScratch::kCapacity || !budget.tryCharge(len, now)) {
                ++r.overBudget;
                continue;
            }
            std::memcpy(out.data_.data() + out.count_ * kMaxVideoDatagram,
                        s.data.data() + std::size_t{index} * kMaxVideoDatagram, len);
            out.lengths_[out.count_] = static_cast<std::uint16_t>(len);
            ++out.count_;
            ++s.resends[index];
            ++r.packets;
        }
    }
    return r;
}

}  // namespace lanrd::host
