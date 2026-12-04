// fuzz_rtp: the RTP depacketizer and the H.264/SDP helpers (PLAN.md 6.1.4, 9.4).
//
// 1. The input as a sequence of datagrams (u16 LE length, then that many bytes) fed to an
//    RtpDepacketizer, with a reset in the middle when the first byte says so. Every access unit
//    must be Annex B with 4-byte start codes, at most MAX_FRAME_BYTES, and flagged as a keyframe
//    exactly when it contains an IDR.
// 2. parseSpropParameterSets on the input as text, and forEachNal on the raw input.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "lanrd/constants.h"

#include "fuzz_check.h"
#include "h264_util.h"
#include "rtp_depacketizer.h"
#include "sdp_parse.h"

namespace {

using namespace lanrd;
using namespace lanrd::host;

class CheckingSink : public RtpDepacketizer::Sink {
public:
    void onAccessUnit(std::span<const std::uint8_t> annexB, bool keyframe) override {
        LANRD_FUZZ_CHECK(!annexB.empty() && annexB.size() <= kMaxFrameBytes);
        LANRD_FUZZ_CHECK(annexB.size() >= 5 && annexB[0] == 0 && annexB[1] == 0 && annexB[2] == 0 &&
                         annexB[3] == 1);
        bool idr = false;
        h264::forEachNal(annexB, [&](std::span<const std::uint8_t> nal) {
            LANRD_FUZZ_CHECK(!nal.empty());
            idr = idr || h264::nalType(nal[0]) == h264::kNalIdr;
        });
        LANRD_FUZZ_CHECK(idr == keyframe);
    }
    void onAccessUnitLost() override {}
};

// The SDP fallback hands out fixed parameter sets, so the prepend path gets exercised.
std::vector<std::vector<std::uint8_t>> fixedParameterSets() {
    return {{0x67, 0x64, 0x00, 0x2A}, {0x68, 0xEE, 0x3C, 0xB0}};
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::span<const std::uint8_t> input(data, size);

    static CheckingSink sink;
    static RtpDepacketizer depacketizer(sink, fixedParameterSets);  // 4 MiB: allocate once.
    depacketizer.reset();

    const bool resetHalfway = size > 0 && (data[0] & 1);
    std::size_t pos = size > 0 ? 1 : 0;
    int datagrams = 0;
    while (size - pos >= 2) {
        const std::size_t len = data[pos] | (std::size_t{data[pos + 1]} << 8);
        pos += 2;
        if (len > size - pos) {
            break;
        }
        depacketizer.feed(input.subspan(pos, len));
        pos += len;
        if (resetHalfway && ++datagrams == 4) {
            depacketizer.reset();
        }
    }

    const std::string_view text(reinterpret_cast<const char*>(data), size);
    if (const auto sets = parseSpropParameterSets(text)) {
        for (const auto& nal : *sets) {
            LANRD_FUZZ_CHECK(!nal.empty());
        }
    }
    std::size_t total = 0;
    h264::forEachNal(input, [&](std::span<const std::uint8_t> nal) {
        LANRD_FUZZ_CHECK(!nal.empty() && nal.data() >= data &&
                         nal.data() + nal.size() <= data + size);
        total += nal.size();
    });
    LANRD_FUZZ_CHECK(total <= size);
    return 0;
}
