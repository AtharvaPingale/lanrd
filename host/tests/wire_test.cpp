#include "lanrd/wire.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace lanrd::wire;
using Bytes = std::vector<std::uint8_t>;

Bytes encode(const ControlMessage& m) {
    Bytes out;
    EXPECT_TRUE(encodeControl(m, out));
    return out;
}

Bytes8 seq8(std::uint8_t start) {
    Bytes8 b{};
    for (std::size_t i = 0; i < b.size(); ++i)
        b[i] = static_cast<std::uint8_t>(start + i);
    return b;
}

PublicKey65 seq65(std::uint8_t start) {
    PublicKey65 b{};
    for (std::size_t i = 0; i < b.size(); ++i)
        b[i] = static_cast<std::uint8_t>(start + i);
    return b;
}

Sealed48 seq48(std::uint8_t start) {
    Sealed48 b{};
    for (std::size_t i = 0; i < b.size(); ++i)
        b[i] = static_cast<std::uint8_t>(start + i);
    return b;
}

Bytes16 seq16(std::uint8_t start) {
    Bytes16 b{};
    for (std::size_t i = 0; i < b.size(); ++i)
        b[i] = static_cast<std::uint8_t>(start + i);
    return b;
}

Bytes32 seq32(std::uint8_t start) {
    Bytes32 b{};
    for (std::size_t i = 0; i < b.size(); ++i)
        b[i] = static_cast<std::uint8_t>(start + i);
    return b;
}

// One sample of every control message, with non-default values in every field.
std::vector<ControlMessage> samples() {
    return {
        Hello{2, seq16(0x10), seq8(0x30), 9000, 3120, 1440, "Example Phone 01"},
        HelloAck{2, seq16(0x40), seq32(0x80)},
        Auth{seq32(0xA0)},
        PairRequest{2, seq32(0x10), seq32(0x50), "Example Phone 01"},
        PairHostKey{seq65(0x04), seq32(0x90)},
        PairReveal{seq65(0x04), seq16(0xC0)},
        PairResult{true, seq8(0x50), 9002, seq48(0x70)},
        PairResult{},
        StreamConfig{7, 0x01020304, 3440, 1440, 60, 20000, kCodecH264, 9001},
        Start{7},
        Stop{},
        Ping{42, 0x1122334455667788ULL},
        Pong{42, 0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL},
        RestartEncoder{7},
        ClientStats{3600, 2, 50, 48, 85, 31},
        MouseButton{2, 1, 65535, 0},
        Key{0x5B, 0, kKeyFlagDown | kKeyFlagExtended},
        Text{"Hello, \xE4\xB8\x96\xE7\x95\x8C \xF0\x9F\x91\x8B"},  // "Hello, 世界 👋"
        ReleaseAll{},
        Error{static_cast<std::uint16_t>(ErrorCode::CaptureLost), "screen locked"},
    };
}

TEST(WireControl, EverySampleRoundTrips) {
    for (const ControlMessage& m : samples()) {
        const Bytes body = encode(m);
        ASSERT_FALSE(body.empty());
        EXPECT_EQ(body[0], static_cast<std::uint8_t>(controlType(m)));
        const ControlDecodeResult r = decodeControl(body);
        ASSERT_EQ(r.status, DecodeStatus::Ok) << "type 0x" << std::hex << int(body[0]);
        EXPECT_EQ(r.type, body[0]);
        EXPECT_EQ(r.message, m) << "type 0x" << std::hex << int(body[0]);
    }
}

TEST(WireControl, OneByteShortOrLongIsMalformed) {
    for (const ControlMessage& m : samples()) {
        const Bytes body = encode(m);
        const Bytes shorter(body.begin(), body.end() - 1);
        Bytes longer = body;
        longer.push_back(0);
        EXPECT_EQ(decodeControl(shorter).status, DecodeStatus::Malformed)
            << "short type 0x" << std::hex << int(body[0]);
        EXPECT_EQ(decodeControl(longer).status, DecodeStatus::Malformed)
            << "long type 0x" << std::hex << int(body[0]);
    }
    EXPECT_EQ(decodeControl({}).status, DecodeStatus::Malformed);
}

TEST(WireControl, ExactLayouts) {
    // STREAM_CONFIG: 10 | epoch | first_frame_id | w | h | fps | bitrate | codec | input_port
    EXPECT_EQ(encode(StreamConfig{1, 0x01020304, 3440, 1440, 60, 20000, kCodecH264, 9001}),
              (Bytes{0x10, 0x01, 0x04, 0x03, 0x02, 0x01, 0x70, 0x0D, 0xA0, 0x05, 0x3C, 0x20, 0x4E,
                     0x00, 0x00, 0x01, 0x29, 0x23}));
    EXPECT_EQ(
        encode(Ping{0x01020304, 0x1122334455667788ULL}),
        (Bytes{0x13, 0x04, 0x03, 0x02, 0x01, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11}));
    EXPECT_EQ(encode(MouseButton{1, 1, 0x1234, 0xABCD}),
              (Bytes{0x20, 0x01, 0x01, 0x34, 0x12, 0xCD, 0xAB}));
    EXPECT_EQ(encode(Key{0x41, 0x1E, kKeyFlagDown}), (Bytes{0x21, 0x41, 0x00, 0x1E, 0x00, 0x01}));
    EXPECT_EQ(encode(Text{"hi"}), (Bytes{0x22, 0x02, 0x00, 'h', 'i'}));
    EXPECT_EQ(encode(Error{2, "busy"}), (Bytes{0x30, 0x02, 0x00, 0x04, 'b', 'u', 's', 'y'}));
    EXPECT_EQ(encode(Stop{}), (Bytes{0x12}));
    EXPECT_EQ(encode(RestartEncoder{9}), (Bytes{0x15, 0x09}));

    const Bytes hello = encode(Hello{2, seq16(0), seq8(0x30), 9000, 1080, 2400, "ab"});
    ASSERT_EQ(hello.size(), 1u + 2 + 16 + 8 + 2 + 2 + 2 + 1 + 2);
    EXPECT_EQ(hello[0], 0x01);
    EXPECT_EQ(hello[1], 0x02);  // version LE
    EXPECT_EQ(hello[2], 0x00);
    EXPECT_EQ(hello[3], 0x00);   // Nc[0]
    EXPECT_EQ(hello[18], 0x0F);  // Nc[15]
    EXPECT_EQ(hello[19], 0x30);  // device_id[0]
    EXPECT_EQ(hello[26], 0x37);  // device_id[7]
    EXPECT_EQ(hello[27], 0x28);  // video_port 9000 = 0x2328
    EXPECT_EQ(hello[28], 0x23);
    EXPECT_EQ(hello[33], 2);  // name_len
    EXPECT_EQ(hello[34], 'a');

    // Fixed sizes from PROTOCOL.md.
    EXPECT_EQ(encode(HelloAck{}).size(), 51u);
    EXPECT_EQ(encode(PairRequest{}).size(), 68u);
    EXPECT_EQ(encode(PairHostKey{}).size(), 98u);
    EXPECT_EQ(encode(PairReveal{}).size(), 82u);
    EXPECT_EQ(encode(PairResult{}).size(), 2u);
    EXPECT_EQ(encode(PairResult{true, {}, 0, {}}).size(), 60u);
    EXPECT_EQ(encode(Auth{}).size(), 33u);
    EXPECT_EQ(encode(Pong{}).size(), 21u);
    EXPECT_EQ(encode(ClientStats{}).size(), 21u);
}

TEST(WireControl, PairResultStatusMustBeZeroOrOneAndFieldsFollowOnlyWhenApproved) {
    Bytes denied = encode(PairResult{});
    EXPECT_EQ(denied, (Bytes{0x07, 0x00}));
    Bytes odd = denied;
    odd[1] = 2;
    EXPECT_EQ(decodeControl(odd).status, DecodeStatus::Malformed);
    Bytes deniedWithFields = encode(PairResult{true, seq8(1), 9002, seq48(2)});
    deniedWithFields[1] = 0;  // Says denied but carries the approved fields.
    EXPECT_EQ(decodeControl(deniedWithFields).status, DecodeStatus::Malformed);
    Bytes approvedWithoutFields = {0x07, 0x01};
    EXPECT_EQ(decodeControl(approvedWithoutFields).status, DecodeStatus::Malformed);
    const Bytes approved = encode(PairResult{true, seq8(1), 0x2A2B, seq48(2)});
    EXPECT_EQ(approved[2], 1);      // device_id[0]
    EXPECT_EQ(approved[10], 0x2B);  // control_port LE
    EXPECT_EQ(approved[11], 0x2A);
    EXPECT_EQ(approved[12], 2);  // sealed[0]
}

TEST(WireControl, StringLimits) {
    Bytes out;
    EXPECT_TRUE(encodeControl(Hello{2, {}, {}, 0, 0, 0, std::string(255, 'x')}, out));
    EXPECT_FALSE(encodeControl(Hello{2, {}, {}, 0, 0, 0, std::string(256, 'x')}, out));
    EXPECT_TRUE(encodeControl(Text{std::string(1024, 'x')}, out));
    EXPECT_EQ(decodeControl(out).status, DecodeStatus::Ok);
    EXPECT_FALSE(encodeControl(Text{std::string(1025, 'x')}, out));
    EXPECT_FALSE(encodeControl(Error{1, std::string(256, 'x')}, out));

    // A TEXT whose length field claims more than 1024 bytes is malformed even if they're present.
    Bytes big = {0x22, 0x01, 0x04};  // len = 1025
    big.resize(3 + 1025, 'y');
    EXPECT_EQ(decodeControl(big).status, DecodeStatus::Malformed);
}

TEST(WireControl, UnknownTypesAreReportedNotMalformed) {
    for (std::uint8_t type : {std::uint8_t{0x00}, std::uint8_t{0x08}, std::uint8_t{0x17},
                              std::uint8_t{0x7F}, std::uint8_t{0xFF}}) {
        const Bytes body = {type, 1, 2, 3};
        const ControlDecodeResult r = decodeControl(body);
        EXPECT_EQ(r.status, DecodeStatus::UnknownType) << int(type);
        EXPECT_EQ(r.type, type);
    }
}

TEST(WireControl, FrameLength) {
    std::array<std::uint8_t, 4> prefix{};
    writeFrameLength(prefix, 0x00010000);
    EXPECT_EQ(prefix, (std::array<std::uint8_t, 4>{0x00, 0x00, 0x01, 0x00}));
    EXPECT_EQ(readFrameLength(prefix), 65536u);

    EXPECT_FALSE(isValidFrameLength(0, false));
    EXPECT_TRUE(isValidFrameLength(1, false));
    EXPECT_TRUE(isValidFrameLength(65536, false));
    EXPECT_FALSE(isValidFrameLength(65537, false));
    EXPECT_FALSE(isValidFrameLength(16, true));  // shorter than MIN_SEALED_CONTROL
    EXPECT_TRUE(isValidFrameLength(17, true));
}

// --- Video ---

Bytes videoDatagram(const VideoHeader& h, std::size_t ciphertext) {
    Bytes d(lanrd::kVideoHeaderSize + ciphertext + lanrd::kGcmTag, 0xEE);
    writeVideoHeader(
        std::span<std::uint8_t, lanrd::kVideoHeaderSize>(d.data(), lanrd::kVideoHeaderSize), h);
    return d;
}

VideoHeader header(std::uint16_t index, std::uint16_t count) {
    VideoHeader h;
    h.flags = index == count - 1 ? kVideoFlagLast : 0;
    h.epoch = 3;
    h.seq = 0x0102030405060708ULL;
    h.frameId = 0xAABBCCDD;
    h.packetIndex = index;
    h.packetCount = count;
    h.hostSendTsUs = 0x11223344;
    return h;
}

TEST(WireVideo, HeaderLayoutAndRoundTrip) {
    VideoHeader h = header(1, 2);
    h.flags |= kVideoFlagKeyframe;
    const Bytes d = videoDatagram(h, 10);
    const Bytes expected = {0x01, 0x01, 0x03, 0x03, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
                            0xDD, 0xCC, 0xBB, 0xAA, 0x01, 0x00, 0x02, 0x00, 0x44, 0x33, 0x22, 0x11};
    EXPECT_EQ(Bytes(d.begin(), d.begin() + 24), expected);

    const auto p = parseVideoDatagram(d);
    ASSERT_TRUE(p);
    EXPECT_EQ(p->header, h);
    EXPECT_TRUE(p->header.keyframe());
    EXPECT_TRUE(p->header.last());
    EXPECT_EQ(p->aad.size(), 24u);
    EXPECT_EQ(p->sealed.size(), 10u + 16u);
}

TEST(WireVideo, SizesAndChunking) {
    EXPECT_TRUE(parseVideoDatagram(videoDatagram(header(0, 1), 1)));     // smallest
    EXPECT_TRUE(parseVideoDatagram(videoDatagram(header(0, 1), 1200)));  // largest
    EXPECT_FALSE(parseVideoDatagram(videoDatagram(header(0, 1), 0)));    // no ciphertext
    EXPECT_FALSE(parseVideoDatagram(videoDatagram(header(0, 1), 1201)));
    EXPECT_TRUE(parseVideoDatagram(videoDatagram(header(0, 2), 1200)));   // non-last, full chunk
    EXPECT_FALSE(parseVideoDatagram(videoDatagram(header(0, 2), 1199)));  // non-last, short
    EXPECT_FALSE(parseVideoDatagram(Bytes(40, 0)));
}

TEST(WireVideo, RejectsBadFields) {
    Bytes wrongVersion = videoDatagram(header(0, 1), 5);
    wrongVersion[0] = 2;
    EXPECT_FALSE(parseVideoDatagram(wrongVersion));
    Bytes wrongKind = videoDatagram(header(0, 1), 5);
    wrongKind[1] = 0x02;
    EXPECT_FALSE(parseVideoDatagram(wrongKind));

    EXPECT_FALSE(parseVideoDatagram(videoDatagram(header(0, 0), 5)));  // count 0
    VideoHeader past = header(0, 2);
    past.packetIndex = 2;
    past.flags = kVideoFlagLast;
    EXPECT_FALSE(parseVideoDatagram(videoDatagram(past, 5)));  // index >= count

    VideoHeader missingLast = header(1, 2);
    missingLast.flags = 0;
    EXPECT_FALSE(parseVideoDatagram(videoDatagram(missingLast, 5)));
    VideoHeader earlyLast = header(0, 2);
    earlyLast.flags = kVideoFlagLast;
    EXPECT_FALSE(parseVideoDatagram(videoDatagram(earlyLast, 1200)));

    VideoHeader tooMany = header(0, 3497);
    EXPECT_EQ(lanrd::kMaxPacketsPerFrame, 3496u);
    EXPECT_FALSE(parseVideoDatagram(videoDatagram(tooMany, 1200)));
    EXPECT_TRUE(parseVideoDatagram(videoDatagram(header(3495, 3496), 1)));

    VideoHeader unknownFlag = header(0, 1);
    unknownFlag.flags |= 0x80;  // Unknown flag bits are ignored.
    EXPECT_TRUE(parseVideoDatagram(videoDatagram(unknownFlag, 5)));
}

// --- Client UDP ---

Bytes clientDatagram(ClientKind kind, std::uint64_t seq, std::size_t plaintext) {
    Bytes d(lanrd::kClientUdpHeaderSize + plaintext + lanrd::kGcmTag, 0xEE);
    writeClientUdpHeader(
        std::span<std::uint8_t, lanrd::kClientUdpHeaderSize>(d.data(), lanrd::kClientUdpHeaderSize),
        {kind, seq});
    return d;
}

TEST(WireClientUdp, HeaderLayoutAndSizes) {
    const Bytes d = clientDatagram(ClientKind::Nack, 0x0807060504030201ULL, 10);
    EXPECT_EQ(Bytes(d.begin(), d.begin() + 12),
              (Bytes{0x01, 0x03, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}));
    const auto p = parseClientUdpDatagram(d);
    ASSERT_TRUE(p);
    EXPECT_EQ(p->header.kind, ClientKind::Nack);
    EXPECT_EQ(p->header.seq, 0x0807060504030201ULL);
    EXPECT_EQ(p->aad.size(), 12u);
    EXPECT_EQ(p->sealed.size(), 10u + 16u);

    EXPECT_TRUE(parseClientUdpDatagram(clientDatagram(ClientKind::Input, 1, 5)));
    EXPECT_FALSE(parseClientUdpDatagram(clientDatagram(ClientKind::Input, 1, 4)));
    EXPECT_FALSE(parseClientUdpDatagram(clientDatagram(ClientKind::Input, 1, 6)));
    EXPECT_TRUE(parseClientUdpDatagram(clientDatagram(ClientKind::Nack, 1, 10)));   // 1 range
    EXPECT_TRUE(parseClientUdpDatagram(clientDatagram(ClientKind::Nack, 1, 134)));  // 32 ranges
    EXPECT_FALSE(parseClientUdpDatagram(clientDatagram(ClientKind::Nack, 1, 9)));
    EXPECT_FALSE(parseClientUdpDatagram(clientDatagram(ClientKind::Nack, 1, 135)));
}

TEST(WireClientUdp, RejectsBadFixedFields) {
    Bytes reserved = clientDatagram(ClientKind::Input, 1, 5);
    reserved[3] = 1;
    EXPECT_FALSE(parseClientUdpDatagram(reserved));
    Bytes version = clientDatagram(ClientKind::Input, 1, 5);
    version[0] = 0;
    EXPECT_FALSE(parseClientUdpDatagram(version));
    Bytes kind = clientDatagram(ClientKind::Input, 1, 5);
    kind[1] = 0x01;  // VIDEO is host -> client only
    EXPECT_FALSE(parseClientUdpDatagram(kind));
    EXPECT_FALSE(parseClientUdpDatagram(Bytes(28, 0)));
}

TEST(WireInput, RoundTripAndLayout) {
    std::array<std::uint8_t, kInputPlaintextSize> buf{};
    ASSERT_EQ(encodeInput(MouseAbs{0x1234, 0xFFFF}, buf), 5u);
    EXPECT_EQ(buf, (std::array<std::uint8_t, 5>{0x01, 0x34, 0x12, 0xFF, 0xFF}));
    auto r = decodeInput(buf);
    ASSERT_EQ(r.status, DecodeStatus::Ok);
    EXPECT_EQ(std::get<MouseAbs>(r.event), (MouseAbs{0x1234, 0xFFFF}));

    ASSERT_EQ(encodeInput(Scroll{-120, 360}, buf), 5u);
    EXPECT_EQ(buf, (std::array<std::uint8_t, 5>{0x03, 0x88, 0xFF, 0x68, 0x01}));
    r = decodeInput(buf);
    ASSERT_EQ(r.status, DecodeStatus::Ok);
    EXPECT_EQ(std::get<Scroll>(r.event), (Scroll{-120, 360}));

    std::array<std::uint8_t, 4> tooSmall{};
    EXPECT_EQ(encodeInput(MouseAbs{}, tooSmall), 0u);
}

TEST(WireInput, UnknownAndMalformed) {
    EXPECT_EQ(decodeInput(Bytes{0x02, 0, 0, 0, 0}).status, DecodeStatus::UnknownType);  // MOUSE_REL
    EXPECT_EQ(decodeInput(Bytes{0x09, 0, 0, 0, 0}).status, DecodeStatus::UnknownType);
    EXPECT_EQ(decodeInput(Bytes{0x01, 0, 0, 0}).status, DecodeStatus::Malformed);
    EXPECT_EQ(decodeInput(Bytes{0x03, 0, 0, 0, 0, 0}).status, DecodeStatus::Malformed);
    EXPECT_EQ(decodeInput(Bytes{}).status, DecodeStatus::Malformed);
}

TEST(WireNack, RoundTripAndLayout) {
    Nack n;
    n.epoch = 4;
    n.frameId = 0x01020304;
    n.rangeCount = 2;
    n.ranges[0] = {3, 1};
    n.ranges[1] = {10, 5};
    std::array<std::uint8_t, kMaxNackPlaintext> buf{};
    const std::size_t len = encodeNack(n, buf);
    ASSERT_EQ(len, 14u);
    EXPECT_EQ(Bytes(buf.begin(), buf.begin() + len),
              (Bytes{0x04, 0x04, 0x03, 0x02, 0x01, 0x02, 0x03, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x05,
                     0x00}));
    const auto d = decodeNack(std::span(buf).first(len));
    ASSERT_TRUE(d);
    EXPECT_EQ(d->epoch, 4);
    EXPECT_EQ(d->frameId, 0x01020304u);
    ASSERT_EQ(d->activeRanges().size(), 2u);
    EXPECT_EQ(d->activeRanges()[1], (NackRange{10, 5}));
}

TEST(WireNack, WholeFrameAndLimits) {
    Nack whole;
    whole.frameId = 99;
    whole.rangeCount = 1;
    whole.ranges[0] = kWholeFrame;
    std::array<std::uint8_t, kMaxNackPlaintext> buf{};
    const std::size_t len = encodeNack(whole, buf);
    ASSERT_EQ(len, 10u);
    EXPECT_EQ(buf[6], 0x00);
    EXPECT_EQ(buf[8], 0xFF);
    EXPECT_EQ(buf[9], 0xFF);
    const auto d = decodeNack(std::span(buf).first(len));
    ASSERT_TRUE(d);
    EXPECT_EQ(d->ranges[0], kWholeFrame);

    Nack full;
    full.rangeCount = 32;
    for (auto& r : full.ranges)
        r = {1, 1};
    EXPECT_EQ(encodeNack(full, buf), kMaxNackPlaintext);
    EXPECT_TRUE(decodeNack(buf));

    Nack none;
    EXPECT_EQ(encodeNack(none, buf), 0u);  // range_count 0
    full.rangeCount = 33;
    EXPECT_EQ(encodeNack(full, buf), 0u);

    EXPECT_FALSE(decodeNack(Bytes{0, 0, 0, 0, 0, 0}));                 // range_count 0
    EXPECT_FALSE(decodeNack(Bytes{0, 0, 0, 0, 0, 33}));                // range_count 33
    EXPECT_FALSE(decodeNack(Bytes{0, 0, 0, 0, 0, 1, 0, 0, 0, 0}));     // count 0
    EXPECT_FALSE(decodeNack(Bytes{0, 0, 0, 0, 0, 1, 0, 0, 1}));        // truncated
    EXPECT_FALSE(decodeNack(Bytes{0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0}));  // trailing byte
}

TEST(WireSerial, IsNewerHandlesWraparound) {
    EXPECT_TRUE(isNewer(1, 0));
    EXPECT_FALSE(isNewer(0, 1));
    EXPECT_FALSE(isNewer(5, 5));
    EXPECT_TRUE(isNewer(0, 0xFFFFFFFFu));  // 0 follows 0xFFFFFFFF
    EXPECT_TRUE(isNewer(10, 0xFFFFFFF0u));
    EXPECT_TRUE(isNewer(0x7FFFFFFFu, 0));
    EXPECT_FALSE(isNewer(0x80000000u, 0));  // exactly half way is not newer
}

}  // namespace
