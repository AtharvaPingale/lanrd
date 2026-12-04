#include "lanrd/pair_client.h"

#include <algorithm>
#include <variant>
#include <vector>

#include <openssl/crypto.h>

#include "lanrd/wire.h"

namespace lanrd::pairing {
namespace {

using namespace std::chrono;

bool sendMessage(ByteStream& stream, const wire::ControlMessage& message) {
    std::vector<std::uint8_t> body;
    if (!wire::encodeControl(message, body)) {
        return false;
    }
    std::vector<std::uint8_t> frame(kControlLengthPrefix);
    wire::writeFrameLength(std::span(frame).first<kControlLengthPrefix>(),
                           static_cast<std::uint32_t>(body.size()));
    frame.insert(frame.end(), body.begin(), body.end());
    return stream.writeAll(frame);
}

std::optional<wire::ControlMessage> readMessage(ByteStream& stream, milliseconds timeout) {
    std::array<std::uint8_t, kControlLengthPrefix> prefix{};
    if (!stream.readExact(prefix, timeout)) {
        return std::nullopt;
    }
    const std::uint32_t length = wire::readFrameLength(prefix);
    if (!wire::isValidFrameLength(length, false)) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> body(length);
    if (!stream.readExact(body, timeout)) {
        return std::nullopt;
    }
    const auto decoded = wire::decodeControl(body);
    if (decoded.status != wire::DecodeStatus::Ok) {
        return std::nullopt;
    }
    return decoded.message;
}

ClientPairResult fail(std::string error, ClientPairStatus status = ClientPairStatus::Failed) {
    ClientPairResult r;
    r.status = status;
    r.error = std::move(error);
    return r;
}

}  // namespace

ClientPairResult::~ClientPairResult() {
    OPENSSL_cleanse(secret.data(), secret.size());
}

ClientPairResult runClientPairing(ByteStream& stream, const crypto::Secret32& token,
                                  std::string_view deviceName,
                                  const std::function<void(const std::string& code)>& onCode) {
    const auto step = duration_cast<milliseconds>(kPairStepTimeout);
    const auto decision = duration_cast<milliseconds>(kPairApprovalTimeout + kPairStepTimeout);

    auto key = crypto::EphemeralKey::generate();
    wire::Bytes16 nc{};
    if (!key || !crypto::randomBytes(nc)) {
        return fail("the random number generator failed");
    }
    const auto commit = crypto::pairCommit(key->publicKey(), nc);
    const auto nameBytes =
        std::span(reinterpret_cast<const std::uint8_t*>(deviceName.data()), deviceName.size());
    const auto proof = commit
                           ? crypto::pairRequestProof(token, kProtocolVersion, *commit, nameBytes)
                           : std::nullopt;
    if (!proof) {
        return fail("could not compute the pairing request");
    }
    wire::PairRequest request;
    request.version = kProtocolVersion;
    request.commit = *commit;
    request.tokenProof = *proof;
    request.deviceName = std::string(deviceName);
    if (!sendMessage(stream, request)) {
        return fail("could not send the pairing request");
    }

    // The host answers with its key, or with an ERROR if it speaks another version.
    const auto first = readMessage(stream, step);
    if (!first) {
        return fail("no answer from the host (wrong QR code, or the code expired?)");
    }
    if (const auto* e = std::get_if<wire::Error>(&*first)) {
        return fail(e->message,
                    e->code == static_cast<std::uint16_t>(wire::ErrorCode::VersionMismatch)
                        ? ClientPairStatus::VersionMismatch
                        : ClientPairStatus::Failed);
    }
    const auto* hostKey = std::get_if<wire::PairHostKey>(&*first);
    if (hostKey == nullptr) {
        return fail("the host sent an unexpected message");
    }
    const auto expected = crypto::pairHostProof(token, *commit, hostKey->hostKey);
    if (!expected || !crypto::constantTimeEqual(*expected, hostKey->hostProof)) {
        return fail("this is not the host in the QR code", ClientPairStatus::HostNotRecognized);
    }

    if (!sendMessage(stream, wire::PairReveal{key->publicKey(), nc})) {
        return fail("could not send the pairing key");
    }
    const auto transcript = crypto::pairTranscript(*commit, hostKey->hostKey, key->publicKey(), nc);
    const auto shared = key->agree(hostKey->hostKey);
    const auto code = transcript ? crypto::pairCode(*transcript) : std::nullopt;
    if (!shared || !code) {
        return fail("the host's key is not valid");
    }
    if (onCode) {
        onCode(*code);
    }

    const auto finalMessage = readMessage(stream, decision);
    if (!finalMessage) {
        ClientPairResult r = fail("no decision from the host");
        r.code = *code;
        return r;
    }
    const auto* result = std::get_if<wire::PairResult>(&*finalMessage);
    if (result == nullptr) {
        if (const auto* e = std::get_if<wire::Error>(&*finalMessage)) {
            ClientPairResult r = fail(e->message);
            r.code = *code;
            return r;
        }
        return fail("the host sent an unexpected message");
    }
    ClientPairResult r;
    r.code = *code;
    if (!result->approved) {
        r.status = ClientPairStatus::Denied;
        r.error = "the host did not approve this phone";
        return r;
    }
    const auto pairKey = crypto::pairKey(*shared, *transcript);
    std::array<std::uint8_t, kDeviceIdSize + 2> aad{};
    std::copy(result->deviceId.begin(), result->deviceId.end(), aad.begin());
    aad[kDeviceIdSize] = static_cast<std::uint8_t>(result->controlPort & 0xFF);
    aad[kDeviceIdSize + 1] = static_cast<std::uint8_t>(result->controlPort >> 8);
    const auto secret =
        pairKey ? crypto::openPairSecret(*pairKey, aad, result->sealedSecret) : std::nullopt;
    if (!secret) {
        r.error = "the device secret did not authenticate";
        return r;
    }
    r.status = ClientPairStatus::Approved;
    r.deviceId = result->deviceId;
    r.controlPort = result->controlPort;
    r.secret = *secret;
    return r;
}

}  // namespace lanrd::pairing
