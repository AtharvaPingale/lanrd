// fuzz_control: the control channel parsers (PLAN.md 7.9, 9.4).
//
// 1. decodeControl() on the whole input. Anything that decodes must re-encode to the same bytes.
// 2. A TCP reader loop over the input as a byte stream: length prefix, frame-length validation
//    (plaintext for the first frame, sealed afterwards, as after the handshake), AEAD open with
//    the implicit counter, then decode.
// 3. Seal the input as a control body, open it again, and check it comes back unchanged.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "lanrd/constants.h"
#include "lanrd/crypto.h"
#include "lanrd/wire.h"

#include "fuzz_check.h"

namespace {

using namespace lanrd;
using lanrd::crypto::AeadChannel;

AeadChannel& controlChannel() {
    static std::optional<AeadChannel> channel = [] {
        crypto::Key16 key{};
        key.fill(0x11);
        return AeadChannel::create(key, Channel::CtrlC2H);
    }();
    LANRD_FUZZ_CHECK(channel.has_value());
    return *channel;
}

void decodeAndRoundTrip(std::span<const std::uint8_t> body) {
    const wire::ControlDecodeResult r = wire::decodeControl(body);
    switch (r.status) {
        case wire::DecodeStatus::Ok: {
            LANRD_FUZZ_CHECK(!body.empty() && r.type == body[0]);
            LANRD_FUZZ_CHECK(static_cast<std::uint8_t>(wire::controlType(r.message)) == r.type);
            std::vector<std::uint8_t> again;
            LANRD_FUZZ_CHECK(wire::encodeControl(r.message, again));
            LANRD_FUZZ_CHECK(std::ranges::equal(again, body));
            break;
        }
        case wire::DecodeStatus::UnknownType:
            LANRD_FUZZ_CHECK(!body.empty() && r.type == body[0]);
            break;
        case wire::DecodeStatus::Malformed:
            break;
    }
}

void readerLoop(std::span<const std::uint8_t> stream) {
    AeadChannel& channel = controlChannel();
    bool sealed = false;  // The first frame is the plaintext HELLO.
    std::uint64_t counter = 0;
    std::size_t pos = 0;
    while (stream.size() - pos >= kControlLengthPrefix) {
        const auto prefix = stream.subspan(pos).first<kControlLengthPrefix>();
        const std::uint32_t len = wire::readFrameLength(prefix);
        pos += kControlLengthPrefix;
        if (!wire::isValidFrameLength(len, sealed) || len > stream.size() - pos) {
            return;  // The session would close (bad length) or wait for more bytes.
        }
        const auto body = stream.subspan(pos, len);
        pos += len;
        if (!sealed) {
            decodeAndRoundTrip(body);
            sealed = true;
            continue;
        }
        std::vector<std::uint8_t> plaintext(len - kGcmTag);
        if (channel.open(counter++, prefix, body, plaintext)) {
            decodeAndRoundTrip(plaintext);
        }
    }
}

void sealOpenRoundTrip(std::span<const std::uint8_t> body) {
    AeadChannel& channel = controlChannel();
    if (body.size() + kGcmTag > kMaxControlFrame) {
        return;
    }
    std::array<std::uint8_t, kControlLengthPrefix> aad{};
    const auto len = static_cast<std::uint32_t>(body.size() + kGcmTag);
    wire::writeFrameLength(aad, len);
    LANRD_FUZZ_CHECK(wire::readFrameLength(aad) == len);

    const std::uint64_t counter = body.size();  // Any value; it only has to match.
    std::vector<std::uint8_t> sealedBody(len);
    LANRD_FUZZ_CHECK(channel.seal(counter, aad, body, sealedBody));
    std::vector<std::uint8_t> opened(body.size());
    LANRD_FUZZ_CHECK(channel.open(counter, aad, sealedBody, opened));
    LANRD_FUZZ_CHECK(std::ranges::equal(opened, body));
    if (!sealedBody.empty()) {
        sealedBody.back() ^= 0x01;  // A flipped tag bit must fail.
        LANRD_FUZZ_CHECK(!channel.open(counter, aad, sealedBody, opened));
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::span<const std::uint8_t> input(data, size);
    decodeAndRoundTrip(input);
    readerLoop(input);
    sealOpenRoundTrip(input);
    return 0;
}
