#include "lanrd/pairing_uri.h"

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

namespace p = lanrd::pairing;
using Bytes = std::vector<std::uint8_t>;

std::string encode(const Bytes& b) {
    return p::base64UrlEncode(b);
}

p::PairingUri sample() {
    p::PairingUri u;
    u.hostIp = 0xC0A80105;  // 192.168.1.5
    u.port = 9002;
    u.hostId = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    for (std::size_t i = 0; i < u.token.size(); ++i) {
        u.token[i] = static_cast<std::uint8_t>(i);
    }
    return u;
}

const std::string kSampleUri =
    "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677&t="
    "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";

TEST(Base64Url, EncodesWithoutPaddingInTheUrlAlphabet) {
    EXPECT_EQ(encode({}), "");
    EXPECT_EQ(encode({'f'}), "Zg");
    EXPECT_EQ(encode({'f', 'o'}), "Zm8");
    EXPECT_EQ(encode({'f', 'o', 'o'}), "Zm9v");
    EXPECT_EQ(encode({'f', 'o', 'o', 'b', 'a', 'r'}), "Zm9vYmFy");
    EXPECT_EQ(encode({0xFB, 0xFF}), "-_8");
    EXPECT_EQ(encode(Bytes(32, 0xFF)), std::string(42, '_') + "8");
}

TEST(Base64Url, DecodesOnlyTheCanonicalForm) {
    for (const auto& [text, bytes] :
         std::vector<std::pair<std::string, Bytes>>{{"", {}},
                                                    {"Zg", {'f'}},
                                                    {"Zm8", {'f', 'o'}},
                                                    {"Zm9v", {'f', 'o', 'o'}},
                                                    {"-_8", {0xFB, 0xFF}}}) {
        const auto d = p::base64UrlDecode(text);
        ASSERT_TRUE(d) << text;
        EXPECT_EQ(*d, bytes) << text;
    }
    for (const char* bad : {"Zg==", "Zm8=", "Z", "Zh", "Zm9", "+/8", "Zm 9", "Zm9v\n"}) {
        EXPECT_FALSE(p::base64UrlDecode(bad)) << bad;
    }
}

TEST(Ipv4Text, FormatsAndParsesDottedQuads) {
    EXPECT_EQ(p::formatIpv4(0xC0A80105), "192.168.1.5");
    EXPECT_EQ(p::formatIpv4(0), "0.0.0.0");
    EXPECT_EQ(p::formatIpv4(0xFFFFFFFF), "255.255.255.255");
    EXPECT_EQ(p::parseIpv4("10.0.2.2"), 0x0A000202u);
    EXPECT_EQ(p::parseIpv4("0.0.0.0"), 0u);
    EXPECT_EQ(p::parseIpv4("255.255.255.255"), 0xFFFFFFFFu);
    for (const char* bad :
         {"", "1.2.3", "1.2.3.4.", "1.2.3.4.5", "01.2.3.4", "256.1.1.1", "1..2.3", " 1.2.3.4",
          "1.2.3.4 ", "-1.2.3.4", "1.2.3.0x4", "1000.1.1.1", "a.b.c.d", "::1"}) {
        EXPECT_FALSE(p::parseIpv4(bad)) << bad;
    }
}

TEST(PairingUri, MakesTheDocumentedForm) {
    EXPECT_EQ(p::makeUri(sample()), kSampleUri);
    EXPECT_EQ(p::hostIdHex(sample().hostId), "0011223344556677");
}

TEST(PairingUri, ParsesItsOwnOutputAndAnyParameterOrder) {
    const auto parsed = p::parseUri(kSampleUri);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(*parsed, sample());

    const auto reordered = p::parseUri(
        "lanrd://pair?t=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8&id=0011223344556677&p=9002&"
        "h=192.168.1.5");
    ASSERT_TRUE(reordered);
    EXPECT_EQ(*reordered, sample());

    auto edge = sample();
    edge.port = 65535;
    edge.hostIp = 0x0A000202;
    EXPECT_EQ(p::parseUri(p::makeUri(edge)), edge);
    edge.port = 1;
    EXPECT_EQ(p::parseUri(p::makeUri(edge)), edge);
}

TEST(PairingUri, RejectsAnythingElse) {
    const std::string k = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
    const std::string tail = "&id=0011223344556677&t=" + k;
    const std::vector<std::string> bad = {
        "",
        "lanrd://pair",
        "lanrd://pair?",
        "LANRD://pair?h=192.168.1.5&p=9002" + tail,
        "lanrd://Pair?h=192.168.1.5&p=9002" + tail,
        "lanrd:/pair?h=192.168.1.5&p=9002" + tail,
        "https://pair?h=192.168.1.5&p=9002" + tail,
        " lanrd://pair?h=192.168.1.5&p=9002" + tail,
        "lanrd://pair?p=9002" + tail,                                  // h missing
        "lanrd://pair?h=192.168.1.5" + tail,                           // p missing
        "lanrd://pair?h=192.168.1.5&p=9002&t=" + k,                    // id missing
        "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677",       // k missing
        "lanrd://pair?h=192.168.1.5&h=192.168.1.6&p=9002" + tail,      // duplicate
        "lanrd://pair?h=192.168.1.5&p=9002" + tail + "&x=1",           // unknown
        "lanrd://pair?h=192.168.1.5&p=9002" + tail + "&",              // empty parameter
        "lanrd://pair?h=192.168.1.5&p=9002&" + tail.substr(1) + "#x",  // fragment
        "lanrd://pair?h=&p=9002" + tail,
        "lanrd://pair?h=192.168.1&p=9002" + tail,
        "lanrd://pair?h=192.168.001.5&p=9002" + tail,
        "lanrd://pair?h=192.168.1.5&p=" + tail,
        "lanrd://pair?h=192.168.1.5&p=0" + tail,
        "lanrd://pair?h=192.168.1.5&p=65536" + tail,
        "lanrd://pair?h=192.168.1.5&p=09002" + tail,
        "lanrd://pair?h=192.168.1.5&p=+9002" + tail,
        "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677&t=" + k + "=",
        "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677&t=" + k.substr(1),
        "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677&t=" + k + "AA",
        "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677&t=" + k.substr(0, 42) + "9",
        "lanrd://pair?h=192.168.1.5&p=9002&id=0011223344556677&t=" + k.substr(0, 42) + "%38",
        "lanrd://pair?h=192.168.1.5&p=9002&id=00112233445566&t=" + k,
        "lanrd://pair?h=192.168.1.5&p=9002&id=001122334455667788&t=" + k,
        "lanrd://pair?h=192.168.1.5&p=9002&id=00112233445566AA&t=" + k,
        "lanrd://pair?h=192.168.1.5&p=9002&id=001122334455667g&t=" + k,
        "lanrd://pair?h=192.168.1.5&p=9002&id&t=" + k,
    };
    for (const std::string& uri : bad) {
        EXPECT_FALSE(p::parseUri(uri)) << uri;
    }
}

}  // namespace
