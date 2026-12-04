#include "rtp_depacketizer.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/constants.h"

namespace {

using Bytes = std::vector<std::uint8_t>;
using lanrd::host::RtpDepacketizer;

// Builds an RTP datagram (version 2, PT 96).
Bytes rtp(std::uint16_t seq, std::uint32_t ts, bool marker, const Bytes& payload,
          std::uint32_t ssrc = 0x11223344) {
    Bytes d = {0x80,
               static_cast<std::uint8_t>((marker ? 0x80 : 0) | 96),
               static_cast<std::uint8_t>(seq >> 8),
               static_cast<std::uint8_t>(seq),
               static_cast<std::uint8_t>(ts >> 24),
               static_cast<std::uint8_t>(ts >> 16),
               static_cast<std::uint8_t>(ts >> 8),
               static_cast<std::uint8_t>(ts),
               static_cast<std::uint8_t>(ssrc >> 24),
               static_cast<std::uint8_t>(ssrc >> 16),
               static_cast<std::uint8_t>(ssrc >> 8),
               static_cast<std::uint8_t>(ssrc)};
    d.insert(d.end(), payload.begin(), payload.end());
    return d;
}

struct Recorder : RtpDepacketizer::Sink {
    std::vector<Bytes> units;
    std::vector<bool> keyframes;
    int lost = 0;
    void onAccessUnit(std::span<const std::uint8_t> annexB, bool keyframe) override {
        units.emplace_back(annexB.begin(), annexB.end());
        keyframes.push_back(keyframe);
    }
    void onAccessUnitLost() override { ++lost; }
};

// Small NAL units: SPS (7), PPS (8), IDR (5), non-IDR slice (1).
const Bytes kSps = {0x67, 0x64, 0x00, 0x2A};
const Bytes kPps = {0x68, 0xEE, 0x3C, 0xB0};
const Bytes kIdr = {0x65, 0x88, 0x84, 0x00};
const Bytes kSlice = {0x41, 0x9A, 0x02};

Bytes annexB(std::initializer_list<Bytes> units) {
    Bytes out;
    for (const Bytes& u : units) {
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), u.begin(), u.end());
    }
    return out;
}

Bytes stapA(std::initializer_list<Bytes> units) {
    Bytes out = {0x78};  // F=0, NRI=3, type 24
    for (const Bytes& u : units) {
        out.push_back(static_cast<std::uint8_t>(u.size() >> 8));
        out.push_back(static_cast<std::uint8_t>(u.size()));
        out.insert(out.end(), u.begin(), u.end());
    }
    return out;
}

// FU-A fragment of `nal`: bytes [from, to) of its payload (after the NAL header).
Bytes fuA(const Bytes& nal, std::size_t from, std::size_t to, bool start, bool end) {
    Bytes out = {
        static_cast<std::uint8_t>((nal[0] & 0xE0) | 28),
        static_cast<std::uint8_t>((start ? 0x80 : 0) | (end ? 0x40 : 0) | (nal[0] & 0x1F))};
    out.insert(out.end(), nal.begin() + 1 + from, nal.begin() + 1 + to);
    return out;
}

TEST(RtpHeader, ParsesFieldsCsrcsExtensionAndPadding) {
    Bytes d = rtp(0xABCD, 0x01020304, true, {0x41, 1, 2, 3}, 0xDEADBEEF);
    auto p = lanrd::host::parseRtpPacket(d);
    ASSERT_TRUE(p);
    EXPECT_TRUE(p->marker);
    EXPECT_EQ(p->payloadType, 96);
    EXPECT_EQ(p->seq, 0xABCD);
    EXPECT_EQ(p->timestamp, 0x01020304u);
    EXPECT_EQ(p->ssrc, 0xDEADBEEFu);
    EXPECT_EQ(Bytes(p->payload.begin(), p->payload.end()), (Bytes{0x41, 1, 2, 3}));

    // CC = 1, X = 1 with one extension word, P = 1 with 3 padding bytes.
    Bytes full = rtp(1, 2, false, {});
    full[0] = 0x80 | 0x20 | 0x10 | 0x01;
    full.insert(full.end(), {9, 9, 9, 9});              // CSRC
    full.insert(full.end(), {0xBE, 0xDE, 0x00, 0x01});  // extension header, 1 word
    full.insert(full.end(), {7, 7, 7, 7});              // extension data
    full.insert(full.end(), {0x41, 5});                 // payload
    full.insert(full.end(), {0, 0, 3});                 // padding, count 3
    p = lanrd::host::parseRtpPacket(full);
    ASSERT_TRUE(p);
    EXPECT_EQ(Bytes(p->payload.begin(), p->payload.end()), (Bytes{0x41, 5}));
}

TEST(RtpHeader, RejectsBadHeaders) {
    EXPECT_FALSE(lanrd::host::parseRtpPacket(Bytes(11, 0x80)));
    Bytes v1 = rtp(1, 1, false, {0x41});
    v1[0] = 0x40;
    EXPECT_FALSE(lanrd::host::parseRtpPacket(v1));
    Bytes csrc = rtp(1, 1, false, {0x41});
    csrc[0] = 0x80 | 0x02;  // Two CSRCs announced, none present.
    EXPECT_FALSE(lanrd::host::parseRtpPacket(csrc));
    Bytes ext = rtp(1, 1, false, {0xBE, 0xDE, 0x00, 0x05});
    ext[0] = 0x90;  // Extension of 5 words announced, none present.
    EXPECT_FALSE(lanrd::host::parseRtpPacket(ext));
    Bytes pad = rtp(1, 1, false, {0x41, 9});
    pad[0] = 0xA0;  // Padding count 9 > payload.
    EXPECT_FALSE(lanrd::host::parseRtpPacket(pad));
    Bytes pad0 = rtp(1, 1, false, {0x41, 0});
    pad0[0] = 0xA0;  // Padding count 0 is invalid.
    EXPECT_FALSE(lanrd::host::parseRtpPacket(pad0));
}

TEST(RtpDepacketizer, SingleNalUnitsAndMarker) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(10, 3000, false, kSlice));
    EXPECT_TRUE(r.units.empty());
    d.feed(rtp(11, 3000, true, kSlice));  // Marker: emit.
    ASSERT_EQ(r.units.size(), 1u);
    EXPECT_EQ(r.units[0], annexB({kSlice, kSlice}));
    EXPECT_FALSE(r.keyframes[0]);
    EXPECT_EQ(r.lost, 0);
    EXPECT_EQ(d.counters().accessUnits, 1u);
}

TEST(RtpDepacketizer, StapAWithParameterSetsMakesAKeyframe) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(1, 0, false, stapA({kSps, kPps})));
    d.feed(rtp(2, 0, true, kIdr));
    ASSERT_EQ(r.units.size(), 1u);
    EXPECT_EQ(r.units[0], annexB({kSps, kPps, kIdr}));
    EXPECT_TRUE(r.keyframes[0]);
}

TEST(RtpDepacketizer, MalformedStapAIsLost) {
    Recorder r;
    RtpDepacketizer d(r);
    Bytes bad = stapA({kSps});
    bad.push_back(0x00);  // A truncated size field.
    d.feed(rtp(1, 0, true, bad));
    EXPECT_TRUE(r.units.empty());
    EXPECT_EQ(r.lost, 1);
    d.feed(rtp(2, 1, true, {0x78, 0x00, 0x09, 0x67}));  // Size 9 > remaining.
    EXPECT_EQ(r.lost, 2);
    d.feed(rtp(3, 2, true, {0x78}));  // Empty aggregation.
    EXPECT_EQ(r.lost, 3);
}

TEST(RtpDepacketizer, FuAReassemblesTheNalHeader) {
    Recorder r;
    RtpDepacketizer d(r);
    const Bytes big = {0x65, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    d.feed(rtp(1, 0, false, fuA(big, 0, 3, true, false)));
    d.feed(rtp(2, 0, false, fuA(big, 3, 6, false, false)));
    d.feed(rtp(3, 0, true, fuA(big, 6, 9, false, true)));
    ASSERT_EQ(r.units.size(), 1u);
    EXPECT_EQ(r.units[0], annexB({big}));
    EXPECT_TRUE(r.keyframes[0]);
}

TEST(RtpDepacketizer, LossInsideAnFuMarksTheAccessUnitLost) {
    Recorder r;
    RtpDepacketizer d(r);
    const Bytes big = {0x41, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    d.feed(rtp(1, 0, false, fuA(big, 0, 3, true, false)));
    // seq 2 lost
    d.feed(rtp(3, 0, true, fuA(big, 6, 9, false, true)));
    EXPECT_TRUE(r.units.empty());
    EXPECT_EQ(r.lost, 1);
    EXPECT_EQ(d.counters().gaps, 1u);

    // The next access unit is fine again.
    d.feed(rtp(4, 3000, true, kSlice));
    ASSERT_EQ(r.units.size(), 1u);
    EXPECT_EQ(r.lost, 1);
}

TEST(RtpDepacketizer, FuContinuationWithoutStartAndUnfinishedFu) {
    Recorder r;
    RtpDepacketizer d(r);
    const Bytes big = {0x41, 1, 2, 3, 4, 5, 6};
    d.feed(rtp(1, 0, true, fuA(big, 3, 6, false, true)));  // Its start was never seen.
    EXPECT_EQ(r.lost, 1);
    d.feed(rtp(2, 1, true, fuA(big, 0, 3, true, false)));  // Marker before the FU ended.
    EXPECT_EQ(r.lost, 2);
    d.feed(rtp(3, 2, false, fuA(big, 0, 3, true, false)));
    d.feed(rtp(4, 2, true, kSlice));  // A single NAL while the FU is still open.
    EXPECT_EQ(r.lost, 3);
    d.feed(rtp(5, 3, true, {0x7C}));  // FU-A without its FU header.
    EXPECT_EQ(r.lost, 4);
    EXPECT_TRUE(r.units.empty());
}

TEST(RtpDepacketizer, LossAtAnAccessUnitBoundaryIsReportedOnce) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(1, 0, true, kSlice));
    d.feed(rtp(5, 9000, true, kSlice));  // seq 2-4 lost: one or more whole access units.
    EXPECT_EQ(r.lost, 1);
    EXPECT_EQ(r.units.size(), 2u);  // The access unit at seq 5 itself is complete.
}

TEST(RtpDepacketizer, LostMarkerPacketIsCaughtByTheTimestampChange) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(1, 0, false, kSlice));
    // seq 2 (marker of ts 0) lost
    d.feed(rtp(3, 3000, true, kSlice));
    EXPECT_EQ(r.lost, 1);           // ts 0 was incomplete.
    ASSERT_EQ(r.units.size(), 1u);  // ts 3000 is whole.
}

TEST(RtpDepacketizer, TimestampChangeFinalizesWithoutMarker) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(1, 0, false, kSlice));
    d.feed(rtp(2, 3000, false, kIdr));
    ASSERT_EQ(r.units.size(), 1u);
    EXPECT_EQ(r.units[0], annexB({kSlice}));
    d.feed(rtp(3, 3000, true, kSlice));
    ASSERT_EQ(r.units.size(), 2u);
    EXPECT_EQ(r.units[1], annexB({kIdr, kSlice}));
}

TEST(RtpDepacketizer, DuplicatesAndLateOnesAreDropped) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(65535, 0, true, kSlice));
    d.feed(rtp(65535, 0, true, kSlice));  // Duplicate.
    d.feed(rtp(0, 3000, true, kSlice));   // Wraps around: no gap.
    d.feed(rtp(65000, 0, true, kSlice));  // Far in the past.
    EXPECT_EQ(r.units.size(), 2u);
    EXPECT_EQ(r.lost, 0);
    EXPECT_EQ(d.counters().late, 2u);
}

TEST(RtpDepacketizer, PrependsCachedParameterSetsToALaterIdr) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(1, 0, true, stapA({kSps, kPps, kIdr})));
    d.feed(rtp(2, 3000, true, kSlice));
    d.feed(rtp(3, 6000, true, kIdr));  // IDR alone: SPS/PPS are put back in front.
    ASSERT_EQ(r.units.size(), 3u);
    EXPECT_EQ(r.units[2], annexB({kSps, kPps, kIdr}));
    EXPECT_TRUE(r.keyframes[2]);

    // Only the missing one is added.
    d.feed(rtp(4, 9000, true, stapA({kPps, kIdr})));
    EXPECT_EQ(r.units[3], annexB({kSps, kPps, kIdr}));
}

TEST(RtpDepacketizer, SdpFallbackSeedsParameterSetsOnce) {
    Recorder r;
    int calls = 0;
    RtpDepacketizer d(r, [&] {
        ++calls;
        return std::vector<Bytes>{kSps, kPps};
    });
    d.feed(rtp(1, 0, true, kIdr));
    ASSERT_EQ(r.units.size(), 1u);
    EXPECT_EQ(r.units[0], annexB({kSps, kPps, kIdr}));
    d.feed(rtp(2, 3000, true, kIdr));
    EXPECT_EQ(calls, 1);  // Cached now.
    EXPECT_EQ(d.counters().missingParameterSets, 0u);
}

TEST(RtpDepacketizer, IdrWithNoParameterSetsAnywhereIsStillDelivered) {
    Recorder r;
    int calls = 0;
    RtpDepacketizer d(r, [&] {
        ++calls;
        return std::vector<Bytes>{};
    });
    d.feed(rtp(1, 0, true, kIdr));
    d.feed(rtp(2, 3000, true, kIdr));
    ASSERT_EQ(r.units.size(), 2u);
    EXPECT_EQ(r.units[0], annexB({kIdr}));
    EXPECT_EQ(calls, 1);  // Tried once per reset.
    EXPECT_EQ(d.counters().missingParameterSets, 2u);
}

TEST(RtpDepacketizer, ResetClearsAllState) {
    Recorder r;
    int calls = 0;
    RtpDepacketizer d(r, [&] {
        ++calls;
        return std::vector<Bytes>{};
    });
    d.feed(rtp(1, 0, true, stapA({kSps, kPps, kIdr})));  // Caches SPS/PPS.
    d.feed(rtp(2, 3000, false, kSlice));                 // A partial access unit.
    d.reset();

    d.feed(rtp(500, 9000, true, kIdr));  // No gap reported, partial unit forgotten, cache empty.
    EXPECT_EQ(r.lost, 0);
    ASSERT_EQ(r.units.size(), 2u);
    EXPECT_EQ(r.units[1], annexB({kIdr}));  // Nothing prepended after the reset.
    EXPECT_EQ(calls, 1);                    // The SDP fallback is available again.
}

TEST(RtpDepacketizer, UnsupportedNalTypesAndEmptyPayloads) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(1, 0, true, {0x19, 1, 2}));  // STAP-B (25)
    d.feed(rtp(2, 1, true, {0x00, 1}));     // Type 0
    d.feed(rtp(3, 2, true, {}));            // No payload
    EXPECT_EQ(r.lost, 3);
    EXPECT_EQ(d.counters().unsupportedNal, 2u);
}

TEST(RtpDepacketizer, RejectedDatagramsCountAsLost) {
    Recorder r;
    RtpDepacketizer d(r);
    d.feed(rtp(1, 0, true, kSlice));
    d.feed(Bytes{0x80, 0x60});  // Too short: rejected without touching the sequence state.
    d.feed(rtp(2, 3000, true, kSlice));
    EXPECT_EQ(r.lost, 0);
    EXPECT_EQ(d.counters().rejected, 1u);
    EXPECT_EQ(r.units.size(), 2u);
}

TEST(RtpDepacketizer, OversizedAccessUnitIsLost) {
    Recorder r;
    RtpDepacketizer d(r);
    Bytes chunk(60000, 0x11);
    chunk[0] = 0x41;
    std::uint16_t seq = 0;
    for (std::size_t total = 0; total <= lanrd::kMaxFrameBytes; total += chunk.size() + 4) {
        d.feed(rtp(seq++, 0, false, chunk));
    }
    d.feed(rtp(seq++, 0, true, kSlice));
    EXPECT_TRUE(r.units.empty());
    EXPECT_EQ(r.lost, 1);
    EXPECT_EQ(d.counters().oversized, 1u);
}

}  // namespace
