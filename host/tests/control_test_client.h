#pragma once

// The client side of the control protocol, scripted by tests: framing, the handshake with the
// common/ crypto, and sealed messages in both directions. Works over any Transport.

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/crypto.h"
#include "lanrd/pairing_uri.h"
#include "lanrd/wire.h"

#include "transport.h"

namespace lanrd::host::test {

using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;

inline crypto::Secret32 secretOf(std::uint8_t b) {
    crypto::Secret32 s;
    s.fill(b);
    return s;
}

inline pairing::DeviceId testDeviceId() {
    return {1, 2, 3, 4, 5, 6, 7, 8};
}

inline wire::Hello defaultHello() {
    wire::Hello h;
    h.nc.fill(0x5A);
    h.deviceId = testDeviceId();
    h.videoPort = 9000;
    h.clientScreenW = 3120;
    h.clientScreenH = 1440;
    h.deviceName = "test phone";
    return h;
}

// The client side of the protocol, scripted by each test.
class TestClient {
public:
    TestClient(std::unique_ptr<Transport> t, crypto::Secret32 secret)
        : t_(std::move(t)), secret_(secret) {}

    void sendRaw(const Bytes& b) { ASSERT_TRUE(t_->writeAll(b)); }

    void sendPlain(const wire::ControlMessage& m) {
        Bytes body;
        ASSERT_TRUE(wire::encodeControl(m, body));
        sendFrame(body);
    }

    void sendFrame(const Bytes& body) {
        Bytes f(4);
        wire::writeFrameLength(std::span(f).first<4>(), static_cast<std::uint32_t>(body.size()));
        f.insert(f.end(), body.begin(), body.end());
        sendRaw(f);
    }

    // A frame read within `timeout`, or nullopt if the host closed or nothing came.
    std::optional<Bytes> readFrame(std::chrono::milliseconds timeout = 2s) {
        std::array<std::uint8_t, 4> prefix{};
        const auto deadline = Transport::Clock::now() + timeout;
        if (t_->readExact(prefix, deadline) != Transport::ReadStatus::Ok) {
            return std::nullopt;
        }
        lastPrefix_ = prefix;
        Bytes body(wire::readFrameLength(prefix));
        if (t_->readExact(body, deadline) != Transport::ReadStatus::Ok) {
            return std::nullopt;
        }
        return body;
    }

    std::optional<wire::ControlMessage> readPlain(std::chrono::milliseconds timeout = 2s) {
        const auto body = readFrame(timeout);
        if (!body) {
            return std::nullopt;
        }
        const auto r = wire::decodeControl(*body);
        EXPECT_EQ(r.status, wire::DecodeStatus::Ok);
        return r.message;
    }

    // HELLO -> HELLO_ACK (host proof verified) -> AUTH. False if the host's proof is wrong.
    bool handshake(const wire::Hello& hello = defaultHello()) {
        Bytes helloBody;
        EXPECT_TRUE(wire::encodeControl(hello, helloBody));
        sendFrame(helloBody);
        const auto ack = readPlain();
        if (!ack || !std::holds_alternative<wire::HelloAck>(*ack)) {
            return false;
        }
        const auto& a = std::get<wire::HelloAck>(*ack);
        const auto core = crypto::helloAckCore(a.version, a.nh);
        transcript_ = *crypto::transcriptHash(helloBody, core);
        if (!crypto::constantTimeEqual(*crypto::hostProof(secret_, *transcript_), a.hostProof)) {
            return false;
        }
        wire::Auth auth;
        auth.clientProof = *crypto::clientProof(secret_, *transcript_);
        sendPlain(auth);
        keys_ = *crypto::deriveSessionKeys(secret_, *transcript_);
        sealer_ = crypto::AeadChannel::create(keys_->ctrlC2H, Channel::CtrlC2H);
        opener_ = crypto::AeadChannel::create(keys_->ctrlH2C, Channel::CtrlH2C);
        return true;
    }

    void sendSealedBody(const Bytes& body) {
        Bytes f(4 + body.size() + kGcmTag);
        const auto prefix = std::span(f).first<4>();
        wire::writeFrameLength(prefix, static_cast<std::uint32_t>(body.size() + kGcmTag));
        ASSERT_TRUE(sealer_->seal(sendCounter_++, prefix, body, std::span(f).subspan(4)));
        sendRaw(f);
    }

    void sendSealed(const wire::ControlMessage& m) {
        Bytes body;
        ASSERT_TRUE(wire::encodeControl(m, body));
        sendSealedBody(body);
    }

    std::optional<wire::ControlMessage> readSealed(std::chrono::milliseconds timeout = 2s) {
        const auto body = readFrame(timeout);
        if (!body || body->size() < kMinSealedControl) {
            return std::nullopt;
        }
        Bytes plain(body->size() - kGcmTag);
        if (!opener_->open(receiveCounter_, lastPrefix_, *body, plain)) {
            ADD_FAILURE() << "sealed frame " << receiveCounter_ << " did not open";
            return std::nullopt;
        }
        ++receiveCounter_;
        const auto r = wire::decodeControl(plain);
        EXPECT_EQ(r.status, wire::DecodeStatus::Ok);
        return r.message;
    }

    // True if the host closed the stream (no more frames).
    bool closedByHost(std::chrono::milliseconds timeout = 2s) { return !readFrame(timeout); }

    const crypto::SessionKeys& keys() const { return *keys_; }

private:
    std::unique_ptr<Transport> t_;
    crypto::Secret32 secret_;
    std::optional<crypto::Digest32> transcript_;
    std::optional<crypto::SessionKeys> keys_;
    std::optional<crypto::AeadChannel> sealer_;
    std::optional<crypto::AeadChannel> opener_;
    std::array<std::uint8_t, 4> lastPrefix_{};
    std::uint64_t sendCounter_ = 0;
    std::uint64_t receiveCounter_ = 0;
};

}  // namespace lanrd::host::test
