#include "pairing.h"

#include <winsock2.h>

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <iphlpapi.h>
#include <qrcodegen.hpp>

#include "lanrd/pairing_uri.h"

namespace {

using lanrd::host::LocalAddress;

const std::string kFull = "\xE2\x96\x88";
const std::string kUpper = "\xE2\x96\x80";
const std::string kLower = "\xE2\x96\x84";

// Splits a rendered line back into its glyphs.
std::vector<std::string> glyphs(const std::string& line) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < line.size();) {
        const std::size_t n = static_cast<unsigned char>(line[i]) < 0x80 ? 1 : 3;
        out.push_back(line.substr(i, n));
        i += n;
    }
    return out;
}

TEST(HalfBlocks, RendersTwoModuleRowsPerLineWithALightBorder) {
    // 3x3:  X . X
    //       . X .
    //       X X .
    const bool grid[3][3] = {{true, false, true}, {false, true, false}, {true, true, false}};
    const auto lines =
        lanrd::host::renderHalfBlocks(3, [&](int x, int y) { return grid[y][x]; }, 1);
    // 5x5 with the border: rows (0,1), (2,3), (4).
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_EQ(lines[0], " " + kLower + " " + kLower + " ");
    EXPECT_EQ(lines[1], " " + kLower + kFull + "  ");
    EXPECT_EQ(lines[2], "     ");
}

TEST(HalfBlocks, QrCodeLinesReproduceTheModules) {
    const std::string uri =
        "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677&t="
        "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
    const auto qr = qrcodegen::QrCode::encodeText(uri.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    const auto lines = lanrd::host::qrCodeLines(uri);
    const int total = qr.getSize() + 8;
    ASSERT_EQ(static_cast<int>(lines.size()), (total + 1) / 2);
    for (int row = 0; row < static_cast<int>(lines.size()); ++row) {
        const auto g = glyphs(lines[row]);
        ASSERT_EQ(static_cast<int>(g.size()), total) << row;
        for (int x = 0; x < total; ++x) {
            const auto dark = [&](int y) {
                const int mx = x - 4;
                const int my = y - 4;
                return mx >= 0 && my >= 0 && mx < qr.getSize() && my < qr.getSize() &&
                       qr.getModule(mx, my);
            };
            const bool top = dark(2 * row);
            const bool bottom = dark(2 * row + 1);
            const std::string want = top && bottom ? kFull : top ? kUpper : bottom ? kLower : " ";
            ASSERT_EQ(g[x], want) << "row " << row << " x " << x;
        }
    }
    EXPECT_LE(qr.getVersion(), 7);  // Small enough for an 80-column terminal.
}

LocalAddress addr(std::uint32_t ip, std::uint32_t ifIndex, std::uint32_t ifType,
                  const wchar_t* name) {
    return LocalAddress{ip, ifIndex, ifType, name};
}

const std::vector<LocalAddress> kAddresses = {
    addr(0x0A050002, 44, IF_TYPE_PROP_VIRTUAL, L"ExampleVPN"),  // 10.5.0.2
    addr(0xC0A80156, 28, IF_TYPE_IEEE80211, L"Wi-Fi"),        // 192.168.1.86
    addr(0xAC1F0001, 30, IF_TYPE_ETHERNET_CSMACD, L"vEthernet"),
};

TEST(ChooseHostIp, UsesTheDefaultRouteInterface) {
    std::string error;
    const auto c = lanrd::host::chooseHostIp(kAddresses, 28u, std::nullopt, error);
    ASSERT_TRUE(c) << error;
    EXPECT_EQ(c->ip, 0xC0A80156u);
    EXPECT_EQ(c->adapter, L"Wi-Fi");
    EXPECT_TRUE(c->warnings.empty());
}

TEST(ChooseHostIp, WarnsWhenTheDefaultRouteIsAVpn) {
    std::string error;
    const auto c = lanrd::host::chooseHostIp(kAddresses, 44u, std::nullopt, error);
    ASSERT_TRUE(c) << error;
    EXPECT_EQ(c->ip, 0x0A050002u);
    ASSERT_EQ(c->warnings.size(), 1u);
    EXPECT_NE(c->warnings[0].find("ExampleVPN"), std::string::npos);
    EXPECT_NE(c->warnings[0].find("192.168.1.86 (Wi-Fi)"), std::string::npos);
    EXPECT_NE(c->warnings[0].find("--ip"), std::string::npos);
}

TEST(ChooseHostIp, FallsBackToAPrivatePhysicalAddress) {
    std::string error;
    // No default route, or it is on an interface without IPv4.
    for (const auto defaultIf :
         {std::optional<std::uint32_t>{}, std::optional<std::uint32_t>{99}}) {
        const auto c = lanrd::host::chooseHostIp(kAddresses, defaultIf, std::nullopt, error);
        ASSERT_TRUE(c) << error;
        EXPECT_EQ(c->ip, 0xC0A80156u);
    }
    const std::vector<LocalAddress> none = {kAddresses[0]};
    EXPECT_FALSE(lanrd::host::chooseHostIp(none, std::nullopt, std::nullopt, error));
    EXPECT_NE(error.find("--ip"), std::string::npos);
    EXPECT_FALSE(lanrd::host::chooseHostIp({}, 1u, std::nullopt, error));
}

TEST(ChooseHostIp, WarnsAboutAPublicAddress) {
    const std::vector<LocalAddress> pub = {addr(0x08080808, 5, IF_TYPE_ETHERNET_CSMACD, L"Eth")};
    std::string error;
    const auto c = lanrd::host::chooseHostIp(pub, 5u, std::nullopt, error);
    ASSERT_TRUE(c);
    ASSERT_EQ(c->warnings.size(), 1u);
    EXPECT_NE(c->warnings[0].find("not a private"), std::string::npos);
}

TEST(ChooseHostIp, TakesTheRequestedAddress) {
    std::string error;
    auto c = lanrd::host::chooseHostIp(kAddresses, 44u, "192.168.1.86", error);
    ASSERT_TRUE(c);
    EXPECT_EQ(c->ip, 0xC0A80156u);
    EXPECT_EQ(c->adapter, L"Wi-Fi");
    EXPECT_TRUE(c->warnings.empty());

    c = lanrd::host::chooseHostIp(kAddresses, 28u, "127.0.0.1", error);  // E2E tests
    ASSERT_TRUE(c);
    EXPECT_EQ(c->ip, 0x7F000001u);
    EXPECT_TRUE(c->adapter.empty());
    EXPECT_TRUE(c->warnings.empty());

    c = lanrd::host::chooseHostIp(kAddresses, 28u, "10.0.2.2", error);  // the emulator
    ASSERT_TRUE(c);
    ASSERT_EQ(c->warnings.size(), 1u);
    EXPECT_NE(c->warnings[0].find("not an address of this PC"), std::string::npos);

    EXPECT_FALSE(lanrd::host::chooseHostIp(kAddresses, 28u, "192.168.1", error));
    EXPECT_NE(error.find("IPv4"), std::string::npos);
    EXPECT_FALSE(lanrd::host::chooseHostIp(kAddresses, 28u, "fe80::1", error));
}

TEST(LocalAddresses, ListsThisPcsInterfaces) {
    std::wstring error;
    const auto addresses = lanrd::host::localIpv4Addresses(error);
    EXPECT_TRUE(error.empty());
    for (const auto& a : addresses) {
        EXPECT_NE(a.ip >> 24, 127u);  // Loopback is skipped.
        EXPECT_NE(a.ifIndex, 0u);
    }
}

}  // namespace
