#include "device_store.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>

#include <dpapi.h>

#include "win_util.h"

namespace lanrd::host {
namespace {

// Extra entropy ties the blob to this purpose: another program running as the same user can't
// decrypt it with a plain CryptUnprotectData call.
constexpr char kEntropy[] = "lanrd-v2-devices.bin";
constexpr std::uintmax_t kMaxFileBytes = 64 * 1024;
constexpr std::uint8_t kFormat = 1;

DATA_BLOB entropyBlob() {
    return DATA_BLOB{static_cast<DWORD>(sizeof(kEntropy) - 1),
                     reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy))};
}

struct LocalFreeDeleter {
    void operator()(BYTE* p) const noexcept { ::LocalFree(p); }
};

}  // namespace

PairedDevice::~PairedDevice() {
    ::SecureZeroMemory(secret.data(), secret.size());
}

bool generateDeviceFile(DeviceFile& out) {
    out.devices.clear();
    return crypto::randomBytes(out.hostId);
}

bool encodeDeviceFile(const DeviceFile& file, std::vector<std::uint8_t>& out) {
    out.clear();
    if (file.devices.size() > kMaxPairedDevices) {
        return false;
    }
    out.push_back(kFormat);
    out.insert(out.end(), file.hostId.begin(), file.hostId.end());
    out.push_back(static_cast<std::uint8_t>(file.devices.size()));
    for (const PairedDevice& d : file.devices) {
        if (d.name.size() > kMaxShortString) {
            ::SecureZeroMemory(out.data(), out.size());
            out.clear();
            return false;
        }
        out.insert(out.end(), d.id.begin(), d.id.end());
        out.insert(out.end(), d.secret.begin(), d.secret.end());
        out.push_back(static_cast<std::uint8_t>(d.name.size()));
        out.insert(out.end(), d.name.begin(), d.name.end());
    }
    return true;
}

std::optional<DeviceFile> decodeDeviceFile(std::span<const std::uint8_t> plain,
                                           std::wstring& error) {
    constexpr std::size_t kHeader = 1 + kHostIdSize + 1;
    if (plain.size() < kHeader) {
        error = L"the device list is too short";
        return std::nullopt;
    }
    if (plain[0] != kFormat) {
        error = L"the device list has format " + std::to_wstring(plain[0]) + L", expected " +
                std::to_wstring(kFormat);
        return std::nullopt;
    }
    DeviceFile file;
    std::copy_n(plain.begin() + 1, kHostIdSize, file.hostId.begin());
    const std::size_t count = plain[1 + kHostIdSize];
    if (count > kMaxPairedDevices) {
        error = L"the device list names " + std::to_wstring(count) + L" phones";
        return std::nullopt;
    }
    std::size_t pos = kHeader;
    std::set<pairing::DeviceId> seen;
    for (std::size_t i = 0; i < count; ++i) {
        constexpr std::size_t kFixed = kDeviceIdSize + kSecretSize + 1;
        if (plain.size() - pos < kFixed) {
            error = L"the device list ends inside an entry";
            return std::nullopt;
        }
        PairedDevice d;
        std::copy_n(plain.begin() + static_cast<std::ptrdiff_t>(pos), kDeviceIdSize, d.id.begin());
        std::copy_n(plain.begin() + static_cast<std::ptrdiff_t>(pos + kDeviceIdSize), kSecretSize,
                    d.secret.begin());
        const std::size_t nameLen = plain[pos + kDeviceIdSize + kSecretSize];
        pos += kFixed;
        if (plain.size() - pos < nameLen) {
            error = L"the device list ends inside a name";
            return std::nullopt;
        }
        d.name.assign(reinterpret_cast<const char*>(plain.data() + pos), nameLen);
        pos += nameLen;
        if (!seen.insert(d.id).second) {
            error = L"the device list names the same phone twice";
            return std::nullopt;
        }
        file.devices.push_back(std::move(d));
    }
    if (pos != plain.size()) {
        error = L"the device list has extra bytes at the end";
        return std::nullopt;
    }
    return file;
}

std::optional<std::vector<std::uint8_t>> protectBlob(std::span<const std::uint8_t> plain,
                                                     std::wstring& error) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), const_cast<BYTE*>(plain.data())};
    DATA_BLOB entropy = entropyBlob();
    DATA_BLOB out{};
    if (!::CryptProtectData(&in, L"lanrd paired phones", &entropy, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        error = win::lastErrorMessage(L"CryptProtectData");
        return std::nullopt;
    }
    const std::unique_ptr<BYTE, LocalFreeDeleter> owner(out.pbData);
    return std::vector<std::uint8_t>(out.pbData, out.pbData + out.cbData);
}

std::optional<std::vector<std::uint8_t>> unprotectBlob(std::span<const std::uint8_t> blob,
                                                       std::wstring& error) {
    DATA_BLOB in{static_cast<DWORD>(blob.size()), const_cast<BYTE*>(blob.data())};
    DATA_BLOB entropy = entropyBlob();
    DATA_BLOB out{};
    if (!::CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                              &out)) {
        error = win::lastErrorMessage(L"CryptUnprotectData");
        return std::nullopt;
    }
    const std::unique_ptr<BYTE, LocalFreeDeleter> owner(out.pbData);
    std::vector<std::uint8_t> plain(out.pbData, out.pbData + out.cbData);
    ::SecureZeroMemory(out.pbData, out.cbData);
    return plain;
}

DeviceLoadResult loadDeviceFile(const std::filesystem::path& file) {
    DeviceLoadResult r;
    std::error_code ec;
    const bool exists = std::filesystem::exists(file, ec);
    if (!exists && !ec) {
        r.status = DeviceLoadStatus::Missing;
        return r;
    }
    r.status = DeviceLoadStatus::Invalid;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec) {
        r.error = L"cannot read " + file.wstring();
        return r;
    }
    if (size > kMaxFileBytes) {
        r.error = file.wstring() + L" is too large to be a device list";
        return r;
    }
    std::ifstream in(file, std::ios::binary);
    std::vector<std::uint8_t> blob(static_cast<std::size_t>(size));
    if (!in.read(reinterpret_cast<char*>(blob.data()), static_cast<std::streamsize>(blob.size()))) {
        r.error = L"cannot read " + file.wstring();
        return r;
    }
    std::wstring error;
    auto plain = unprotectBlob(blob, error);
    if (plain) {
        r.file = decodeDeviceFile(*plain, error);
        ::SecureZeroMemory(plain->data(), plain->size());
    }
    if (!r.file) {
        r.error = file.wstring() + L": " + error;
        return r;
    }
    r.status = DeviceLoadStatus::Ok;
    return r;
}

bool saveDeviceFile(const std::filesystem::path& file, const DeviceFile& devices,
                    std::wstring& error) {
    std::vector<std::uint8_t> plain;
    if (!encodeDeviceFile(devices, plain)) {
        error = L"the device list is too big to save";
        return false;
    }
    const auto blob = protectBlob(plain, error);
    ::SecureZeroMemory(plain.data(), plain.size());
    if (!blob) {
        return false;
    }
    std::error_code ec;
    if (file.has_parent_path()) {
        std::filesystem::create_directories(file.parent_path(), ec);
    }
    std::filesystem::path temp = file;
    temp += L".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(blob->data()),
                  static_cast<std::streamsize>(blob->size()));
        out.flush();
        if (!out) {
            error = L"cannot write " + temp.wstring();
            out.close();
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    if (!::MoveFileExW(temp.c_str(), file.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = win::lastErrorMessage(L"MoveFileExW(" + file.wstring() + L")");
        std::filesystem::remove(temp, ec);
        return false;
    }
    return true;
}

}  // namespace lanrd::host
