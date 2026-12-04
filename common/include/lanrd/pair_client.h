#pragma once

// The client side of the pairing exchange (protocol/PROTOCOL.md section 7, D-068), in C++ for the
// test client and the host tests. The Android app has its own implementation of the same
// messages, checked against protocol/test-vectors/pairing.json.

#include <chrono>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "lanrd/crypto.h"
#include "lanrd/pairing_uri.h"

namespace lanrd::pairing {

// A blocking byte stream. `readExact` fails on a timeout, a close or an error.
class ByteStream {
public:
    virtual ~ByteStream() = default;
    virtual bool writeAll(std::span<const std::uint8_t> bytes) = 0;
    virtual bool readExact(std::span<std::uint8_t> out, std::chrono::milliseconds timeout) = 0;
};

enum class ClientPairStatus {
    Approved,
    Denied,             // The user at the PC said no, or it timed out.
    HostNotRecognized,  // The host could not prove it holds the QR token.
    VersionMismatch,
    Failed,  // Anything else: a closed connection, a malformed message, a timeout.
};

struct ClientPairResult {
    ClientPairStatus status = ClientPairStatus::Failed;
    std::string error;
    std::string code;  // The six digits, once known (also when the host later says no).
    DeviceId deviceId{};
    std::uint16_t controlPort = 0;
    crypto::Secret32 secret{};  // The device secret, when approved.

    ClientPairResult() = default;
    ClientPairResult(const ClientPairResult&) = default;
    ClientPairResult& operator=(const ClientPairResult&) = default;
    ~ClientPairResult();
};

// Runs the exchange on `stream` with the token from the QR code. `onCode` is called with the six
// digits as soon as they are known, before the host decides.
ClientPairResult runClientPairing(ByteStream& stream, const crypto::Secret32& token,
                                  std::string_view deviceName,
                                  const std::function<void(const std::string& code)>& onCode);

}  // namespace lanrd::pairing
