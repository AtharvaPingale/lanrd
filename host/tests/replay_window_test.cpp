#include "lanrd/replay_window.h"

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/crypto.h"
#include "lanrd/wire.h"

namespace {

using lanrd::OpenResult;
using lanrd::ReplayWindow;
constexpr std::uint64_t W = ReplayWindow::kSize;

bool accept(ReplayWindow& w, std::uint64_t seq) {
    if (!w.check(seq))
        return false;
    w.commit(seq);
    return true;
}

TEST(ReplayWindow, FirstPacketMayHaveAnySeq) {
    ReplayWindow w;
    EXPECT_TRUE(w.empty());
    EXPECT_TRUE(accept(w, 0));
    ReplayWindow v;
    EXPECT_TRUE(accept(v, 1'000'000));
    EXPECT_EQ(v.newest(), 1'000'000u);
}

TEST(ReplayWindow, DuplicateIsRejected) {
    ReplayWindow w;
    EXPECT_TRUE(accept(w, 5));
    EXPECT_FALSE(w.check(5));
    EXPECT_TRUE(accept(w, 6));
    EXPECT_FALSE(accept(w, 6));
    EXPECT_FALSE(accept(w, 5));
}

TEST(ReplayWindow, OutOfOrderWithinTheWindowIsAcceptedOnce) {
    ReplayWindow w;
    EXPECT_TRUE(accept(w, 100));
    EXPECT_TRUE(accept(w, 98));
    EXPECT_TRUE(accept(w, 99));
    EXPECT_FALSE(accept(w, 98));
    EXPECT_TRUE(accept(w, 0));  // 100 behind: still inside the 8192 window
}

TEST(ReplayWindow, WindowEdge) {
    ReplayWindow w;
    EXPECT_TRUE(accept(w, W + 10));
    EXPECT_TRUE(w.check(11));   // top - seq == W - 1: inside
    EXPECT_FALSE(w.check(10));  // top - seq == W: too old
    EXPECT_TRUE(accept(w, 11));
    EXPECT_FALSE(accept(w, 11));
}

TEST(ReplayWindow, LargeJumpAheadForgetsTheOldWindow) {
    ReplayWindow w;
    for (std::uint64_t s = 0; s < 50; ++s)
        ASSERT_TRUE(accept(w, s));
    EXPECT_TRUE(accept(w, 10 * W));
    EXPECT_FALSE(w.check(49));  // Now far behind.
    EXPECT_TRUE(accept(w, 10 * W - 1));
    EXPECT_TRUE(accept(w, 10 * W + 1));
}

TEST(ReplayWindow, SlidingReusesBitsCorrectly) {
    // A seq exactly one window after a seen one maps to the same bit; it must be accepted, and
    // the old seq must then be too old.
    ReplayWindow w;
    EXPECT_TRUE(accept(w, 7));
    EXPECT_TRUE(accept(w, 7 + W));
    EXPECT_FALSE(w.check(7));
    for (std::uint64_t s = 8; s < 7 + W; ++s) {
        ASSERT_TRUE(w.check(s)) << s;  // Never seen, and still inside the window.
    }
}

TEST(ReplayWindow, NearTheTopOfTheSeqRange) {
    ReplayWindow w;
    const std::uint64_t max = std::numeric_limits<std::uint64_t>::max();
    EXPECT_TRUE(accept(w, max - 2));
    EXPECT_TRUE(accept(w, max));  // Must not loop forever while sliding.
    EXPECT_TRUE(accept(w, max - 1));
    EXPECT_FALSE(accept(w, max));
}

TEST(ReplayWindow, CommitOfARejectedSeqIsANoOp) {
    ReplayWindow w;
    EXPECT_TRUE(accept(w, 2 * W));
    w.commit(0);  // Too old; must not corrupt the bit shared with 2W... or anything else.
    EXPECT_FALSE(w.check(2 * W));
    EXPECT_TRUE(w.check(2 * W - 1));
    w.reset();
    EXPECT_TRUE(w.empty());
    EXPECT_TRUE(accept(w, 0));
}

// --- openWithReplay: the full check -> open -> commit path (PLAN.md 5.4, 7.2) ---

struct VideoFixture {
    lanrd::crypto::Key16 key{};
    std::optional<lanrd::crypto::AeadChannel> sender;
    std::optional<lanrd::crypto::AeadChannel> receiver;
    ReplayWindow window;

    VideoFixture() {
        key.fill(0x5A);
        sender = lanrd::crypto::AeadChannel::create(key, lanrd::Channel::Video);
        receiver = lanrd::crypto::AeadChannel::create(key, lanrd::Channel::Video);
    }

    std::vector<std::uint8_t> datagram(std::uint64_t seq, std::size_t len = 8) {
        lanrd::wire::VideoHeader h;
        h.seq = seq;
        h.packetCount = 1;
        h.flags = lanrd::wire::kVideoFlagLast;
        std::vector<std::uint8_t> d(lanrd::kVideoHeaderSize + len + lanrd::kGcmTag);
        lanrd::wire::writeVideoHeader(
            std::span<std::uint8_t, lanrd::kVideoHeaderSize>(d.data(), lanrd::kVideoHeaderSize), h);
        std::vector<std::uint8_t> plaintext(len, static_cast<std::uint8_t>(seq));
        EXPECT_TRUE(sender->seal(seq, std::span(d).first(lanrd::kVideoHeaderSize), plaintext,
                                 std::span(d).subspan(lanrd::kVideoHeaderSize)));
        return d;
    }

    OpenResult receive(const std::vector<std::uint8_t>& d) {
        const auto p = lanrd::wire::parseVideoDatagram(d);
        EXPECT_TRUE(p);
        std::vector<std::uint8_t> out(p->sealed.size() - lanrd::kGcmTag);
        return lanrd::openWithReplay(window, *receiver, p->header.seq, p->aad, p->sealed, out);
    }
};

TEST(ReplayWindow, IdenticalRetransmissionIsAcceptedOnce) {
    VideoFixture f;
    const auto original = f.datagram(41);
    const auto later = f.datagram(42);
    EXPECT_EQ(f.receive(later), OpenResult::Ok);
    EXPECT_EQ(f.receive(original), OpenResult::Ok);        // First copy arrives late: accepted.
    EXPECT_EQ(f.receive(original), OpenResult::Replayed);  // The retransmission: dropped.
}

TEST(ReplayWindow, ForgedPacketWithHugeSeqLeavesTheWindowUnchanged) {
    VideoFixture f;
    EXPECT_EQ(f.receive(f.datagram(0)), OpenResult::Ok);
    EXPECT_EQ(f.receive(f.datagram(1)), OpenResult::Ok);

    // An attacker spoofs a packet with seq = 2^63 and a garbage tag.
    auto forged = f.datagram(2);
    lanrd::wire::VideoHeader h = lanrd::wire::parseVideoDatagram(forged)->header;
    h.seq = std::uint64_t{1} << 63;
    lanrd::wire::writeVideoHeader(
        std::span<std::uint8_t, lanrd::kVideoHeaderSize>(forged.data(), lanrd::kVideoHeaderSize),
        h);
    forged.back() ^= 0xFF;
    EXPECT_EQ(f.receive(forged), OpenResult::AuthFailed);

    EXPECT_EQ(f.window.newest(), 1u);
    EXPECT_EQ(f.receive(f.datagram(2)), OpenResult::Ok);  // Real traffic still flows.
    EXPECT_EQ(f.receive(f.datagram(3)), OpenResult::Ok);
}

}  // namespace
