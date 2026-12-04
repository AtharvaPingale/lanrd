#include "sdp_parse.h"

#include <fstream>
#include <iterator>
#include <string>

namespace lanrd::host {
namespace {

int base64Value(char c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

bool isSpace(char c) {
    return c == ' ' || c == '\t';
}

}  // namespace

std::optional<std::vector<std::uint8_t>> decodeBase64(std::string_view text) {
    while (!text.empty() && text.back() == '=') {
        text.remove_suffix(1);
    }
    if (text.size() % 4 == 1) {
        return std::nullopt;  // No valid encoding ends with a single leftover character.
    }
    std::vector<std::uint8_t> out;
    out.reserve(text.size() * 3 / 4);
    std::uint32_t acc = 0;
    int bits = 0;
    for (char c : text) {
        const int v = base64Value(c);
        if (v < 0) {
            return std::nullopt;
        }
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>(acc >> bits));
        }
    }
    return out;
}

std::optional<std::vector<std::vector<std::uint8_t>>> parseSpropParameterSets(
    std::string_view sdp) {
    constexpr std::string_view kKey = "sprop-parameter-sets=";
    std::size_t lineStart = 0;
    while (lineStart < sdp.size()) {
        std::size_t lineEnd = sdp.find('\n', lineStart);
        if (lineEnd == std::string_view::npos) {
            lineEnd = sdp.size();
        }
        std::string_view line = sdp.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.starts_with("a=fmtp:")) {
            continue;
        }
        const std::size_t key = line.find(kKey);
        if (key == std::string_view::npos) {
            continue;
        }
        std::string_view value = line.substr(key + kKey.size());
        const std::size_t valueEnd = value.find_first_of("; \t");
        if (valueEnd != std::string_view::npos) {
            value = value.substr(0, valueEnd);
        }

        std::vector<std::vector<std::uint8_t>> nals;
        std::size_t pos = 0;
        while (pos <= value.size()) {
            std::size_t comma = value.find(',', pos);
            if (comma == std::string_view::npos) {
                comma = value.size();
            }
            std::string_view entry = value.substr(pos, comma - pos);
            while (!entry.empty() && isSpace(entry.front())) {
                entry.remove_prefix(1);
            }
            auto nal = decodeBase64(entry);
            if (!nal || nal->empty()) {
                return std::nullopt;
            }
            nals.push_back(std::move(*nal));
            pos = comma + 1;
        }
        return nals;
    }
    return std::nullopt;
}

std::optional<std::vector<std::vector<std::uint8_t>>> readSpropParameterSets(
    const std::filesystem::path& sdpFile) {
    constexpr std::size_t kMaxSdp = 64 * 1024;
    std::ifstream in(sdpFile, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::string text(kMaxSdp, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(in.gcount()));
    return parseSpropParameterSets(text);
}

}  // namespace lanrd::host
