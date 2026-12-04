#pragma once

// What lanrd-test-client keeps after pairing, like the phone's saved pairing: where the host is
// and this client's own device id and secret. A plain text file of `key=value` lines (hex for
// bytes), for the end-to-end scripts only.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#include "lanrd/crypto.h"
#include "lanrd/pairing_uri.h"

namespace lanrd::testclient {

struct Credentials {
    std::uint32_t hostIp = 0;
    std::uint16_t port = 0;
    pairing::HostId hostId{};
    pairing::DeviceId deviceId{};
    crypto::Secret32 secret{};

    Credentials() = default;
    Credentials(const Credentials&) = default;
    Credentials& operator=(const Credentials&) = default;
    ~Credentials();
};

std::string formatCredentials(const Credentials& c);
std::optional<Credentials> parseCredentials(const std::string& text);

bool saveCredentials(const std::filesystem::path& file, const Credentials& c);
std::optional<Credentials> loadCredentials(const std::filesystem::path& file);

}  // namespace lanrd::testclient
