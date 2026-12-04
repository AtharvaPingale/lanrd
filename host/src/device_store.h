#pragma once

// The paired phones (DECISIONS.md D-068): devices.bin holds the host id and, for every phone that
// was paired, its device id, its own 32-byte secret and the name it gave. The whole file is
// protected with DPAPI for the current Windows user. `lanrd-host pair` adds a phone; `run` reads
// the file (and notices when it changes).
//
//   plaintext = format (u8 = 1) ‖ host id (8) ‖ count (u8) ‖ count × ( device id (8) ‖ secret (32)
//               ‖ name length (u8) ‖ name (UTF-8) )

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "lanrd/crypto.h"
#include "lanrd/pairing_uri.h"

namespace lanrd::host {

inline constexpr std::size_t kMaxPairedDevices = 16;

struct PairedDevice {
    pairing::DeviceId id{};
    crypto::Secret32 secret{};
    std::string name;  // What the phone called itself; for the user's eyes only.

    PairedDevice() = default;
    PairedDevice(const PairedDevice&) = default;
    PairedDevice& operator=(const PairedDevice&) = default;
    ~PairedDevice();
};

struct DeviceFile {
    pairing::HostId hostId{};
    std::vector<PairedDevice> devices;
};

// A new random host id, and no devices. False only if the CSPRNG fails.
bool generateDeviceFile(DeviceFile& out);

// The plaintext layout above. Fails (false) if a name is over 255 bytes or there are more than
// kMaxPairedDevices devices.
bool encodeDeviceFile(const DeviceFile& file, std::vector<std::uint8_t>& out);
// Rejects a wrong format byte, a wrong size, trailing bytes, duplicate device ids and too many
// devices.
std::optional<DeviceFile> decodeDeviceFile(std::span<const std::uint8_t> plain,
                                           std::wstring& error);

// DPAPI (CryptProtectData, current user, no UI) over `plain`, with entropy tied to this file.
std::optional<std::vector<std::uint8_t>> protectBlob(std::span<const std::uint8_t> plain,
                                                     std::wstring& error);
std::optional<std::vector<std::uint8_t>> unprotectBlob(std::span<const std::uint8_t> blob,
                                                       std::wstring& error);

enum class DeviceLoadStatus {
    Ok,
    Missing,  // No devices.bin: nothing was ever paired.
    Invalid,  // Unreadable, too large, or DPAPI/format check failed (see error).
};

struct DeviceLoadResult {
    DeviceLoadStatus status = DeviceLoadStatus::Missing;
    std::optional<DeviceFile> file;
    std::wstring error;
};

DeviceLoadResult loadDeviceFile(const std::filesystem::path& file);

// Writes the protected file to a temporary file next to `file`, then replaces `file` with it, so
// a crash never leaves a half-written devices.bin. Creates the directory if needed.
bool saveDeviceFile(const std::filesystem::path& file, const DeviceFile& devices,
                    std::wstring& error);

}  // namespace lanrd::host
