#include "lanrd/crypto.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "lanrd/wire.h"

namespace {

using namespace lanrd::crypto;
using Bytes = std::vector<std::uint8_t>;

Bytes hex(std::string_view s) {
    Bytes out;
    auto nibble = [](char c) -> std::uint8_t {
        if (c >= '0' && c <= '9')
            return static_cast<std::uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f')
            return static_cast<std::uint8_t>(c - 'a' + 10);
        return static_cast<std::uint8_t>(c - 'A' + 10);
    };
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
        out.push_back(static_cast<std::uint8_t>(nibble(s[i]) << 4 | nibble(s[i + 1])));
    }
    return out;
}

ByteSpan text(std::string_view s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

template <std::size_t N>
std::array<std::uint8_t, N> arr(const Bytes& b) {
    std::array<std::uint8_t, N> out{};
    std::copy_n(b.begin(), N, out.begin());
    return out;
}

TEST(Crypto, Sha256KnownAnswer) {
    const auto d = sha256({text("abc")});
    ASSERT_TRUE(d);
    EXPECT_EQ(Bytes(d->begin(), d->end()),
              hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    // Concatenation of parts equals hashing the whole.
    EXPECT_EQ(sha256({text("a"), text(""), text("bc")}), d);
}

TEST(Crypto, HmacSha256Rfc4231Case1) {
    const Bytes key(20, 0x0b);
    const auto mac = hmacSha256(key, {text("Hi "), text("There")});
    ASSERT_TRUE(mac);
    EXPECT_EQ(Bytes(mac->begin(), mac->end()),
              hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
}

TEST(Crypto, HkdfRfc5869Case1) {
    const Bytes ikm(22, 0x0b);
    const Bytes salt = hex("000102030405060708090a0b0c");
    const Bytes info = hex("f0f1f2f3f4f5f6f7f8f9");
    Bytes okm(42);
    ASSERT_TRUE(hkdfSha256(ikm, salt, info, okm));
    EXPECT_EQ(okm, hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b"
                       "887185865"));
}

TEST(Crypto, RandomBytesAndConstantTimeEqual) {
    std::array<std::uint8_t, 32> a{};
    std::array<std::uint8_t, 32> b{};
    ASSERT_TRUE(randomBytes(a));
    ASSERT_TRUE(randomBytes(b));
    EXPECT_NE(a, b);  // 2^-256 chance of a false failure
    EXPECT_TRUE(constantTimeEqual(a, a));
    EXPECT_FALSE(constantTimeEqual(a, b));
    EXPECT_FALSE(constantTimeEqual(std::span(a).first(31), a));
    EXPECT_TRUE(constantTimeEqual({}, {}));
}

TEST(Crypto, NonceLayout) {
    const AeadNonce n = makeNonce(lanrd::Channel::Video, 0x0102030405060708ULL);
    EXPECT_EQ(Bytes(n.begin(), n.end()), hex("030000000807060504030201"));
}

// AES-128-GCM test case 4 from McGrew and Viega, "The Galois/Counter Mode of Operation (GCM)".
// Its IV cafebabe facedbad decaf888 is expressed as channel_id 0xbebafeca and a counter.
TEST(Crypto, AesGcmKnownAnswerWithAad) {
    const Key16 key = arr<16>(hex("feffe9928665731c6d6a8f9467308308"));
    const auto channel = static_cast<lanrd::Channel>(0xbebafecau);
    const std::uint64_t counter = 0x88f8cadeaddbcefaULL;
    const AeadNonce nonce = makeNonce(channel, counter);
    ASSERT_EQ(Bytes(nonce.begin(), nonce.end()), hex("cafebabefacedbaddecaf888"));

    const Bytes plaintext =
        hex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
            "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39");
    const Bytes aad = hex("feedfacedeadbeeffeedfacedeadbeefabaddad2");
    const Bytes expected =
        hex("42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
            "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091"
            "5bc94fbc3221a5db94fae95ae7121a47");

    auto aead = AeadChannel::create(key, channel);
    ASSERT_TRUE(aead);
    Bytes sealed(plaintext.size() + lanrd::kGcmTag);
    ASSERT_TRUE(aead->seal(counter, aad, plaintext, sealed));
    EXPECT_EQ(sealed, expected);

    Bytes opened(plaintext.size());
    ASSERT_TRUE(aead->open(counter, aad, sealed, opened));
    EXPECT_EQ(opened, plaintext);
}

TEST(Crypto, AesGcmDetectsTampering) {
    Key16 key{};
    ASSERT_TRUE(randomBytes(key));
    auto aead = AeadChannel::create(key, lanrd::Channel::CtrlC2H);
    ASSERT_TRUE(aead);
    const Bytes plaintext = {0x13, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    const Bytes aad = {0x0D, 0, 0, 0};
    Bytes sealed(plaintext.size() + 16);
    ASSERT_TRUE(aead->seal(7, aad, plaintext, sealed));
    Bytes out(plaintext.size());

    ASSERT_TRUE(aead->open(7, aad, sealed, out));
    EXPECT_EQ(out, plaintext);

    for (std::size_t i = 0; i < sealed.size(); ++i) {  // Every ciphertext and tag byte.
        Bytes bad = sealed;
        bad[i] ^= 0x01;
        EXPECT_FALSE(aead->open(7, aad, bad, out)) << "byte " << i;
    }
    Bytes badAad = aad;
    badAad[0] ^= 0x80;
    EXPECT_FALSE(aead->open(7, badAad, sealed, out));
    EXPECT_FALSE(aead->open(8, aad, sealed, out));  // Wrong counter means a wrong nonce.

    auto otherChannel = AeadChannel::create(key, lanrd::Channel::CtrlH2C);
    ASSERT_TRUE(otherChannel);
    EXPECT_FALSE(otherChannel->open(7, aad, sealed, out));  // Same key, other channel_id.

    // Still works after the failures (the context is reusable).
    ASSERT_TRUE(aead->open(7, aad, sealed, out));
    EXPECT_EQ(out, plaintext);
}

TEST(Crypto, AesGcmSizesAndInPlace) {
    Key16 key{};
    key.fill(0x42);
    auto aead = AeadChannel::create(key, lanrd::Channel::Video);
    ASSERT_TRUE(aead);

    Bytes buf = {1, 2, 3, 4, 5};
    buf.resize(buf.size() + 16);
    // In place: plaintext and output share memory.
    ASSERT_TRUE(aead->seal(0, {}, std::span(buf).first(5), buf));
    Bytes out(5);
    ASSERT_TRUE(aead->open(0, {}, buf, out));
    EXPECT_EQ(out, (Bytes{1, 2, 3, 4, 5}));

    Bytes wrongSize(5 + 15);
    EXPECT_FALSE(aead->seal(0, {}, std::span(buf).first(5), wrongSize));
    EXPECT_FALSE(aead->open(0, {}, Bytes(15), out));  // shorter than a tag
}

// Fixed handshake inputs, also used by tools/gen_vectors (P1.3).
lanrd::wire::Hello sampleHello() {
    lanrd::wire::Hello h;
    h.version = 1;
    for (std::size_t i = 0; i < h.nc.size(); ++i)
        h.nc[i] = static_cast<std::uint8_t>(0xC0 + i);
    h.videoPort = 9000;
    h.clientScreenW = 3120;
    h.clientScreenH = 1440;
    h.deviceName = "Example Phone 01";
    return h;
}

Secret32 sampleSecret() {
    Secret32 s{};
    for (std::size_t i = 0; i < s.size(); ++i)
        s[i] = static_cast<std::uint8_t>(i);
    return s;
}

Nonce16 sampleNh() {
    Nonce16 n{};
    for (std::size_t i = 0; i < n.size(); ++i)
        n[i] = static_cast<std::uint8_t>(0xA0 + i);
    return n;
}

Digest32 transcriptFor(const lanrd::wire::Hello& hello) {
    Bytes body;
    EXPECT_TRUE(lanrd::wire::encodeControl(hello, body));
    const auto core = helloAckCore(1, sampleNh());
    const auto t = transcriptHash(body, core);
    EXPECT_TRUE(t);
    return t.value_or(Digest32{});
}

TEST(Crypto, HelloAckCoreLayout) {
    const auto core = helloAckCore(1, sampleNh());
    EXPECT_EQ(Bytes(core.begin(), core.end()), hex("020100a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"));
}

TEST(Crypto, ProofsAndKeysAreDistinctAndDeterministic) {
    const Digest32 t = transcriptFor(sampleHello());
    const auto host = hostProof(sampleSecret(), t);
    const auto client = clientProof(sampleSecret(), t);
    ASSERT_TRUE(host && client);
    EXPECT_NE(*host, *client);
    EXPECT_EQ(hostProof(sampleSecret(), t), host);

    const auto keys = deriveSessionKeys(sampleSecret(), t);
    ASSERT_TRUE(keys);
    const std::set<Key16> distinct = {keys->ctrlC2H, keys->ctrlH2C, keys->video, keys->input,
                                      keys->nack};
    EXPECT_EQ(distinct.size(), 5u);
    EXPECT_EQ(keys->forChannel(lanrd::Channel::Nack), keys->nack);

    // Each key is HKDF(S, T, its label) as PLAN.md 5.2 defines it.
    Key16 video{};
    ASSERT_TRUE(hkdfSha256(sampleSecret(), t, text("lanrd-v1-video-h2c"), video));
    EXPECT_EQ(video, keys->video);
}

TEST(Crypto, ChangingAnyHelloFieldChangesTheTranscriptProofsAndKeys) {
    const auto base = sampleHello();
    const Digest32 baseT = transcriptFor(base);
    const auto baseProof = clientProof(sampleSecret(), baseT);
    const auto baseKeys = deriveSessionKeys(sampleSecret(), baseT);
    ASSERT_TRUE(baseProof && baseKeys);

    std::vector<lanrd::wire::Hello> variants(6, base);
    variants[0].version = 2;
    variants[1].nc[15] ^= 1;
    variants[2].videoPort = 9001;
    variants[3].clientScreenW = 1080;
    variants[4].clientScreenH = 2400;
    variants[5].deviceName = "Example Phone 02";
    for (std::size_t i = 0; i < variants.size(); ++i) {
        const Digest32 t = transcriptFor(variants[i]);
        EXPECT_NE(t, baseT) << "variant " << i;
        EXPECT_NE(clientProof(sampleSecret(), t), baseProof) << "variant " << i;
        EXPECT_NE(deriveSessionKeys(sampleSecret(), t)->ctrlC2H, baseKeys->ctrlC2H)
            << "variant " << i;
    }

    // A different Nh (HELLO_ACK_core) or secret also changes the proof.
    Bytes body;
    ASSERT_TRUE(lanrd::wire::encodeControl(base, body));
    Nonce16 otherNh = sampleNh();
    otherNh[0] ^= 1;
    const auto otherT = transcriptHash(body, helloAckCore(1, otherNh));
    EXPECT_NE(otherT, baseT);
    Secret32 otherSecret = sampleSecret();
    otherSecret[31] ^= 1;
    EXPECT_NE(clientProof(otherSecret, baseT), baseProof);
}

// --- Pairing (D-068) ---

Secret32 filled(std::uint8_t b) {
    Secret32 s;
    s.fill(b);
    return s;
}

TEST(PairingCrypto, BothSidesAgreeOnTheSharedSecret) {
    auto a = EphemeralKey::generate();
    auto b = EphemeralKey::generate();
    ASSERT_TRUE(a && b);
    EXPECT_EQ(a->publicKey()[0], 0x04);  // Uncompressed point.
    EXPECT_NE(a->publicKey(), b->publicKey());
    const auto ab = a->agree(b->publicKey());
    const auto ba = b->agree(a->publicKey());
    ASSERT_TRUE(ab && ba);
    EXPECT_EQ(*ab, *ba);
    auto c = EphemeralKey::generate();
    EXPECT_NE(*a->agree(c->publicKey()), *ab);
}

TEST(PairingCrypto, FixedPrivateKeysGiveTheWellKnownPublicKeys) {
    // NIST P-256: the private scalar 1 is the generator point.
    Secret32 one{};
    one[31] = 1;
    const auto k = EphemeralKey::fromPrivateKey(one);
    ASSERT_TRUE(k);
    const Bytes gx = hex("6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296");
    const Bytes gy = hex("4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
    Bytes expected = {0x04};
    expected.insert(expected.end(), gx.begin(), gx.end());
    expected.insert(expected.end(), gy.begin(), gy.end());
    EXPECT_EQ(Bytes(k->publicKey().begin(), k->publicKey().end()), expected);
}

TEST(PairingCrypto, APointNotOnTheCurveIsRefused) {
    auto a = EphemeralKey::generate();
    PairPublicKey bogus{};
    bogus.fill(0x11);
    bogus[0] = 0x04;
    EXPECT_FALSE(a->agree(bogus));
    PairPublicKey wrongPrefix = a->publicKey();
    wrongPrefix[0] = 0x02;
    EXPECT_FALSE(a->agree(wrongPrefix));
    PairPublicKey zero{};
    EXPECT_FALSE(a->agree(zero));
    PairPublicKey offCurve = a->publicKey();
    offCurve[64] ^= 1;  // One bit off the real point.
    EXPECT_FALSE(a->agree(offCurve));
}

TEST(PairingCrypto, TheCommitmentCoversTheKeyAndTheNonce) {
    auto a = EphemeralKey::generate();
    auto b = EphemeralKey::generate();
    Nonce16 nc = sampleNh();
    const auto commit = pairCommit(a->publicKey(), nc);
    ASSERT_TRUE(commit);
    EXPECT_EQ(pairCommit(a->publicKey(), nc), commit);
    EXPECT_NE(pairCommit(b->publicKey(), nc), commit);
    nc[0] ^= 1;
    EXPECT_NE(pairCommit(a->publicKey(), nc), commit);
}

TEST(PairingCrypto, ProofsDependOnTheTokenAndEverythingTheyCover) {
    auto client = EphemeralKey::generate();
    auto host = EphemeralKey::generate();
    const auto commit = *pairCommit(client->publicKey(), sampleNh());
    const Bytes name = {'p', 'h', 'o', 'n', 'e'};
    const auto req = pairRequestProof(filled(1), 2, commit, name);
    ASSERT_TRUE(req);
    EXPECT_EQ(pairRequestProof(filled(1), 2, commit, name), req);
    EXPECT_NE(pairRequestProof(filled(2), 2, commit, name), req);        // another token
    EXPECT_NE(pairRequestProof(filled(1), 3, commit, name), req);        // another version
    EXPECT_NE(pairRequestProof(filled(1), 2, commit, Bytes{'x'}), req);  // another name
    Digest32 other = commit;
    other[0] ^= 1;
    EXPECT_NE(pairRequestProof(filled(1), 2, other, name), req);  // another commitment

    const auto hostProof = pairHostProof(filled(1), commit, host->publicKey());
    EXPECT_NE(pairHostProof(filled(2), commit, host->publicKey()), hostProof);
    EXPECT_NE(pairHostProof(filled(1), commit, client->publicKey()), hostProof);
    // The two proofs can't be swapped for each other: they have different labels.
    EXPECT_NE(Bytes(hostProof->begin(), hostProof->end()), Bytes(req->begin(), req->end()));
}

TEST(PairingCrypto, TheCodeIsSixDigitsAndChangesWithTheTranscript) {
    auto client = EphemeralKey::generate();
    auto host = EphemeralKey::generate();
    const Nonce16 nc = sampleNh();
    const auto commit = *pairCommit(client->publicKey(), nc);
    const auto t = pairTranscript(commit, host->publicKey(), client->publicKey(), nc);
    ASSERT_TRUE(t);
    const auto code = pairCode(*t);
    ASSERT_TRUE(code);
    EXPECT_EQ(code->size(), 6u);
    EXPECT_TRUE(
        std::all_of(code->begin(), code->end(), [](char c) { return c >= '0' && c <= '9'; }));
    EXPECT_EQ(pairCode(*t), code);

    // A different host key (a man in the middle) gives a different transcript, hence another
    // code: the user sees the two screens differ. (A one in a million chance of a collision.)
    auto mitm = EphemeralKey::generate();
    const auto t2 = pairTranscript(commit, mitm->publicKey(), client->publicKey(), nc);
    EXPECT_NE(*t2, *t);
    EXPECT_NE(pairCode(*t2), code);

    // Codes are spread over the whole range: leading zeros are kept (six characters).
    std::set<std::string> seen;
    for (int i = 0; i < 200; ++i) {
        Digest32 d{};
        d[0] = static_cast<std::uint8_t>(i);
        d[1] = static_cast<std::uint8_t>(i >> 8);
        const auto c = pairCode(d);
        ASSERT_TRUE(c);
        EXPECT_EQ(c->size(), 6u);
        seen.insert(*c);
    }
    EXPECT_GT(seen.size(), 190u);
}

TEST(PairingCrypto, TheDeviceSecretIsSealedUnderTheAgreedKey) {
    auto client = EphemeralKey::generate();
    auto host = EphemeralKey::generate();
    const Nonce16 nc = sampleNh();
    const auto commit = *pairCommit(client->publicKey(), nc);
    const auto t = *pairTranscript(commit, host->publicKey(), client->publicKey(), nc);
    const auto hostKey = pairKey(*host->agree(client->publicKey()), t);
    const auto clientKey = pairKey(*client->agree(host->publicKey()), t);
    ASSERT_TRUE(hostKey && clientKey);
    EXPECT_EQ(*hostKey, *clientKey);

    const Bytes aad = {1, 2, 3, 4, 5, 6, 7, 8, 0x2A, 0x23};
    const Secret32 secret = filled(0x77);
    const auto sealed = sealPairSecret(*hostKey, aad, secret);
    ASSERT_TRUE(sealed);
    EXPECT_EQ(std::search(sealed->begin(), sealed->end(), secret.begin(), secret.begin() + 8),
              sealed->end());  // Not in the clear.
    EXPECT_EQ(openPairSecret(*clientKey, aad, *sealed), secret);

    // Wrong key, another AAD (device id or port swapped) or a flipped bit: nothing comes out.
    Key16 otherKey = *clientKey;
    otherKey[0] ^= 1;
    EXPECT_FALSE(openPairSecret(otherKey, aad, *sealed));
    Bytes otherAad = aad;
    otherAad[9] ^= 1;
    EXPECT_FALSE(openPairSecret(*clientKey, otherAad, *sealed));
    SealedSecret tampered = *sealed;
    tampered[5] ^= 1;
    EXPECT_FALSE(openPairSecret(*clientKey, aad, tampered));
    SealedSecret tampered2 = *sealed;
    tampered2.back() ^= 1;
    EXPECT_FALSE(openPairSecret(*clientKey, aad, tampered2));
}

}  // namespace
