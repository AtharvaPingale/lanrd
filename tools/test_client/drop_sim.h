#pragma once

// Loss simulation on received video datagrams (PLAN.md 9.3), applied before any processing, so
// retransmissions are subject to it too.
//   --drop-pct P / --drop-burst B: about P% of datagrams are dropped, in events of B consecutive
//     datagrams (an event starts with probability P/B %). An event only spans datagrams that
//     arrive back to back: it ends early if 1 ms passes, as real burst loss is a short period
//     of interference, not "the next B datagrams whenever they come" (which would also eat the
//     retransmissions sent milliseconds later).
//   --drop-frame-pct P: P% of frames are chosen; every datagram of a chosen frame is dropped
//     the first two times its seq is seen (the original and the first retransmission), so
//     the frame is only recovered by a later NACK.

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace lanrd::testclient {

class DropSimulator {
public:
    DropSimulator(double dropPct, int burst, double dropFramePct, std::uint64_t seed);

    // `frame` is (epoch, frame_id) and `seq` the packet's seq, if the header parsed.
    bool shouldDrop(std::optional<std::pair<std::uint8_t, std::uint32_t>> frame, std::uint64_t seq,
                    std::uint64_t nowUs);

    static constexpr std::uint64_t kBurstGapUs = 1000;

    std::uint64_t dropped() const { return dropped_; }
    // Frames chosen by --drop-frame-pct.
    const std::set<std::pair<std::uint8_t, std::uint32_t>>& droppedFrames() const {
        return chosen_;
    }

private:
    bool chance(double pct);

    double dropPct_;
    int burst_;
    double dropFramePct_;
    std::uint64_t state_;
    int burstLeft_ = 0;
    std::uint64_t lastDropUs_ = 0;
    std::uint64_t dropped_ = 0;
    std::map<std::pair<std::uint8_t, std::uint32_t>, bool> decided_;
    std::set<std::pair<std::uint8_t, std::uint32_t>> chosen_;
    std::map<std::uint64_t, int> seen_;  // seq -> times seen, for chosen frames.
};

}  // namespace lanrd::testclient
