// fuzz_udp: the UDP parsers and the receive path (PLAN.md 7.2, 7.9, 9.4).
//
// 1. parseVideoDatagram (client receive path) and parseClientUdpDatagram (host receive path):
//    accepted headers must re-encode to the same bytes, and the full check -> open -> commit path
//    must leave the replay window untouched when the packet doesn't authenticate.
// 2. decodeInput and decodeNack (including WHOLE_FRAME) on the raw input, as a decrypted payload:
//    anything that decodes must re-encode to the same bytes.
// 3. ReplayWindow against a simple reference model, driven by the input as a script of
//    check/commit steps whose seqs cluster around the window edges.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <variant>

#include "lanrd/bytes.h"
#include "lanrd/constants.h"
#include "lanrd/crypto.h"
#include "lanrd/replay_window.h"
#include "lanrd/wire.h"

#include "fuzz_check.h"

namespace {

using namespace lanrd;
using lanrd::crypto::AeadChannel;

AeadChannel& channelFor(Channel c) {
    static std::array<std::optional<AeadChannel>, 6> channels;
    auto& slot = channels[static_cast<std::size_t>(c)];
    if (!slot) {
        crypto::Key16 key{};
        key.fill(static_cast<std::uint8_t>(0x20 + static_cast<int>(c)));
        slot = AeadChannel::create(key, c);
    }
    LANRD_FUZZ_CHECK(slot.has_value());
    return *slot;
}

// The receive path for one datagram. The window starts with a few seqs committed, so a forged
// packet has state it could corrupt.
void receive(Channel c, std::uint64_t seq, std::span<const std::uint8_t> aad,
             std::span<const std::uint8_t> sealed) {
    ReplayWindow window;
    for (std::uint64_t s : {std::uint64_t{100}, std::uint64_t{103}, std::uint64_t{110}}) {
        window.commit(s);
    }
    std::array<bool, 16> before{};
    for (std::size_t i = 0; i < before.size(); ++i) {
        before[i] = window.check(98 + i);
    }

    std::array<std::uint8_t, kMaxVideoDatagram> out{};  // Larger than any datagram payload.
    LANRD_FUZZ_CHECK(sealed.size() >= kGcmTag && sealed.size() - kGcmTag <= out.size());
    const OpenResult r = openWithReplay(window, channelFor(c), seq, aad, sealed,
                                        std::span(out).first(sealed.size() - kGcmTag));
    if (r != OpenResult::Ok) {
        // Nothing an unauthenticated packet does may move the window (invariant 7.2).
        LANRD_FUZZ_CHECK(window.newest() == 110);
        for (std::size_t i = 0; i < before.size(); ++i) {
            LANRD_FUZZ_CHECK(window.check(98 + i) == before[i]);
        }
    }
}

void video(std::span<const std::uint8_t> datagram) {
    const auto p = wire::parseVideoDatagram(datagram);
    if (!p) {
        return;
    }
    LANRD_FUZZ_CHECK(p->aad.size() == kVideoHeaderSize);
    LANRD_FUZZ_CHECK(p->sealed.size() == datagram.size() - kVideoHeaderSize);
    LANRD_FUZZ_CHECK(p->header.packetIndex < p->header.packetCount);
    LANRD_FUZZ_CHECK(p->header.packetCount <= kMaxPacketsPerFrame);
    std::array<std::uint8_t, kVideoHeaderSize> again{};
    wire::writeVideoHeader(again, p->header);
    LANRD_FUZZ_CHECK(std::ranges::equal(again, p->aad));
    receive(Channel::Video, p->header.seq, p->aad, p->sealed);
}

void clientDatagram(std::span<const std::uint8_t> datagram) {
    const auto p = wire::parseClientUdpDatagram(datagram);
    if (!p) {
        return;
    }
    LANRD_FUZZ_CHECK(p->aad.size() == kClientUdpHeaderSize);
    std::array<std::uint8_t, kClientUdpHeaderSize> again{};
    wire::writeClientUdpHeader(again, p->header);
    LANRD_FUZZ_CHECK(std::ranges::equal(again, p->aad));
    const Channel c = p->header.kind == wire::ClientKind::Input ? Channel::Input : Channel::Nack;
    receive(c, p->header.seq, p->aad, p->sealed);
}

void plaintexts(std::span<const std::uint8_t> payload) {
    const wire::InputDecodeResult input = wire::decodeInput(payload);
    if (input.status == wire::DecodeStatus::Ok) {
        std::array<std::uint8_t, wire::kInputPlaintextSize> again{};
        LANRD_FUZZ_CHECK(wire::encodeInput(input.event, again) == again.size());
        LANRD_FUZZ_CHECK(std::ranges::equal(again, payload));
    }

    if (const auto nack = wire::decodeNack(payload)) {
        LANRD_FUZZ_CHECK(nack->rangeCount >= 1 && nack->rangeCount <= kMaxNackRanges);
        for (const wire::NackRange& range : nack->activeRanges()) {
            LANRD_FUZZ_CHECK(range.count != 0);
        }
        std::array<std::uint8_t, wire::kMaxNackPlaintext> again{};
        const std::size_t len = wire::encodeNack(*nack, again);
        LANRD_FUZZ_CHECK(len == payload.size());
        LANRD_FUZZ_CHECK(std::ranges::equal(std::span(again).first(len), payload));
    }
}

// Reference model: everything ever committed, plus the newest seq.
struct ModelWindow {
    std::set<std::uint64_t> seen;
    std::uint64_t top = 0;
    bool any = false;

    bool check(std::uint64_t seq) const {
        if (!any || seq > top) {
            return true;
        }
        return top - seq < ReplayWindow::kSize && !seen.contains(seq);
    }
    void commit(std::uint64_t seq) {
        if (!check(seq)) {
            return;
        }
        seen.insert(seq);
        top = any ? std::max(top, seq) : seq;
        any = true;
    }
};

// Each step: an op byte (bit 0: commit if accepted; bit 1: absolute seq), then either a u64 seq or
// an i16 offset from the newest seq, so most steps land near the window.
void replayWindow(std::span<const std::uint8_t> script) {
    ReplayWindow window;
    ModelWindow model;
    ByteReader r(script);
    for (int steps = 0; steps < 512 && r.remaining() > 0; ++steps) {
        const std::uint8_t op = r.u8();
        std::uint64_t seq = 0;
        if (op & 0x02) {
            seq = r.u64();
        } else {
            const auto delta = static_cast<std::int64_t>(r.i16()) * ((op & 0x04) ? 64 : 1);
            seq = model.top + static_cast<std::uint64_t>(delta);  // Wraps like the u64 it is.
        }
        if (!r.ok()) {
            return;
        }
        const bool accepted = window.check(seq);
        LANRD_FUZZ_CHECK(accepted == model.check(seq));
        if (accepted && (op & 0x01)) {
            window.commit(seq);
            model.commit(seq);
        } else if (!accepted) {
            window.commit(seq);  // Committing a rejected seq must be a no-op.
        }
        LANRD_FUZZ_CHECK(window.empty() == !model.any);
        LANRD_FUZZ_CHECK(!model.any || window.newest() == model.top);
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::span<const std::uint8_t> input(data, size);
    video(input);
    clientDatagram(input);
    plaintexts(input);
    replayWindow(input);
    return 0;
}
