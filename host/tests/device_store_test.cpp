#include "device_store.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <dpapi.h>
#include <gtest/gtest.h>

#include "device_directory.h"
#include "utf.h"

namespace {

namespace fs = std::filesystem;
using lanrd::host::DeviceFile;
using lanrd::host::DeviceLoadStatus;
using lanrd::host::PairedDevice;
using Bytes = std::vector<std::uint8_t>;

PairedDevice device(std::uint8_t seed, const std::string& name) {
    PairedDevice d;
    for (std::size_t i = 0; i < d.id.size(); ++i) {
        d.id[i] = static_cast<std::uint8_t>(seed + i);
    }
    for (std::size_t i = 0; i < d.secret.size(); ++i) {
        d.secret[i] = static_cast<std::uint8_t>(seed * 3 + i);
    }
    d.name = name;
    return d;
}

DeviceFile fileWith(std::initializer_list<PairedDevice> devices) {
    DeviceFile f;
    f.hostId = {9, 8, 7, 6, 5, 4, 3, 2};
    f.devices.assign(devices.begin(), devices.end());
    return f;
}

bool same(const DeviceFile& a, const DeviceFile& b) {
    if (a.hostId != b.hostId || a.devices.size() != b.devices.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.devices.size(); ++i) {
        if (a.devices[i].id != b.devices[i].id || a.devices[i].secret != b.devices[i].secret ||
            a.devices[i].name != b.devices[i].name) {
            return false;
        }
    }
    return true;
}

// DPAPI directly, to make blobs the store didn't.
Bytes rawProtect(const Bytes& plain, const char* entropy) {
    DATA_BLOB in{static_cast<DWORD>(plain.size()), const_cast<BYTE*>(plain.data())};
    DATA_BLOB e{entropy ? static_cast<DWORD>(std::strlen(entropy)) : 0,
                reinterpret_cast<BYTE*>(const_cast<char*>(entropy))};
    DATA_BLOB out{};
    EXPECT_TRUE(::CryptProtectData(&in, nullptr, entropy ? &e : nullptr, nullptr, nullptr,
                                   CRYPTPROTECT_UI_FORBIDDEN, &out));
    Bytes b(out.pbData, out.pbData + out.cbData);
    ::LocalFree(out.pbData);
    return b;
}

class DeviceStoreTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("lanrd-devices-test-" + std::to_string(::GetCurrentProcessId()) + "-" +
                ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }

    fs::path dir_;
};

TEST_F(DeviceStoreTest, GeneratesDistinctHostIds) {
    DeviceFile a;
    DeviceFile b;
    ASSERT_TRUE(lanrd::host::generateDeviceFile(a));
    ASSERT_TRUE(lanrd::host::generateDeviceFile(b));
    EXPECT_NE(a.hostId, b.hostId);
    EXPECT_TRUE(a.devices.empty());
}

TEST_F(DeviceStoreTest, EncodesAndDecodesTheLayout) {
    const DeviceFile f = fileWith({device(1, "Test Phone"), device(40, "")});
    Bytes plain;
    ASSERT_TRUE(lanrd::host::encodeDeviceFile(f, plain));
    // format 1, host id, count 2, then (8 + 32 + 1 + name) per phone.
    EXPECT_EQ(plain.size(), 1u + 8 + 1 + (8 + 32 + 1 + 10) + (8 + 32 + 1 + 0));
    EXPECT_EQ(plain[0], 1);
    EXPECT_EQ(plain[9], 2);
    std::wstring error;
    const auto back = lanrd::host::decodeDeviceFile(plain, error);
    ASSERT_TRUE(back) << lanrd::toUtf8(error);
    EXPECT_TRUE(same(*back, f));
}

TEST_F(DeviceStoreTest, RejectsBadLayouts) {
    Bytes plain;
    ASSERT_TRUE(lanrd::host::encodeDeviceFile(fileWith({device(1, "a"), device(2, "b")}), plain));
    std::wstring error;
    for (const std::size_t cut : {0u, 5u, 10u, 30u, static_cast<unsigned>(plain.size() - 1)}) {
        EXPECT_FALSE(lanrd::host::decodeDeviceFile(std::span(plain).first(cut), error)) << cut;
    }
    Bytes extra = plain;
    extra.push_back(0);
    EXPECT_FALSE(lanrd::host::decodeDeviceFile(extra, error));
    Bytes format = plain;
    format[0] = 2;
    EXPECT_FALSE(lanrd::host::decodeDeviceFile(format, error));
    Bytes many = plain;
    many[9] = 17;
    EXPECT_FALSE(lanrd::host::decodeDeviceFile(many, error));

    // The same phone twice.
    Bytes twice;
    ASSERT_TRUE(lanrd::host::encodeDeviceFile(fileWith({device(1, "a"), device(1, "b")}), twice));
    EXPECT_FALSE(lanrd::host::decodeDeviceFile(twice, error));
    EXPECT_NE(error.find(L"twice"), std::wstring::npos);
}

TEST_F(DeviceStoreTest, RefusesTooManyPhonesOrALongName) {
    DeviceFile f = fileWith({});
    for (std::size_t i = 0; i < lanrd::host::kMaxPairedDevices + 1; ++i) {
        f.devices.push_back(device(static_cast<std::uint8_t>(i), "x"));
    }
    Bytes plain;
    EXPECT_FALSE(lanrd::host::encodeDeviceFile(f, plain));
    EXPECT_FALSE(
        lanrd::host::encodeDeviceFile(fileWith({device(1, std::string(256, 'n'))}), plain));
}

TEST_F(DeviceStoreTest, ProtectsAndUnprotectsWithDpapi) {
    const Bytes plain(50, 0x42);
    std::wstring error;
    const auto blob = lanrd::host::protectBlob(plain, error);
    ASSERT_TRUE(blob) << lanrd::toUtf8(error);
    EXPECT_EQ(std::search(blob->begin(), blob->end(), plain.begin(), plain.begin() + 16),
              blob->end());
    const auto back = lanrd::host::unprotectBlob(*blob, error);
    ASSERT_TRUE(back) << lanrd::toUtf8(error);
    EXPECT_EQ(*back, plain);

    Bytes tampered = *blob;
    tampered[tampered.size() / 2] ^= 0x01;
    EXPECT_FALSE(lanrd::host::unprotectBlob(tampered, error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(lanrd::host::unprotectBlob(Bytes{}, error));
}

TEST_F(DeviceStoreTest, RejectsBlobsWithOtherEntropy) {
    const Bytes plain(50, 0x42);
    std::wstring error;
    EXPECT_FALSE(lanrd::host::unprotectBlob(rawProtect(plain, nullptr), error));
    EXPECT_FALSE(lanrd::host::unprotectBlob(rawProtect(plain, "something-else"), error));
    EXPECT_FALSE(lanrd::host::unprotectBlob(rawProtect(plain, "lanrd-v1-secret.bin"), error));
    EXPECT_TRUE(lanrd::host::unprotectBlob(rawProtect(plain, "lanrd-v2-devices.bin"), error));
}

TEST_F(DeviceStoreTest, SavesLoadsAndReplacesTheFile) {
    const fs::path file = dir_ / "nested" / "devices.bin";
    auto r = lanrd::host::loadDeviceFile(file);
    EXPECT_EQ(r.status, DeviceLoadStatus::Missing);

    std::wstring error;
    ASSERT_TRUE(lanrd::host::saveDeviceFile(file, fileWith({device(1, "one")}), error))
        << lanrd::toUtf8(error);
    r = lanrd::host::loadDeviceFile(file);
    ASSERT_EQ(r.status, DeviceLoadStatus::Ok) << lanrd::toUtf8(r.error);
    EXPECT_TRUE(same(*r.file, fileWith({device(1, "one")})));

    ASSERT_TRUE(
        lanrd::host::saveDeviceFile(file, fileWith({device(1, "one"), device(2, "two")}), error));
    r = lanrd::host::loadDeviceFile(file);
    ASSERT_EQ(r.status, DeviceLoadStatus::Ok);
    EXPECT_EQ(r.file->devices.size(), 2u);

    // Only devices.bin is left: the temporary file was renamed over it.
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(file.parent_path())) {
        files.push_back(e.path().filename());
    }
    EXPECT_EQ(files, std::vector<fs::path>{"devices.bin"});
}

TEST_F(DeviceStoreTest, ReportsUnreadableFilesAsInvalid) {
    fs::create_directories(dir_);
    const fs::path file = dir_ / "devices.bin";
    {
        std::ofstream(file, std::ios::binary) << "not a DPAPI blob";
    }
    auto r = lanrd::host::loadDeviceFile(file);
    EXPECT_EQ(r.status, DeviceLoadStatus::Invalid);
    EXPECT_FALSE(r.file);
    EXPECT_NE(r.error.find(L"devices.bin"), std::wstring::npos);

    {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << std::string(70 * 1024, 'x');
    }
    r = lanrd::host::loadDeviceFile(file);
    EXPECT_EQ(r.status, DeviceLoadStatus::Invalid);
    EXPECT_NE(r.error.find(L"too large"), std::wstring::npos);

    fs::remove(file);
    fs::create_directories(file);  // A directory where the file should be.
    r = lanrd::host::loadDeviceFile(file);
    EXPECT_EQ(r.status, DeviceLoadStatus::Invalid);
}

TEST_F(DeviceStoreTest, TheFileDirectoryFindsPhonesAndNoticesNewOnes) {
    const fs::path file = dir_ / "devices.bin";
    std::wstring error;
    ASSERT_TRUE(lanrd::host::saveDeviceFile(file, fileWith({device(1, "one")}), error));
    lanrd::host::FileDeviceDirectory directory(file);
    ASSERT_TRUE(directory.reload(error)) << lanrd::toUtf8(error);
    EXPECT_EQ(directory.deviceCount(), 1u);
    EXPECT_EQ(directory.secretFor(device(1, "").id), device(1, "").secret);
    EXPECT_FALSE(directory.secretFor(device(2, "").id));

    // Another process pairs a second phone; the next lookup sees it.
    ASSERT_TRUE(
        lanrd::host::saveDeviceFile(file, fileWith({device(1, "one"), device(2, "two")}), error));
    std::error_code ec;
    fs::last_write_time(file, fs::last_write_time(file, ec) + std::chrono::seconds(2), ec);
    EXPECT_EQ(directory.secretFor(device(2, "").id), device(2, "").secret);
    EXPECT_EQ(directory.deviceCount(), 2u);
}

TEST_F(DeviceStoreTest, ASingleDeviceDirectoryKnowsOnlyThatPhone) {
    lanrd::host::SingleDeviceDirectory d(device(1, "").id, device(1, "").secret);
    EXPECT_EQ(d.secretFor(device(1, "").id), device(1, "").secret);
    EXPECT_FALSE(d.secretFor(device(2, "").id));
}

}  // namespace
