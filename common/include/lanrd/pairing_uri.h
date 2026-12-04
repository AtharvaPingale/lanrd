#pragma once

// The pairing URI (protocol/PROTOCOL.md section 7, D-068):
//   lanrd://pair?h=<host IPv4>&p=<port>&id=<16 hex chars>&t=<base64url, no padding, 32-byte token>
// The host prints it (and its QR code) with `lanrd-host pair`; clients parse it. The token is
// good for one pairing and a few minutes; it is not a session secret.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "lanrd/constants.h"
#include "lanrd/crypto.h"

namespace lanrd::pairing {

using HostId = std::array<std::uint8_t, kHostIdSize>;
using DeviceId = std::array<std::uint8_t, kDeviceIdSize>;  // One per paired phone.

struct PairingUri {
    std::uint32_t hostIp = 0;  // IPv4, host byte order.
    std::uint16_t port = 0;
    HostId hostId{};
    crypto::Secret32 token{};  // The one-time pairing token.

    PairingUri() = default;
    PairingUri(const PairingUri&) = default;
    PairingUri& operator=(const PairingUri&) = default;
    ~PairingUri();
    bool operator==(const PairingUri&) const = default;
};

// RFC 4648 section 5 alphabet, no padding.
std::string base64UrlEncode(std::span<const std::uint8_t> bytes);
// Rejects padding, characters outside the alphabet, a length of 1 mod 4, and non-zero unused
// bits in the last character (so every byte string has exactly one accepted encoding).
std::optional<std::vector<std::uint8_t>> base64UrlDecode(std::string_view text);

// Dotted-quad decimal ("192.168.1.5").
std::string formatIpv4(std::uint32_t ip);
// Four decimal parts 0-255 without leading zeros ("0" itself is fine), nothing else.
std::optional<std::uint32_t> parseIpv4(std::string_view text);

// Lowercase hex, 16 characters.
std::string hostIdHex(const HostId& id);

std::string makeUri(const PairingUri& p);

// Accepts exactly the scheme and path "lanrd://pair?" followed by the four parameters h, p, id
// and t, each exactly once, in any order, with nothing else: no unknown or empty parameters,
// no percent-encoding, no fragment. h: parseIpv4. p: 1-65535 without leading zeros. id: 16
// lowercase hex characters. t: base64url without padding of exactly 32 bytes.
std::optional<PairingUri> parseUri(std::string_view uri);

}  // namespace lanrd::pairing
