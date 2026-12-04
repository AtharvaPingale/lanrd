#include "lanrd/bytes.h"

#include <array>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace {

using lanrd::ByteReader;
using lanrd::ByteWriter;

TEST(Bytes, WritesLittleEndian) {
    std::array<std::uint8_t, 17> buf{};
    ByteWriter w(buf);
    w.u8(0xAB);
    w.u16(0x1234);
    w.u32(0x89ABCDEF);
    w.u64(0x0102030405060708ULL);
    w.i16(-2);
    ASSERT_TRUE(w.ok());
    EXPECT_EQ(w.size(), 17u);
    const std::array<std::uint8_t, 17> expected = {0xAB, 0x34, 0x12, 0xEF, 0xCD, 0xAB,
                                                   0x89, 0x08, 0x07, 0x06, 0x05, 0x04,
                                                   0x03, 0x02, 0x01, 0xFE, 0xFF};
    EXPECT_EQ(buf, expected);
}

TEST(Bytes, ReadsWhatItWrote) {
    std::array<std::uint8_t, 17> buf{};
    ByteWriter w(buf);
    w.u8(7);
    w.u16(65535);
    w.u32(0xDEADBEEF);
    w.u64(~0ULL);
    w.i16(-32768);
    ByteReader r(buf);
    EXPECT_EQ(r.u8(), 7);
    EXPECT_EQ(r.u16(), 65535);
    EXPECT_EQ(r.u32(), 0xDEADBEEFu);
    EXPECT_EQ(r.u64(), ~0ULL);
    EXPECT_EQ(r.i16(), -32768);
    EXPECT_TRUE(r.consumedExactly());
}

TEST(Bytes, ReaderFailsStickilyAtTheEnd) {
    const std::array<std::uint8_t, 3> buf = {1, 2, 3};
    ByteReader r(buf);
    EXPECT_EQ(r.u16(), 0x0201);
    EXPECT_EQ(r.u16(), 0);  // Only one byte left.
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.u8(), 0);  // Still failed, even though a byte remains.
    EXPECT_EQ(r.remaining(), 0u);
    EXPECT_FALSE(r.consumedExactly());
}

TEST(Bytes, ReaderBytesAndCopy) {
    const std::array<std::uint8_t, 6> buf = {1, 2, 3, 4, 5, 6};
    ByteReader r(buf);
    const auto two = r.bytes(2);
    ASSERT_EQ(two.size(), 2u);
    EXPECT_EQ(two[1], 2);
    std::array<std::uint8_t, 4> rest{};
    r.copyTo(rest);
    EXPECT_EQ(rest[3], 6);
    EXPECT_TRUE(r.consumedExactly());

    ByteReader short_(buf);
    EXPECT_TRUE(short_.bytes(7).empty());
    EXPECT_FALSE(short_.ok());
}

TEST(Bytes, TrailingBytesMeanNotConsumedExactly) {
    const std::array<std::uint8_t, 3> buf = {1, 2, 3};
    ByteReader r(buf);
    r.u16();
    EXPECT_TRUE(r.ok());
    EXPECT_FALSE(r.consumedExactly());
}

TEST(Bytes, WriterFailsStickilyWhenFull) {
    std::array<std::uint8_t, 3> buf{};
    ByteWriter w(buf);
    w.u16(1);
    w.u16(2);  // Doesn't fit.
    EXPECT_FALSE(w.ok());
    w.u8(3);  // Fits, but the writer has already failed.
    EXPECT_EQ(w.size(), 2u);
    EXPECT_EQ(buf[2], 0);

    std::vector<std::uint8_t> empty;
    ByteWriter none(empty);
    none.bytes({});
    EXPECT_TRUE(none.ok());
}

}  // namespace
