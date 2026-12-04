#pragma once

// Which phones the host accepts (D-068): the handshake looks up the secret of the device id in
// HELLO. FileDeviceDirectory reads devices.bin and reloads it when it changes (so a phone paired
// while `run` is stopped is known at the next start, and one paired later by another process is
// known at its next connection). SingleDeviceDirectory is one fixed phone, for tests.

#include <filesystem>
#include <mutex>
#include <optional>
#include <vector>

#include "device_store.h"

namespace lanrd::host {

class DeviceDirectory {
public:
    virtual ~DeviceDirectory() = default;
    // The secret of a paired phone, or nullopt if there is no such phone. Thread-safe.
    virtual std::optional<crypto::Secret32> secretFor(const pairing::DeviceId& id) = 0;
};

class SingleDeviceDirectory final : public DeviceDirectory {
public:
    SingleDeviceDirectory(const pairing::DeviceId& id, const crypto::Secret32& secret)
        : id_(id), secret_(secret) {}
    ~SingleDeviceDirectory() override;
    std::optional<crypto::Secret32> secretFor(const pairing::DeviceId& id) override;

private:
    pairing::DeviceId id_;
    crypto::Secret32 secret_;
};

class FileDeviceDirectory final : public DeviceDirectory {
public:
    explicit FileDeviceDirectory(std::filesystem::path file) : file_(std::move(file)) {}
    std::optional<crypto::Secret32> secretFor(const pairing::DeviceId& id) override;

    // Reads the file now. False (with `error`) if it is missing or unreadable; the devices
    // loaded earlier stay in use.
    bool reload(std::wstring& error);
    std::size_t deviceCount();

private:
    bool reloadIfChanged();

    const std::filesystem::path file_;
    std::mutex mutex_;
    DeviceFile loaded_;
    std::filesystem::file_time_type loadedTime_{};
    bool haveTime_ = false;
};

}  // namespace lanrd::host
