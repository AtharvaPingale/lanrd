#include "device_directory.h"

#include <windows.h>

#include <spdlog/spdlog.h>

#include "utf.h"

namespace lanrd::host {

SingleDeviceDirectory::~SingleDeviceDirectory() {
    ::SecureZeroMemory(secret_.data(), secret_.size());
}

std::optional<crypto::Secret32> SingleDeviceDirectory::secretFor(const pairing::DeviceId& id) {
    if (id != id_) {
        return std::nullopt;
    }
    return secret_;
}

bool FileDeviceDirectory::reload(std::wstring& error) {
    std::lock_guard lock(mutex_);
    const DeviceLoadResult r = loadDeviceFile(file_);
    if (r.status != DeviceLoadStatus::Ok) {
        error =
            r.status == DeviceLoadStatus::Missing ? file_.wstring() + L" doesn't exist" : r.error;
        return false;
    }
    loaded_ = *r.file;
    std::error_code ec;
    loadedTime_ = std::filesystem::last_write_time(file_, ec);
    haveTime_ = !ec;
    return true;
}

// Called with the lock held.
bool FileDeviceDirectory::reloadIfChanged() {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(file_, ec);
    if (ec || (haveTime_ && time == loadedTime_)) {
        return false;
    }
    const DeviceLoadResult r = loadDeviceFile(file_);
    if (r.status != DeviceLoadStatus::Ok) {
        spdlog::warn("devices: cannot reload the paired phones ({}); keeping the earlier list",
                     lanrd::toUtf8(r.error));
        loadedTime_ = time;  // Don't retry (and log) on every connection.
        haveTime_ = true;
        return false;
    }
    loaded_ = *r.file;
    loadedTime_ = time;
    haveTime_ = true;
    spdlog::info("devices: reloaded, {} paired phone(s)", loaded_.devices.size());
    return true;
}

std::optional<crypto::Secret32> FileDeviceDirectory::secretFor(const pairing::DeviceId& id) {
    std::lock_guard lock(mutex_);
    reloadIfChanged();
    for (const PairedDevice& d : loaded_.devices) {
        if (d.id == id) {
            return d.secret;
        }
    }
    return std::nullopt;
}

std::size_t FileDeviceDirectory::deviceCount() {
    std::lock_guard lock(mutex_);
    return loaded_.devices.size();
}

}  // namespace lanrd::host
