#include "lanrd/frame_assembler.h"

#include <cstdint>
#include <deque>
#include <initializer_list>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace lanrd;
using Bytes = std::vector<std::uint8_t>;

struct Emitted {
    std::uint32_t frameId;
    bool keyframe;
    Bytes data;
};

class Out : public AssemblerOutput {
public:
    EmitResult tryQueueFrame(std::uint32_t frameId, bool keyframe,
                             std::span<const std::uint8_t> annexB, std::uint64_t) override {
        EmitResult r = EmitResult::Queued;
        if (!results.empty()) {
            r = results.front();
            results.pop_front();
        }
        ++attempts;
        if (r == EmitResult::Queued) {
            emitted.push_back({frameId, keyframe, Bytes(annexB.begin(), annexB.end())});
        }
        return r;
    }
    void sendNack(const wire::Nack& n) override { nacks.push_back(n); }
    void onFrameLost(std::uint32_t frameId, LossReason reason) override {
        lost.emplace_back(frameId, reason);
    }
    void onAwaitingEpoch(std::uint8_t epoch) override { awaiting.push_back(epoch); }

    std::vector<std::uint32_t> emittedIds() const {
        std::vector<std::uint32_t> ids;
        for (const auto& e : emitted) {
            ids.push_back(e.frameId);
        }
        return ids;
    }
    std::vector<wire::NackRange> takeRanges(std::uint32_t frameId) {
        std::vector<wire::NackRange> r;
        std::vector<wire::Nack> rest;
        for (const auto& n : nacks) {
            if (n.frameId == frameId) {
                for (const auto& range : n.activeRanges()) {
                    r.push_back(range);
                }
            } else {
                rest.push_back(n);
            }
        }
        nacks = rest;
        return r;
    }

    std::deque<EmitResult> results;  // Answers for the next tryQueueFrame calls.
    int attempts = 0;
    std::vector<Emitted> emitted;
    std::vector<wire::Nack> nacks;
    std::vector<std::pair<std::uint32_t, LossReason>> lost;
    std::vector<std::uint8_t> awaiting;
};

using Ranges = std::vector<wire::NackRange>;
constexpr std::uint16_t kLast = 500;  // Length of each frame's last packet.

class AssemblerTest : public ::testing::Test {
protected:
    void SetUp() override { a_.reset(1, 0); }

    static Bytes payload(std::uint32_t frameId, std::uint16_t index, std::uint16_t count) {
        Bytes b(index + 1 == count ? kLast : kVideoChunk);
        for (std::size_t i = 0; i < b.size(); ++i) {
            b[i] = static_cast<std::uint8_t>(frameId * 31 + index * 7 + i);
        }
        return b;
    }
    static Bytes frame(std::uint32_t frameId, std::uint16_t count) {
        Bytes all;
        for (std::uint16_t i = 0; i < count; ++i) {
            const Bytes p = payload(frameId, i, count);
            all.insert(all.end(), p.begin(), p.end());
        }
        return all;
    }

    void pkt(std::uint32_t frameId, std::uint16_t index, std::uint16_t count = 3, bool key = false,
             std::uint8_t epoch = 1) {
        wire::VideoHeader h;
        h.flags = static_cast<std::uint8_t>((key ? wire::kVideoFlagKeyframe : 0) |
                                            (index + 1 == count ? wire::kVideoFlagLast : 0));
        h.epoch = epoch;
        h.frameId = frameId;
        h.packetIndex = index;
        h.packetCount = count;
        a_.onPacket(h, payload(frameId, index, count), now_);
    }
    void whole(std::uint32_t frameId, std::uint16_t count = 3, bool key = false) {
        for (std::uint16_t i = 0; i < count; ++i) {
            pkt(frameId, i, count, key);
        }
    }
    void at(std::uint64_t us) {
        now_ = us;
        a_.tick(now_);
    }
    void after(std::uint64_t us) { at(now_ + us); }

    Out out_;
    AssemblerTiming timing_;
    FrameAssembler a_{out_, timing_};
    std::uint64_t now_ = 1'000'000;
};

TEST(AssemblerTiming, DerivedFromRttAndFps) {
    auto t = AssemblerTiming::forConditions(1000, 60);
    EXPECT_EQ(t.nackRetryUs, 3000u);     // max(3 ms, 1.5 ms)
    EXPECT_EQ(t.frameGiveupUs, 10000u);  // max(10 ms, 9 ms)
    EXPECT_EQ(t.decoderInputWaitUs, 33333u);
    t = AssemblerTiming::forConditions(4000, 120);
    EXPECT_EQ(t.nackRetryUs, 6000u);
    EXPECT_EQ(t.frameGiveupUs, 18000u);
    EXPECT_EQ(t.decoderInputWaitUs, 16666u);
}

TEST_F(AssemblerTest, InOrderFramesAreEmittedWithTheirBytes) {
    whole(0, 3, true);
    whole(1, 1);
    whole(2, 5);
    ASSERT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 1, 2}));
    EXPECT_EQ(out_.emitted[0].data, frame(0, 3));
    EXPECT_TRUE(out_.emitted[0].keyframe);
    EXPECT_EQ(out_.emitted[1].data, frame(1, 1));
    EXPECT_EQ(out_.emitted[2].data, frame(2, 5));
    EXPECT_FALSE(out_.emitted[2].keyframe);
    after(100'000);
    EXPECT_TRUE(out_.nacks.empty());
    EXPECT_EQ(a_.stats().framesEmitted, 3u);
    EXPECT_EQ(a_.stats().packets, 9u);
    EXPECT_EQ(a_.lastFinalized(), 2u);
}

TEST_F(AssemblerTest, ReorderingWithinAFrameNeedsNoNack) {
    whole(0, 1, true);
    pkt(1, 2);
    pkt(1, 0);
    after(500);  // Within NACK_HOLDOFF of packet 2 showing index 1 missing.
    pkt(1, 1);
    ASSERT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 1}));
    EXPECT_EQ(out_.emitted[1].data, frame(1, 3));
    EXPECT_TRUE(out_.nacks.empty());
}

TEST_F(AssemblerTest, AMissingMiddlePacketIsNackedAfterTheHoldoff) {
    whole(0, 1, true);
    pkt(1, 0, 4);
    pkt(1, 2, 4);
    pkt(1, 3, 4);
    at(now_ + timing_.nackHoldoffUs - 1);
    EXPECT_TRUE(out_.nacks.empty());
    after(1);
    ASSERT_EQ(out_.nacks.size(), 1u);
    EXPECT_EQ(out_.nacks[0].epoch, 1);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{{1, 1}}));
    pkt(1, 1, 4);  // The retransmission.
    EXPECT_EQ(a_.stats().recovered, 1u);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 1}));
}

TEST_F(AssemblerTest, TailLossIsNackedAfterTheTailTimeout) {
    whole(0, 1, true);
    pkt(1, 0);
    pkt(1, 1);  // Index 2 (the last) never shows up, and nothing newer arrives.
    at(now_ + timing_.tailTimeoutUs - 1);
    EXPECT_TRUE(out_.nacks.empty());
    after(1);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{{2, 1}}));
}

TEST_F(AssemblerTest, APacketOfANewerFrameMakesTheTailEligible) {
    whole(0, 1, true);
    pkt(1, 0);
    pkt(2, 0);  // Frame 1's indices 1 and 2 are now known missing.
    after(timing_.nackHoldoffUs);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{{1, 2}}));
}

TEST_F(AssemblerTest, RetriesAreSpacedAndCappedAtNackMaxTries) {
    whole(0, 1, true);
    pkt(1, 0);
    pkt(1, 2);
    after(timing_.nackHoldoffUs);
    EXPECT_EQ(out_.takeRanges(1).size(), 1u);
    after(timing_.nackRetryUs - 1);
    EXPECT_TRUE(out_.nacks.empty());  // Too soon for a retry.
    after(1);
    EXPECT_EQ(out_.takeRanges(1).size(), 1u);
    after(timing_.nackRetryUs);
    EXPECT_EQ(out_.takeRanges(1).size(), 1u);
    after(timing_.nackRetryUs);
    EXPECT_TRUE(out_.nacks.empty());  // NACK_MAX_TRIES (3) reached.
    EXPECT_EQ(a_.stats().nacks.packetsRequested, 3u);
}

TEST_F(AssemblerTest, MissingIndicesAreCoalescedIntoRanges) {
    whole(0, 1, true);
    for (const std::uint16_t i : std::initializer_list<std::uint16_t>{0, 4, 6, 9}) {
        pkt(1, i, 10);
    }
    after(timing_.tailTimeoutUs);
    ASSERT_EQ(out_.nacks.size(), 1u);  // One NACK per frame per tick.
    EXPECT_EQ(out_.takeRanges(1), (Ranges{{1, 3}, {5, 1}, {7, 2}}));
}

TEST_F(AssemblerTest, ACompleteFrameWaitsForAnOlderFrameUnderRepair) {
    whole(0, 1, true);
    pkt(1, 0);
    pkt(1, 2);
    whole(2);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0}));
    after(timing_.nackHoldoffUs);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{{1, 1}}));
    pkt(1, 1);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 1, 2}));
}

TEST_F(AssemblerTest, AFrameIsAbandonedAfterFrameGiveupWithoutProgress) {
    whole(0, 1, true);
    pkt(1, 0);
    whole(2);
    at(now_ + timing_.frameGiveupUs - 1);
    EXPECT_TRUE(out_.lost.empty());
    after(1);
    ASSERT_EQ(out_.lost.size(), 1u);
    EXPECT_EQ(out_.lost[0], (std::pair<std::uint32_t, LossReason>{1, LossReason::GiveUp}));
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 2}));
    EXPECT_EQ(a_.stats().framesUnrecovered, 1u);
    pkt(1, 1);  // Too late now.
    EXPECT_EQ(a_.stats().late, 1u);
    EXPECT_FALSE(a_.awaitingEpoch());
}

TEST_F(AssemblerTest, AProgressingKeyframeIsNotCutOffAtFrameGiveup) {
    whole(0, 1, true);
    // A big keyframe whose packets trickle in every 8 ms: well past FRAME_GIVEUP in total.
    const std::uint16_t count = 20;
    for (std::uint16_t i = 0; i + 1 < count; ++i) {
        pkt(1, i, count, true);
        after(8000);
    }
    EXPECT_TRUE(out_.lost.empty());
    pkt(1, count - 1, count, true);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 1}));
}

TEST_F(AssemblerTest, AStuckKeyframeIsAbandonedAtKeyframeGiveup) {
    whole(0, 1, true);
    pkt(1, 0, 3, true);
    const auto first = now_;
    at(first + timing_.keyframeGiveupUs - 1);
    EXPECT_TRUE(out_.lost.empty());
    at(first + timing_.keyframeGiveupUs);
    ASSERT_EQ(out_.lost.size(), 1u);
    EXPECT_EQ(out_.lost[0].first, 1u);
}

// KEYFRAME_GIVEUP counts from the first packet, not the last: a keyframe still trickling in
// after 250 ms is given up even though it made progress a moment ago.
TEST_F(AssemblerTest, KeyframeGiveupCountsFromTheFirstPacket) {
    whole(0, 1, true);
    const std::uint16_t count = 60;
    const auto first = now_;
    std::uint16_t i = 0;
    while (now_ + 8000 < first + timing_.keyframeGiveupUs) {
        pkt(1, i++, count, true);
        after(8000);
    }
    EXPECT_TRUE(out_.lost.empty());
    pkt(1, i++, count, true);  // Progress just before the deadline...
    at(first + timing_.keyframeGiveupUs);
    ASSERT_EQ(out_.lost.size(), 1u);  // ...doesn't extend it.
    EXPECT_EQ(out_.lost[0], (std::pair<std::uint32_t, LossReason>{1, LossReason::GiveUp}));
}

TEST_F(AssemblerTest, OlderSlotsAreAbandonedWhenANewerKeyframeCompletes) {
    whole(0, 1, true);
    pkt(1, 0);          // Incomplete P-frame.
    whole(2);           // Complete P-frame, blocked behind frame 1.
    pkt(3, 0);          // Incomplete.
    whole(4, 2, true);  // A keyframe completes.
    // Frames 1 and 3 are abandoned at once; the complete frame 2 and the keyframe are emitted.
    EXPECT_EQ(out_.lost,
              (std::vector<std::pair<std::uint32_t, LossReason>>{
                  {1, LossReason::OlderThanKeyframe}, {3, LossReason::OlderThanKeyframe}}));
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 2, 4}));
}

TEST_F(AssemblerTest, OtherEpochPacketsAreDropped) {
    pkt(0, 0, 1, true, 2);
    EXPECT_TRUE(out_.emitted.empty());
    EXPECT_EQ(a_.stats().otherEpoch, 1u);
    a_.reset(2, 50);
    pkt(50, 0, 1, true, 2);
    pkt(51, 0, 1, false, 1);  // The old epoch now.
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{50}));
    EXPECT_EQ(a_.stats().otherEpoch, 2u);
}

TEST_F(AssemblerTest, FrameIdWrapsAround) {
    a_.reset(1, 0xFFFFFFFE);
    whole(0xFFFFFFFE, 2, true);
    whole(0xFFFFFFFF, 2);
    pkt(1, 0);  // Frame 0 is missing: a placeholder across the wrap.
    pkt(1, 1);
    pkt(1, 2);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0xFFFFFFFE, 0xFFFFFFFF}));
    after(timing_.nackHoldoffUs);
    ASSERT_EQ(out_.nacks.size(), 1u);
    EXPECT_EQ(out_.nacks[0].frameId, 0u);
    EXPECT_EQ(out_.takeRanges(0), (Ranges{wire::kWholeFrame}));
    whole(0, 1);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0xFFFFFFFE, 0xFFFFFFFF, 0, 1}));
    pkt(0xFFFFFFFF, 0, 2);  // Before the wrap: late.
    EXPECT_EQ(a_.stats().late, 1u);
}

TEST_F(AssemblerTest, APlaceholderGetsWholeFrameNacksThenGivesUp) {
    whole(0, 1, true);
    whole(2);  // Frame 1: nothing received.
    after(timing_.nackHoldoffUs);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{wire::kWholeFrame}));
    after(timing_.nackRetryUs);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{wire::kWholeFrame}));
    after(timing_.nackRetryUs);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{wire::kWholeFrame}));
    after(timing_.nackRetryUs);
    EXPECT_TRUE(out_.nacks.empty());  // Capped.
    EXPECT_EQ(a_.stats().nacks.wholeFrameRequests, 3u);
    // FRAME_GIVEUP is measured from the placeholder's creation.
    EXPECT_EQ(out_.lost,
              (std::vector<std::pair<std::uint32_t, LossReason>>{{1, LossReason::GiveUp}}));
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 2}));
}

TEST_F(AssemblerTest, APlaceholderBecomesANormalFrameOnItsFirstPacket) {
    whole(0, 1, true);
    whole(2);
    after(timing_.nackHoldoffUs);
    out_.nacks.clear();
    pkt(1, 0, 2);  // Its packet count is now known...
    after(timing_.nackHoldoffUs);
    EXPECT_EQ(out_.takeRanges(1), (Ranges{{1, 1}}));  // ...so the NACK is for index 1 only.
    pkt(1, 1, 2);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 1, 2}));
}

TEST_F(AssemblerTest, LosingTheFirstFrameEntersAwaitingEpoch) {
    pkt(0, 0, 3, true);  // The epoch's IDR, never completed.
    whole(1);            // A complete frame after it.
    at(now_ + timing_.keyframeGiveupUs);
    EXPECT_EQ(out_.awaiting, (std::vector<std::uint8_t>{1}));
    EXPECT_TRUE(a_.awaitingEpoch());
    EXPECT_TRUE(out_.emitted.empty());  // Frame 1 was discarded, not emitted.
    EXPECT_EQ(a_.stats().framesUnrecovered, 1u);
    EXPECT_EQ(a_.stats().discardedAwaiting, 1u);
    whole(2);
    EXPECT_EQ(a_.stats().discardedAwaiting, 4u);
    EXPECT_EQ(a_.stats().framesUnrecovered, 1u);  // Not counted as unrecovered.
    a_.reset(2, 3);                               // STREAM_CONFIG for a new epoch ends it.
    EXPECT_FALSE(a_.awaitingEpoch());
    pkt(3, 0, 1, true, 2);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{3}));
}

TEST_F(AssemblerTest, ExternalAwaitingEpochDiscardsCompleteFrames) {
    whole(0, 1, true);
    pkt(1, 0);
    whole(2);                 // Complete, waiting behind frame 1.
    a_.enterAwaitingEpoch();  // The stall detector or a decoder reset.
    EXPECT_EQ(out_.awaiting.size(), 1u);
    EXPECT_EQ(a_.stats().discardedAwaiting, 2u);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0}));
    after(100'000);
    EXPECT_TRUE(out_.nacks.empty());
}

TEST_F(AssemblerTest, AFrameFarAheadPushesOlderFramesOutOfTheWindow) {
    whole(0, 1, true);
    pkt(1, 0);  // Incomplete.
    whole(2);   // Complete but blocked.
    pkt(20, 0, 1);
    // Window (lastFinalized, 20] must fit 8 slots: frames 1..12 are finalized. Frame 2 still
    // reaches the decoder; 1 and 3..12 are lost.
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 2}));
    EXPECT_EQ(a_.stats().framesUnrecovered, 11u);
    EXPECT_EQ(a_.lastFinalized(), 12u);
    after(timing_.nackHoldoffUs);
    EXPECT_EQ(out_.nacks.size(), 7u);  // WHOLE_FRAME for placeholders 13..19.
    for (std::uint32_t id = 13; id < 20; ++id) {
        whole(id, 1);
    }
    EXPECT_EQ(out_.emittedIds().back(), 20u);
}

TEST_F(AssemblerTest, LatePacketsDuplicatesAndInconsistentCountsAreDropped) {
    whole(0, 1, true);
    pkt(0, 0, 1, true);
    EXPECT_EQ(a_.stats().late, 1u);
    pkt(1, 0, 3);
    pkt(1, 0, 3);
    EXPECT_EQ(a_.stats().duplicates, 1u);
    pkt(1, 1, 4);        // A different packet_count for the same frame.
    pkt(1, 1, 3, true);  // A different keyframe flag.
    EXPECT_EQ(a_.stats().inconsistent, 2u);

    wire::VideoHeader h;
    h.epoch = 1;
    h.frameId = 1;
    h.packetIndex = 0;
    h.packetCount = 3;
    a_.onPacket(h, Bytes(1201), now_);  // Too long.
    a_.onPacket(h, Bytes(100), now_);   // A short non-last packet.
    h.packetIndex = 3;                  // Index beyond the count.
    a_.onPacket(h, Bytes(10), now_);
    EXPECT_EQ(a_.stats().inconsistent, 5u);
}

TEST_F(AssemblerTest, NoBufferIsRetriedThenAbandonedAfterDecoderInputWait) {
    out_.results = {EmitResult::NoBuffer, EmitResult::NoBuffer};
    whole(0, 1, true);
    EXPECT_TRUE(out_.emitted.empty());
    after(1000);  // Retried: NO_BUFFER again.
    EXPECT_TRUE(out_.emitted.empty());
    after(1000);  // Queued now.
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0}));
    EXPECT_EQ(a_.stats().decoderWaits, 2u);

    out_.results.assign(100, EmitResult::NoBuffer);
    whole(1);
    whole(2);
    after(timing_.decoderInputWaitUs);
    // Frame 1 gave up after DECODER_INPUT_WAIT; frame 2 now waits at the head.
    ASSERT_FALSE(out_.lost.empty());
    EXPECT_EQ(out_.lost[0], (std::pair<std::uint32_t, LossReason>{1, LossReason::DecoderBusy}));
    out_.results.clear();
    after(1000);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 2}));

    out_.results = {EmitResult::Abandon};
    whole(3);
    EXPECT_EQ(out_.lost.back(),
              (std::pair<std::uint32_t, LossReason>{3, LossReason::DecoderRefused}));
    whole(4);
    EXPECT_EQ(out_.emittedIds(), (std::vector<std::uint32_t>{0, 2, 4}));
}

TEST_F(AssemblerTest, NothingHappensBeforeTheFirstReset) {
    Out out;
    FrameAssembler fresh(out, AssemblerTiming{});
    wire::VideoHeader h;
    h.packetCount = 1;
    fresh.onPacket(h, Bytes(10), 0);
    fresh.tick(1'000'000);
    EXPECT_TRUE(out.emitted.empty());
    EXPECT_EQ(fresh.stats().otherEpoch, 1u);
}

}  // namespace
