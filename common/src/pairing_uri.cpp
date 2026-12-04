#include "lanrd/pairing_uri.h"

#include <algorithm>
#include <charconv>

#include <openssl/crypto.h>

namespace lanrd::pairing {
namespace {

constexpr std::string_view kPrefix = "lanrd://pair?";
constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int base64UrlValue(char c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '-') {
        return 62;
    }
    if (c == '_') {
        return 63;
    }
    return -1;
}

bool isDigits(std::string_view s) {
    if (s.empty()) {
        return false;
    }
    for (const char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

// Decimal without leading zeros (except "0"), at most `maxDigits` digits.
std::optional<std::uint32_t> parseDecimal(std::string_view s, std::size_t maxDigits) {
    if (!isDigits(s) || s.size() > maxDigits || (s.size() > 1 && s[0] == '0')) {
        return std::nullopt;
    }
    std::uint32_t v = 0;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

}  // namespace

PairingUri::~PairingUri() {
    OPENSSL_cleanse(token.data(), token.size());
}

std::string base64UrlEncode(std::span<const std::uint8_t> bytes) {
    std::string out;
    out.reserve((bytes.size() * 4 + 2) / 3);
    std::size_t i = 0;
    for (; i + 3 <= bytes.size(); i += 3) {
        const std::uint32_t v =
            (std::uint32_t{bytes[i]} << 16) | (std::uint32_t{bytes[i + 1]} << 8) | bytes[i + 2];
        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
        out += kAlphabet[(v >> 6) & 63];
        out += kAlphabet[v & 63];
    }
    const std::size_t rest = bytes.size() - i;
    if (rest == 1) {
        const std::uint32_t v = std::uint32_t{bytes[i]} << 16;
        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
    } else if (rest == 2) {
        const std::uint32_t v =
            (std::uint32_t{bytes[i]} << 16) | (std::uint32_t{bytes[i + 1]} << 8);
        out += kAlphabet[(v >> 18) & 63];
        out += kAlphabet[(v >> 12) & 63];
        out += kAlphabet[(v >> 6) & 63];
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> base64UrlDecode(std::string_view text) {
    if (text.size() % 4 == 1) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> out;
    out.reserve(text.size() * 3 / 4);
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : text) {
        const int v = base64UrlValue(c);
        if (v < 0) {
            return std::nullopt;
        }
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>(acc >> bits));
            acc &= (1u << bits) - 1;
        }
    }
    if (acc != 0) {
        return std::nullopt;  // Unused bits must be zero.
    }
    return out;
}

std::string formatIpv4(std::uint32_t ip) {
    return std::to_string(ip >> 24) + '.' + std::to_string((ip >> 16) & 0xFF) + '.' +
           std::to_string((ip >> 8) & 0xFF) + '.' + std::to_string(ip & 0xFF);
}

std::optional<std::uint32_t> parseIpv4(std::string_view text) {
    std::uint32_t ip = 0;
    for (int part = 0; part < 4; ++part) {
        const std::size_t dot = part < 3 ? text.find('.') : text.size();
        if (dot == std::string_view::npos) {
            return std::nullopt;
        }
        const auto v = parseDecimal(text.substr(0, dot), 3);
        if (!v || *v > 255) {
            return std::nullopt;
        }
        ip = (ip << 8) | *v;
        text.remove_prefix(part < 3 ? dot + 1 : dot);
    }
    return ip;
}

std::string hostIdHex(const HostId& id) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    for (const std::uint8_t b : id) {
        out += kHex[b >> 4];
        out += kHex[b & 15];
    }
    return out;
}

std::string makeUri(const PairingUri& p) {
    return std::string(kPrefix) + "h=" + formatIpv4(p.hostIp) + "&p=" + std::to_string(p.port) +
           "&id=" + hostIdHex(p.hostId) + "&t=" + base64UrlEncode(p.token);
}

std::optional<PairingUri> parseUri(std::string_view uri) {
    if (uri.substr(0, kPrefix.size()) != kPrefix) {
        return std::nullopt;
    }
    std::string_view rest = uri.substr(kPrefix.size());
    PairingUri p;
    bool haveH = false;
    bool haveP = false;
    bool haveId = false;
    bool haveT = false;
    while (true) {
        const std::size_t amp = rest.find('&');
        const std::string_view param = rest.substr(0, amp);
        const std::size_t eq = param.find('=');
        if (eq == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view key = param.substr(0, eq);
        const std::string_view value = param.substr(eq + 1);
        if (key == "h" && !haveH) {
            const auto ip = parseIpv4(value);
            if (!ip) {
                return std::nullopt;
            }
            p.hostIp = *ip;
            haveH = true;
        } else if (key == "p" && !haveP) {
            const auto port = parseDecimal(value, 5);
            if (!port || *port == 0 || *port > 65535) {
                return std::nullopt;
            }
            p.port = static_cast<std::uint16_t>(*port);
            haveP = true;
        } else if (key == "id" && !haveId) {
            if (value.size() != 2 * kHostIdSize) {
                return std::nullopt;
            }
            for (std::size_t i = 0; i < kHostIdSize; ++i) {
                const int hi = hexValue(value[2 * i]);
                const int lo = hexValue(value[2 * i + 1]);
                if (hi < 0 || lo < 0) {
                    return std::nullopt;
                }
                p.hostId[i] = static_cast<std::uint8_t>((hi << 4) | lo);
            }
            haveId = true;
        } else if (key == "t" && !haveT) {
            auto bytes = base64UrlDecode(value);
            const bool ok = bytes && bytes->size() == kSecretSize;
            if (ok) {
                std::copy(bytes->begin(), bytes->end(), p.token.begin());
            }
            if (bytes) {
                OPENSSL_cleanse(bytes->data(), bytes->size());
            }
            if (!ok) {
                return std::nullopt;
            }
            haveT = true;
        } else {
            return std::nullopt;  // Unknown or repeated parameter.
        }
        if (amp == std::string_view::npos) {
            break;
        }
        rest.remove_prefix(amp + 1);
    }
    if (!haveH || !haveP || !haveId || !haveT) {
        return std::nullopt;
    }
    return p;
}

}  // namespace lanrd::pairing
