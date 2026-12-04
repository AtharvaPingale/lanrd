#pragma once

// Bounds-checked little-endian readers and writers (PLAN.md 5.1, section 8).
// Neither throws: a read or write past the end sets a sticky failure flag and returns zeros,
// so callers check ok() once after a sequence of operations.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace lanrd {

class ByteReader {
public:
    explicit ByteReader(std::span<const std::uint8_t> data) noexcept : data_(data) {}

    std::uint8_t u8() noexcept {
        const auto b = take(1);
        return b.empty() ? 0 : b[0];
    }
    std::uint16_t u16() noexcept { return static_cast<std::uint16_t>(le(take(2))); }
    std::uint32_t u32() noexcept { return static_cast<std::uint32_t>(le(take(4))); }
    std::uint64_t u64() noexcept { return le(take(8)); }
    std::int16_t i16() noexcept { return static_cast<std::int16_t>(u16()); }

    // The next n bytes, or an empty span (and failure) if fewer remain.
    std::span<const std::uint8_t> bytes(std::size_t n) noexcept { return take(n); }

    template <std::size_t N>
    void copyTo(std::array<std::uint8_t, N>& out) noexcept {
        const auto b = take(N);
        if (b.empty()) {
            out.fill(0);
        } else {
            std::memcpy(out.data(), b.data(), N);
        }
    }

    std::size_t remaining() const noexcept { return ok_ ? data_.size() - pos_ : 0; }
    bool ok() const noexcept { return ok_; }
    // True if every read succeeded and nothing is left over: the input had exactly the right size.
    bool consumedExactly() const noexcept { return ok_ && pos_ == data_.size(); }

private:
    std::span<const std::uint8_t> take(std::size_t n) noexcept {
        if (!ok_ || n > data_.size() - pos_) {
            ok_ = false;
            return {};
        }
        const auto out = data_.subspan(pos_, n);
        pos_ += n;
        return out;
    }

    static std::uint64_t le(std::span<const std::uint8_t> b) noexcept {
        std::uint64_t v = 0;
        for (std::size_t i = b.size(); i-- > 0;) {
            v = (v << 8) | b[i];
        }
        return v;
    }

    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

class ByteWriter {
public:
    explicit ByteWriter(std::span<std::uint8_t> out) noexcept : out_(out) {}

    void u8(std::uint8_t v) noexcept { put(v, 1); }
    void u16(std::uint16_t v) noexcept { put(v, 2); }
    void u32(std::uint32_t v) noexcept { put(v, 4); }
    void u64(std::uint64_t v) noexcept { put(v, 8); }
    void i16(std::int16_t v) noexcept { put(static_cast<std::uint16_t>(v), 2); }

    void bytes(std::span<const std::uint8_t> b) noexcept {
        if (!reserve(b.size())) {
            return;
        }
        if (!b.empty()) {
            std::memcpy(out_.data() + pos_, b.data(), b.size());
        }
        pos_ += b.size();
    }

    std::size_t size() const noexcept { return pos_; }
    bool ok() const noexcept { return ok_; }
    std::span<std::uint8_t> written() const noexcept { return out_.first(pos_); }

private:
    bool reserve(std::size_t n) noexcept {
        if (!ok_ || n > out_.size() - pos_) {
            ok_ = false;
            return false;
        }
        return true;
    }

    void put(std::uint64_t v, std::size_t n) noexcept {
        if (!reserve(n)) {
            return;
        }
        for (std::size_t i = 0; i < n; ++i) {
            out_[pos_ + i] = static_cast<std::uint8_t>(v >> (8 * i));
        }
        pos_ += n;
    }

    std::span<std::uint8_t> out_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

}  // namespace lanrd
