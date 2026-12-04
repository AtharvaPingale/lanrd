#include "pair_server.h"

#include <windows.h>

#include <algorithm>
#include <variant>
#include <vector>

#include "lanrd/wire.h"

namespace lanrd::host {
namespace {

using Clock = Transport::Clock;

bool sendMessage(Transport& transport, const wire::ControlMessage& message) {
    std::vector<std::uint8_t> body;
    if (!wire::encodeControl(message, body)) {
        return false;
    }
    std::vector<std::uint8_t> frame(kControlLengthPrefix);
    wire::writeFrameLength(std::span(frame).first<kControlLengthPrefix>(),
                           static_cast<std::uint32_t>(body.size()));
    frame.insert(frame.end(), body.begin(), body.end());
    return transport.writeAll(frame);
}

std::optional<wire::ControlMessage> readMessage(Transport& transport, Clock::time_point deadline) {
    std::array<std::uint8_t, kControlLengthPrefix> prefix{};
    if (transport.readExact(prefix, deadline) != Transport::ReadStatus::Ok) {
        return std::nullopt;
    }
    const std::uint32_t length = wire::readFrameLength(prefix);
    if (!wire::isValidFrameLength(length, false)) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> body(length);
    if (transport.readExact(body, deadline) != Transport::ReadStatus::Ok) {
        return std::nullopt;
    }
    const auto decoded = wire::decodeControl(body);
    if (decoded.status != wire::DecodeStatus::Ok) {
        return std::nullopt;
    }
    return decoded.message;
}

PairExchangeResult bad(std::string detail) {
    PairExchangeResult r;
    r.outcome = PairOutcome::BadRequest;
    r.detail = std::move(detail);
    return r;
}

}  // namespace

std::string printableName(const std::string& name) {
    std::string out;
    std::size_t chars = 0;
    for (std::size_t i = 0; i < name.size() && chars < 40; ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (c < 0x20 || c == 0x7F) {
            out += '?';
            ++chars;
        } else if (c < 0x80) {
            out += static_cast<char>(c);
            ++chars;
        } else {
            // Keep a UTF-8 sequence whole; a stray continuation byte becomes '?'.
            std::size_t n = (c >= 0xF0 && c < 0xF8) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 0;
            bool valid = n > 0 && i + n <= name.size();
            for (std::size_t k = 1; valid && k < n; ++k) {
                valid = (static_cast<unsigned char>(name[i + k]) & 0xC0) == 0x80;
            }
            if (valid && n < 5) {
                out.append(name, i, n);
                i += n - 1;
            } else {
                out += '?';
            }
            ++chars;
        }
    }
    return out;
}

PairExchangeResult runHostPairing(Transport& transport, const crypto::Secret32& token,
                                  std::uint16_t controlPort, PairApprover& approver,
                                  const std::function<bool(const PairedDevice&)>& store) {
    const auto stepDeadline = [] { return Clock::now() + kPairStepTimeout; };

    // 1. The request: it must prove the phone holds the token (constant time).
    const auto first = readMessage(transport, stepDeadline());
    if (!first) {
        return bad("no pairing request");
    }
    const auto* request = std::get_if<wire::PairRequest>(&*first);
    if (request == nullptr) {
        return bad("the first message was not a pairing request");
    }
    if (request->version != kProtocolVersion) {
        sendMessage(transport,
                    wire::Error{static_cast<std::uint16_t>(wire::ErrorCode::VersionMismatch),
                                "this host speaks protocol version 2"});
        return bad("version " + std::to_string(request->version));
    }
    const auto nameBytes =
        std::span(reinterpret_cast<const std::uint8_t*>(request->deviceName.data()),
                  request->deviceName.size());
    const auto expected =
        crypto::pairRequestProof(token, request->version, request->commit, nameBytes);
    if (!expected || !crypto::constantTimeEqual(*expected, request->tokenProof)) {
        return bad("wrong token (an old or someone else's QR code)");
    }

    // 2. Our key, with proof that we hold the token too.
    auto key = crypto::EphemeralKey::generate();
    const auto hostProof =
        key ? crypto::pairHostProof(token, request->commit, key->publicKey()) : std::nullopt;
    if (!hostProof) {
        return bad("could not make a key");
    }
    if (!sendMessage(transport, wire::PairHostKey{key->publicKey(), *hostProof})) {
        return bad("could not send the host key");
    }

    // 3. The client reveals the key it committed to; both sides now know the six digits.
    const auto second = readMessage(transport, stepDeadline());
    const auto* reveal = second ? std::get_if<wire::PairReveal>(&*second) : nullptr;
    if (reveal == nullptr) {
        return bad("no key from the phone");
    }
    const auto commit = crypto::pairCommit(reveal->clientKey, reveal->nc);
    if (!commit || !crypto::constantTimeEqual(*commit, request->commit)) {
        return bad("the phone's key does not match what it committed to");
    }
    const auto transcript =
        crypto::pairTranscript(request->commit, key->publicKey(), reveal->clientKey, reveal->nc);
    const auto shared = key->agree(reveal->clientKey);
    const auto code = transcript ? crypto::pairCode(*transcript) : std::nullopt;
    if (!shared || !code) {
        return bad("the phone's key is not valid");
    }

    PairExchangeResult result;
    result.deviceName = printableName(request->deviceName);
    result.code = *code;

    // 4. The user decides. Nothing secret exists yet.
    const bool approved =
        approver.approve(result.deviceName, *code,
                         std::chrono::duration_cast<std::chrono::seconds>(kPairApprovalTimeout));
    if (!approved) {
        sendMessage(transport, wire::PairResult{});
        result.outcome = PairOutcome::Denied;
        return result;
    }

    // 5. Create the phone's secret, save it, and only then hand it over.
    PairedDevice device;
    device.name = result.deviceName;
    if (!crypto::randomBytes(device.id) || !crypto::randomBytes(device.secret)) {
        sendMessage(transport, wire::PairResult{});
        result.outcome = PairOutcome::StoreFailed;
        result.detail = "the random number generator failed";
        return result;
    }
    const auto pairKey = crypto::pairKey(*shared, *transcript);
    std::array<std::uint8_t, kDeviceIdSize + 2> aad{};
    std::copy(device.id.begin(), device.id.end(), aad.begin());
    aad[kDeviceIdSize] = static_cast<std::uint8_t>(controlPort & 0xFF);
    aad[kDeviceIdSize + 1] = static_cast<std::uint8_t>(controlPort >> 8);
    const auto sealed =
        pairKey ? crypto::sealPairSecret(*pairKey, aad, device.secret) : std::nullopt;
    if (!sealed || !store(device)) {
        sendMessage(transport, wire::PairResult{});
        result.outcome = PairOutcome::StoreFailed;
        result.detail = sealed ? "the phone could not be saved" : "could not seal the secret";
        return result;
    }
    wire::PairResult out;
    out.approved = true;
    out.deviceId = device.id;
    out.controlPort = controlPort;
    out.sealedSecret = *sealed;
    if (!sendMessage(transport, out)) {
        // The phone is saved but never got its secret; it can be removed or paired again.
        result.outcome = PairOutcome::StoreFailed;
        result.detail = "the phone went away before it got its key";
        return result;
    }
    result.outcome = PairOutcome::Approved;
    return result;
}

}  // namespace lanrd::host
