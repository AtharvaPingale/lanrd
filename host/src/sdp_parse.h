#pragma once

// The SDP fallback for SPS/PPS (PLAN.md 6.1.4): FFmpeg writes sprop-parameter-sets to the SDP
// file it creates with -sdp_file.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace lanrd::host {

// Standard base64 (RFC 4648), with or without '=' padding. nullopt on any other character or a
// malformed length.
std::optional<std::vector<std::uint8_t>> decodeBase64(std::string_view text);

// The NAL units (no start codes) listed in the first `sprop-parameter-sets=` parameter of an
// a=fmtp line, comma-separated base64. nullopt if there is none or any entry is invalid or empty.
std::optional<std::vector<std::vector<std::uint8_t>>> parseSpropParameterSets(std::string_view sdp);

// Reads the SDP file (at most 64 KiB) and parses it. nullopt if it can't be read.
std::optional<std::vector<std::vector<std::uint8_t>>> readSpropParameterSets(
    const std::filesystem::path& sdpFile);

}  // namespace lanrd::host
