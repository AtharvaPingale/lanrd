#pragma once

// H.264 Annex B helpers (PLAN.md 6.1.4). Pure functions, no allocation.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace lanrd::host::h264 {

// NAL unit types used by the host (ITU-T H.264 table 7-1, RFC 6184).
inline constexpr std::uint8_t kNalSlice = 1;
inline constexpr std::uint8_t kNalIdr = 5;
inline constexpr std::uint8_t kNalSps = 7;
inline constexpr std::uint8_t kNalPps = 8;
inline constexpr std::uint8_t kNalStapA = 24;  // RTP aggregation packet
inline constexpr std::uint8_t kNalFuA = 28;    // RTP fragmentation unit

inline constexpr std::array<std::uint8_t, 4> kStartCode = {0, 0, 0, 1};

constexpr std::uint8_t nalType(std::uint8_t header) {
    return header & 0x1F;
}

struct StartCode {
    std::size_t pos = 0;  // First byte of the start code.
    std::size_t len = 0;  // 3 (00 00 01) or 4 (00 00 00 01).
};

// The first start code that begins at or after `from`, or nullopt.
std::optional<StartCode> findStartCode(std::span<const std::uint8_t> data, std::size_t from);

// Calls f(nal) for every NAL unit of an Annex B byte stream, without its start code. Bytes
// before the first start code are skipped, and so are empty NAL units.
template <typename F>
void forEachNal(std::span<const std::uint8_t> annexB, F&& f) {
    auto sc = findStartCode(annexB, 0);
    while (sc) {
        const std::size_t begin = sc->pos + sc->len;
        const auto next = findStartCode(annexB, begin);
        const std::size_t end = next ? next->pos : annexB.size();
        if (end > begin) {
            f(annexB.subspan(begin, end - begin));
        }
        sc = next;
    }
}

}  // namespace lanrd::host::h264
