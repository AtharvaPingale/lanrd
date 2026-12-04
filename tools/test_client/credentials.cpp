#include "credentials.h"

#include <windows.h>

#include <fstream>
#include <map>
#include <sstream>

namespace lanrd::testclient {
namespace {

std::string hex(std::span<const std::uint8_t> b) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    for (const std::uint8_t v : b) {
        out += kDigits[v >> 4];
        out += kDigits[v & 0xF];
    }
    return out;
}

template <std::size_t N>
bool fromHex(const std::string& text, std::array<std::uint8_t, N>& out) {
    if (text.size() != 2 * N) {
        return false;
    }
    const auto digit = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    for (std::size_t i = 0; i < N; ++i) {
        const int hi = digit(text[2 * i]);
        const int lo = digit(text[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = static_cast<std::uint8_t>(hi * 16 + lo);
    }
    return true;
}

}  // namespace

Credentials::~Credentials() {
    ::SecureZeroMemory(secret.data(), secret.size());
}

std::string formatCredentials(const Credentials& c) {
    return "host_ip=" + pairing::formatIpv4(c.hostIp) + "\nport=" + std::to_string(c.port) +
           "\nhost_id=" + hex(c.hostId) + "\ndevice_id=" + hex(c.deviceId) +
           "\nsecret=" + hex(c.secret) + "\n";
}

std::optional<Credentials> parseCredentials(const std::string& text) {
    std::map<std::string, std::string> values;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            return std::nullopt;
        }
        values[line.substr(0, eq)] = line.substr(eq + 1);
    }
    Credentials c;
    const auto ip = pairing::parseIpv4(values["host_ip"]);
    int port = 0;
    try {
        port = std::stoi(values["port"]);
    } catch (...) {
        return std::nullopt;
    }
    if (!ip || port < 1 || port > 65535 || !fromHex(values["host_id"], c.hostId) ||
        !fromHex(values["device_id"], c.deviceId) || !fromHex(values["secret"], c.secret)) {
        return std::nullopt;
    }
    c.hostIp = *ip;
    c.port = static_cast<std::uint16_t>(port);
    return c;
}

bool saveCredentials(const std::filesystem::path& file, const Credentials& c) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << formatCredentials(c);
    return static_cast<bool>(out);
}

std::optional<Credentials> loadCredentials(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::stringstream text;
    text << in.rdbuf();
    return parseCredentials(text.str());
}

}  // namespace lanrd::testclient
