#include "retransmit_ring.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace std::chrono_literals;
using lanrd::host::RetransmitRing;
using lanrd::host::RtxBudget;
using lanrd::host::RtxResult;
using lanrd::host::RtxScratch;
using lanrd::host::RtxStatus;
using lanrd::wire::NackRange;
using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kDatagram = lanrd::kMaxVideoDatagram;  // 1240

std::uint8_t pattern(std::uint32_t frameId, std::uint16_t index, std::size_t k) {
    return static_cast<std::uint8_t>(frameId * 7 + index * 13 + k);
}

bool store(RetransmitRing& ring, std::uint64_t gen, std::uint8_t epoch, std::uint32_t frameId,
           std::size_t auBytes) {
    return ring.store(gen, epoch, frameId, auBytes,
                      [&](std::uint16_t index, std::span<std::uint8_t> d) {
                          for (std::size_t k = 0; k < d.size(); ++k) {
                              d[k] = pattern(frameId, index, k);
                          }
                          return true;
                      });
}

bool matches(std::span<const std::uint8_t> d, std::uint32_t frameId, std::uint16_t index) {
    for (std::size_t k = 0; k < d.size(); ++k) {
        if (d[k] != pattern(frameId, index, k)) {
            return false;
        }
    }
    return true;
}

const auto kT0 = RtxBudget::Clock::time_point(1000s);

class RingTest : public ::testing::Test {
protected:
    RtxResult collect(std::uint64_t gen, std::uint8_t epoch, std::uint32_t frameId,
                      std::vector<NackRange> ranges, RtxBudget::Clock::time_point now = kT0) {
        return ring_->collect(gen, epoch, frameId, ranges, budget_, now, scratch_);
    }

    std::unique_ptr<RetransmitRing> ring_ = std::make_unique<RetransmitRing>();
    RtxBudget budget_{50000};  // Plenty for these tests.
    RtxScratch scratch_;
};

TEST(RetransmitRingSizes, PacketCountAndDatagramSizes) {
    using lanrd::host::videoDatagramSize;
    using lanrd::host::videoPacketCount;
    EXPECT_EQ(videoPacketCount(1), 1);
    EXPECT_EQ(videoPacketCount(1200), 1);
    EXPECT_EQ(videoPacketCount(1201), 2);
    EXPECT_EQ(videoPacketCount(lanrd::kMaxFrameBytes), lanrd::kMaxPacketsPerFrame);
    EXPECT_EQ(videoDatagramSize(2500, 0), kDatagram);
    EXPECT_EQ(videoDatagramSize(2500, 1), kDatagram);
    EXPECT_EQ(videoDatagramSize(2500, 2), 24u + 100 + 16);
    EXPECT_EQ(videoDatagramSize(2400, 1), kDatagram);
}

TEST_F(RingTest, StoresDatagramsAndServesTheWholeFrame) {
    ASSERT_TRUE(store(*ring_, 1, 2, 5, 2500));
    for (std::uint16_t i = 0; i < 3; ++i) {
        const auto d = ring_->storedDatagram(5, i);
        EXPECT_EQ(d.size(), i < 2 ? kDatagram : 140u);
        EXPECT_TRUE(matches(d, 5, i));
    }
    EXPECT_TRUE(ring_->storedDatagram(5, 3).empty());
    EXPECT_TRUE(ring_->storedDatagram(37, 0).empty());  // Same slot, other frame.

    const auto r = collect(1, 2, 5, {lanrd::wire::kWholeFrame});
    EXPECT_EQ(r.status, RtxStatus::Collected);
    EXPECT_EQ(r.packets, 3u);  // WHOLE_FRAME clamped to the packet count.
    ASSERT_EQ(scratch_.size(), 3u);
    for (std::uint16_t i = 0; i < 3; ++i) {
        EXPECT_TRUE(matches(scratch_.datagram(i), 5, i));
        EXPECT_EQ(scratch_.datagram(i).size(), ring_->storedDatagram(5, i).size());
    }
}

TEST_F(RingTest, ClampsRangesToThePacketCount) {
    ASSERT_TRUE(store(*ring_, 1, 0, 0, 5 * 1200));
    auto r = collect(1, 0, 0, {{3, 10}});
    EXPECT_EQ(r.status, RtxStatus::Collected);
    EXPECT_EQ(r.packets, 2u);
    ASSERT_EQ(scratch_.size(), 2u);
    EXPECT_TRUE(matches(scratch_.datagram(0), 0, 3));
    EXPECT_TRUE(matches(scratch_.datagram(1), 0, 4));

    r = collect(1, 0, 0, {{5, 1}, {0xFFFF, 0xFFFF}});  // Entirely beyond the frame.
    EXPECT_EQ(r.status, RtxStatus::Collected);
    EXPECT_EQ(r.packets, 0u);
    EXPECT_EQ(scratch_.size(), 0u);

    r = collect(1, 0, 0, {{0, 1}, {2, 1}});
    EXPECT_EQ(r.packets, 2u);
    EXPECT_TRUE(matches(scratch_.datagram(0), 0, 0));
    EXPECT_TRUE(matches(scratch_.datagram(1), 0, 2));
}

TEST_F(RingTest, RejectsMismatchedSessionEpochOrFrame) {
    ASSERT_TRUE(store(*ring_, 7, 3, 100, 1000));
    EXPECT_EQ(collect(8, 3, 100, {lanrd::wire::kWholeFrame}).status, RtxStatus::RingMiss);
    EXPECT_EQ(collect(6, 3, 100, {lanrd::wire::kWholeFrame}).status, RtxStatus::RingMiss);
    EXPECT_EQ(collect(7, 4, 100, {lanrd::wire::kWholeFrame}).status, RtxStatus::RingMiss);
    EXPECT_EQ(collect(7, 3, 101, {lanrd::wire::kWholeFrame}).status, RtxStatus::RingMiss);
    EXPECT_EQ(collect(7, 3, 100 + 32, {lanrd::wire::kWholeFrame}).status, RtxStatus::RingMiss);
    EXPECT_EQ(collect(7, 3, 100, {lanrd::wire::kWholeFrame}).status, RtxStatus::Collected);
    EXPECT_EQ(scratch_.size(), 1u);
}

TEST_F(RingTest, WrapsAroundAfter32Frames) {
    for (std::uint32_t f = 0; f < 32; ++f) {
        ASSERT_TRUE(store(*ring_, 1, 0, f, 1300));
    }
    for (std::uint32_t f = 0; f < 32; ++f) {
        EXPECT_EQ(collect(1, 0, f, {{0, 1}}).status, RtxStatus::Collected) << f;
    }
    ASSERT_TRUE(store(*ring_, 1, 0, 32, 1300));  // Reuses frame 0's slot.
    EXPECT_EQ(collect(1, 0, 0, {{0, 1}}).status, RtxStatus::RingMiss);
    EXPECT_EQ(collect(1, 0, 32, {{0, 1}}).status, RtxStatus::Collected);
    EXPECT_EQ(collect(1, 0, 1, {{0, 1}}).status, RtxStatus::Collected);

    // frame_id wraps at 2^32 too: 0xFFFFFFFF uses slot 31, 0 uses slot 0.
    ASSERT_TRUE(store(*ring_, 1, 0, 0xFFFFFFFFu, 10));
    EXPECT_EQ(collect(1, 0, 0xFFFFFFFFu, {{0, 1}}).status, RtxStatus::Collected);
    EXPECT_EQ(collect(1, 0, 31, {{0, 1}}).status, RtxStatus::RingMiss);
}

TEST_F(RingTest, EmptySlotsAreRefused) {
    ring_->markEmpty(1, 0, 9);
    EXPECT_EQ(collect(1, 0, 9, {lanrd::wire::kWholeFrame}).status, RtxStatus::EmptySlot);
    EXPECT_TRUE(ring_->storedDatagram(9, 0).empty());

    // A store that fails part-way leaves the slot empty.
    const bool ok = ring_->store(
        1, 0, 10, 3000, [](std::uint16_t index, std::span<std::uint8_t>) { return index < 1; });
    EXPECT_FALSE(ok);
    EXPECT_EQ(collect(1, 0, 10, {lanrd::wire::kWholeFrame}).status, RtxStatus::EmptySlot);
    EXPECT_FALSE(store(*ring_, 1, 0, 11, 0));
    EXPECT_FALSE(store(*ring_, 1, 0, 12, lanrd::kMaxFrameBytes + 1));
    EXPECT_EQ(collect(1, 0, 11, {lanrd::wire::kWholeFrame}).status, RtxStatus::EmptySlot);

    // markEmpty replaces a stored frame in the same slot.
    ASSERT_TRUE(store(*ring_, 1, 0, 13, 100));
    ring_->markEmpty(1, 0, 13 + 32);
    EXPECT_EQ(collect(1, 0, 13, {{0, 1}}).status, RtxStatus::RingMiss);
    EXPECT_EQ(collect(1, 0, 13 + 32, {{0, 1}}).status, RtxStatus::EmptySlot);
}

TEST_F(RingTest, ClearForgetsEveryFrame) {
    for (std::uint32_t f = 0; f < 32; ++f) {
        ASSERT_TRUE(store(*ring_, 1, 0, f, 100));
    }
    ring_->markEmpty(1, 0, 3);
    ring_->clear();
    for (std::uint32_t f = 0; f < 32; ++f) {
        EXPECT_EQ(collect(1, 0, f, {{0, 1}}).status, RtxStatus::RingMiss) << f;
    }
}

TEST_F(RingTest, CapsResendsPerPacket) {
    ASSERT_TRUE(store(*ring_, 1, 0, 0, 2400));
    for (int i = 0; i < lanrd::kRtxMaxResends; ++i) {
        const auto r = collect(1, 0, 0, {{0, 1}});
        EXPECT_EQ(r.packets, 1u);
        EXPECT_EQ(r.capped, 0u);
    }
    auto r = collect(1, 0, 0, {lanrd::wire::kWholeFrame});
    EXPECT_EQ(r.packets, 1u);  // Only packet 1 is left.
    EXPECT_EQ(r.capped, 1u);
    EXPECT_TRUE(matches(scratch_.datagram(0), 0, 1));

    // Overlapping ranges count each copy.
    r = collect(1, 0, 0, {{1, 1}, {1, 1}, {1, 1}});
    EXPECT_EQ(r.packets, 2u);
    EXPECT_EQ(r.capped, 1u);

    // Storing a new frame in the slot starts its counts at zero.
    ASSERT_TRUE(store(*ring_, 1, 0, 32, 2400));
    EXPECT_EQ(collect(1, 0, 32, {lanrd::wire::kWholeFrame}).packets, 2u);
}

TEST(RtxBudgetTest, LimitIsHalfTheBitrateOver100Ms) {
    EXPECT_EQ(RtxBudget(20000).limitBytes(), 125000u);
    EXPECT_EQ(RtxBudget(5000).limitBytes(), 31250u);
    EXPECT_EQ(RtxBudget(0).limitBytes(), 0u);
    RtxBudget zero(0);
    EXPECT_FALSE(zero.tryCharge(1, kT0));
    EXPECT_TRUE(zero.tryCharge(0, kT0));
}

TEST(RtxBudgetTest, RefusesBeyondTheLimitUntilTheWindowPasses) {
    RtxBudget b(1000);  // 6250 bytes per 100 ms
    ASSERT_EQ(b.limitBytes(), 6250u);
    EXPECT_TRUE(b.tryCharge(6000, kT0));
    EXPECT_FALSE(b.tryCharge(251, kT0 + 5ms));
    EXPECT_TRUE(b.tryCharge(250, kT0 + 5ms));
    EXPECT_FALSE(b.tryCharge(1, kT0 + 50ms));
    EXPECT_FALSE(b.tryCharge(1, kT0 + 109ms));  // Still within 100 ms of kT0's bucket.
    EXPECT_TRUE(b.tryCharge(6250, kT0 + 110ms));
    EXPECT_FALSE(b.tryCharge(6251, kT0 + 1s));  // Larger than the whole budget.
}

// The guarantee itself: over any 100 ms window, charged bytes never exceed the limit.
TEST(RtxBudgetTest, NoWindowOf100MsExceedsTheLimit) {
    RtxBudget b(2000);  // 12500 bytes
    std::mt19937 rng(1234);
    std::vector<std::pair<RtxBudget::Clock::time_point, std::size_t>> charged;
    auto t = kT0;
    std::size_t total = 0;
    for (int i = 0; i < 20000; ++i) {
        t += std::chrono::microseconds(rng() % 400);
        const std::size_t bytes = 100 + rng() % 1240;
        if (b.tryCharge(bytes, t)) {
            charged.emplace_back(t, bytes);
            total += bytes;
        }
    }
    ASSERT_GT(charged.size(), 100u);
    std::size_t windowBytes = 0;
    std::size_t start = 0;
    for (std::size_t end = 0; end < charged.size(); ++end) {
        windowBytes += charged[end].second;
        while (charged[end].first - charged[start].first >= 100ms) {
            windowBytes -= charged[start].second;
            ++start;
        }
        ASSERT_LE(windowBytes, b.limitBytes()) << "at charge " << end;
    }
    // And it isn't uselessly strict: over the run, at least 80% of the limit's rate was used.
    const double seconds = std::chrono::duration<double>(t - kT0).count();
    EXPECT_GT(static_cast<double>(total), 0.8 * 12500 * 10 * seconds);
}

TEST_F(RingTest, BudgetLimitsWhatIsCollected) {
    RtxBudget small(480);  // 3000 bytes: two full datagrams
    ASSERT_TRUE(store(*ring_, 1, 0, 0, 5 * 1200));
    auto r = ring_->collect(1, 0, 0, std::vector<NackRange>{lanrd::wire::kWholeFrame}, small, kT0,
                            scratch_);
    EXPECT_EQ(r.packets, 2u);
    EXPECT_EQ(r.overBudget, 3u);
    EXPECT_EQ(scratch_.size(), 2u);
    // Refused packets keep their resend count: all five are available again later.
    r = ring_->collect(1, 0, 0, std::vector<NackRange>{{2, 3}}, small, kT0 + 200ms, scratch_);
    EXPECT_EQ(r.packets, 2u);
    r = ring_->collect(1, 0, 0, std::vector<NackRange>{{4, 1}}, small, kT0 + 400ms, scratch_);
    EXPECT_EQ(r.packets, 1u);
}

TEST_F(RingTest, ScratchCapacityBoundsOneCollect) {
    // One frame with more packets than the scratch buffer holds, and a budget big enough.
    RtxBudget big(1'000'000'000);
    const std::size_t packets = RtxScratch::kCapacity + 10;
    ASSERT_TRUE(store(*ring_, 1, 0, 0, packets * 1200));
    const auto r = ring_->collect(1, 0, 0, std::vector<NackRange>{lanrd::wire::kWholeFrame}, big,
                                  kT0, scratch_);
    EXPECT_EQ(r.packets, RtxScratch::kCapacity);
    EXPECT_EQ(r.overBudget, 10u);
}

// rtp-rx stores while input-rx collects: every collected datagram is a complete copy of one
// frame's packet, never a mix (run under ASan in CI).
TEST_F(RingTest, ConcurrentStoreAndCollectStayConsistent) {
    std::atomic<std::uint32_t> latest{0};
    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (std::uint32_t f = 1; f <= 3000; ++f) {
            store(*ring_, 1, 0, f, 1200 * (1 + f % 4) + 7);
            latest.store(f);
        }
        done = true;
    });
    RtxBudget big(1'000'000'000);
    std::uint64_t collected = 0;
    while (!done.load()) {
        const std::uint32_t f = latest.load();
        const auto r = ring_->collect(1, 0, f, std::vector<NackRange>{lanrd::wire::kWholeFrame},
                                      big, kT0 + std::chrono::milliseconds(collected), scratch_);
        if (r.status == RtxStatus::Collected) {
            for (std::size_t i = 0; i < scratch_.size(); ++i) {
                ASSERT_TRUE(matches(scratch_.datagram(i), f, static_cast<std::uint16_t>(i)));
            }
            ++collected;
        }
    }
    writer.join();
    EXPECT_GT(collected, 0u);
}

}  // namespace
