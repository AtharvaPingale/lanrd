#include "lanrd/crypto.h"

#include <climits>
#include <cstring>
#include <string_view>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#include "lanrd/bytes.h"

namespace lanrd::crypto {
namespace {

// Algorithms are fetched once (explicit fetching avoids a provider lookup on every call).
const EVP_MD* sha256Md() {
    static EVP_MD* md = EVP_MD_fetch(nullptr, "SHA256", nullptr);
    return md;
}

const EVP_CIPHER* aes128Gcm() {
    static EVP_CIPHER* cipher = EVP_CIPHER_fetch(nullptr, "AES-128-GCM", nullptr);
    return cipher;
}

EVP_MAC* hmacMac() {
    static EVP_MAC* mac = EVP_MAC_fetch(nullptr, "HMAC", nullptr);
    return mac;
}

EVP_KDF* hkdfKdf() {
    static EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    return kdf;
}

ByteSpan asBytes(std::string_view s) {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

bool fitsInt(std::size_t n) {
    return n <= static_cast<std::size_t>(INT_MAX);
}

std::optional<Digest32> proof(const Secret32& s, std::string_view label, const Digest32& t) {
    return hmacSha256(s, {asBytes(label), t});
}

}  // namespace

std::optional<Digest32> sha256(std::initializer_list<ByteSpan> parts) {
    const EVP_MD* md = sha256Md();
    if (md == nullptr) {
        return std::nullopt;
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex2(ctx.get(), md, nullptr) != 1) {
        return std::nullopt;
    }
    for (ByteSpan part : parts) {
        if (!part.empty() && EVP_DigestUpdate(ctx.get(), part.data(), part.size()) != 1) {
            return std::nullopt;
        }
    }
    Digest32 out{};
    unsigned int len = 0;
    if (EVP_DigestFinal_ex(ctx.get(), out.data(), &len) != 1 || len != out.size()) {
        return std::nullopt;
    }
    return out;
}

std::optional<Digest32> hmacSha256(ByteSpan key, std::initializer_list<ByteSpan> parts) {
    EVP_MAC* mac = hmacMac();
    if (mac == nullptr) {
        return std::nullopt;
    }
    std::unique_ptr<EVP_MAC_CTX, decltype(&EVP_MAC_CTX_free)> ctx(EVP_MAC_CTX_new(mac),
                                                                  EVP_MAC_CTX_free);
    char digest[] = "SHA256";
    const OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, digest, 0),
        OSSL_PARAM_construct_end(),
    };
    if (!ctx || EVP_MAC_init(ctx.get(), key.data(), key.size(), params) != 1) {
        return std::nullopt;
    }
    for (ByteSpan part : parts) {
        if (!part.empty() && EVP_MAC_update(ctx.get(), part.data(), part.size()) != 1) {
            return std::nullopt;
        }
    }
    Digest32 out{};
    std::size_t len = 0;
    if (EVP_MAC_final(ctx.get(), out.data(), &len, out.size()) != 1 || len != out.size()) {
        return std::nullopt;
    }
    return out;
}

bool hkdfSha256(ByteSpan ikm, ByteSpan salt, ByteSpan info, std::span<std::uint8_t> out) {
    EVP_KDF* kdf = hkdfKdf();
    if (kdf == nullptr || out.empty()) {
        return false;
    }
    std::unique_ptr<EVP_KDF_CTX, decltype(&EVP_KDF_CTX_free)> ctx(EVP_KDF_CTX_new(kdf),
                                                                  EVP_KDF_CTX_free);
    if (!ctx) {
        return false;
    }
    char digest[] = "SHA256";
    // OSSL_PARAM takes non-const pointers but HKDF only reads these buffers.
    auto mutableBytes = [](ByteSpan b) {
        return const_cast<std::uint8_t*>(b.empty() ? reinterpret_cast<const std::uint8_t*>("")
                                                   : b.data());
    };
    const OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest, 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, mutableBytes(ikm), ikm.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, mutableBytes(salt), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, mutableBytes(info), info.size()),
        OSSL_PARAM_construct_end(),
    };
    return EVP_KDF_derive(ctx.get(), out.data(), out.size(), params) == 1;
}

bool randomBytes(std::span<std::uint8_t> out) {
    if (out.empty()) {
        return true;
    }
    return fitsInt(out.size()) && RAND_bytes(out.data(), static_cast<int>(out.size())) == 1;
}

bool constantTimeEqual(ByteSpan a, ByteSpan b) {
    if (a.size() != b.size()) {
        return false;
    }
    return a.empty() || CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

std::array<std::uint8_t, kHelloAckCoreSize> helloAckCore(std::uint16_t version, const Nonce16& nh) {
    std::array<std::uint8_t, kHelloAckCoreSize> out{};
    ByteWriter w(out);
    w.u8(0x02);  // HELLO_ACK type
    w.u16(version);
    w.bytes(nh);
    return out;
}

std::optional<Digest32> transcriptHash(ByteSpan helloMessage, ByteSpan helloAckCoreBytes) {
    return sha256({helloMessage, helloAckCoreBytes});
}

std::optional<Digest32> hostProof(const Secret32& s, const Digest32& transcript) {
    return proof(s, kHostProofLabel, transcript);
}

std::optional<Digest32> clientProof(const Secret32& s, const Digest32& transcript) {
    return proof(s, kClientProofLabel, transcript);
}

const Key16& SessionKeys::forChannel(Channel channel) const {
    switch (channel) {
        case Channel::CtrlC2H:
            return ctrlC2H;
        case Channel::CtrlH2C:
            return ctrlH2C;
        case Channel::Video:
            return video;
        case Channel::Input:
            return input;
        case Channel::Nack:
            return nack;
        case Channel::Pair:
            break;  // Not a session channel.
    }
    return ctrlC2H;
}

std::optional<SessionKeys> deriveSessionKeys(const Secret32& s, const Digest32& transcript) {
    SessionKeys keys;
    const struct {
        Channel channel;
        Key16* key;
    } targets[] = {{Channel::CtrlC2H, &keys.ctrlC2H},
                   {Channel::CtrlH2C, &keys.ctrlH2C},
                   {Channel::Video, &keys.video},
                   {Channel::Input, &keys.input},
                   {Channel::Nack, &keys.nack}};
    for (const auto& t : targets) {
        if (!hkdfSha256(s, transcript, asBytes(keyLabel(t.channel)), *t.key)) {
            return std::nullopt;
        }
    }
    return keys;
}

AeadNonce makeNonce(Channel channel, std::uint64_t counter) {
    AeadNonce nonce{};
    ByteWriter w(nonce);
    w.u32(static_cast<std::uint32_t>(channel));
    w.u64(counter);
    return nonce;
}

// --- Pairing ---

void EphemeralKey::KeyDeleter::operator()(evp_pkey_st* key) const noexcept {
    EVP_PKEY_free(key);
}

EphemeralKey::EphemeralKey(std::unique_ptr<evp_pkey_st, KeyDeleter> key, const PairPublicKey& pub)
    : key_(std::move(key)), public_(pub) {}

EphemeralKey::EphemeralKey(EphemeralKey&&) noexcept = default;
EphemeralKey& EphemeralKey::operator=(EphemeralKey&&) noexcept = default;
EphemeralKey::~EphemeralKey() = default;

namespace {

std::optional<PairPublicKey> publicPoint(evp_pkey_st* key) {
    PairPublicKey pub{};
    std::size_t len = 0;
    if (EVP_PKEY_get_octet_string_param(key, OSSL_PKEY_PARAM_PUB_KEY, pub.data(), pub.size(),
                                        &len) != 1 ||
        len != pub.size() || pub[0] != 0x04) {
        return std::nullopt;
    }
    return pub;
}

}  // namespace

std::optional<EphemeralKey> EphemeralKey::fromPrivateKey(const Secret32& scalar) {
    std::unique_ptr<BIGNUM, decltype(&BN_clear_free)> bn(
        BN_bin2bn(scalar.data(), static_cast<int>(scalar.size()), nullptr), BN_clear_free);
    std::unique_ptr<OSSL_PARAM_BLD, decltype(&OSSL_PARAM_BLD_free)> bld(OSSL_PARAM_BLD_new(),
                                                                        OSSL_PARAM_BLD_free);
    // The public point is the private scalar times the generator.
    std::unique_ptr<EC_GROUP, decltype(&EC_GROUP_free)> group(
        EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1), EC_GROUP_free);
    std::unique_ptr<EC_POINT, decltype(&EC_POINT_free)> point(
        group ? EC_POINT_new(group.get()) : nullptr, EC_POINT_free);
    PairPublicKey pub{};
    if (!bn || !bld || !group || !point ||
        EC_POINT_mul(group.get(), point.get(), bn.get(), nullptr, nullptr, nullptr) != 1 ||
        EC_POINT_point2oct(group.get(), point.get(), POINT_CONVERSION_UNCOMPRESSED, pub.data(),
                           pub.size(), nullptr) != pub.size() ||
        OSSL_PARAM_BLD_push_utf8_string(bld.get(), OSSL_PKEY_PARAM_GROUP_NAME, "P-256", 0) != 1 ||
        OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_PRIV_KEY, bn.get()) != 1 ||
        OSSL_PARAM_BLD_push_octet_string(bld.get(), OSSL_PKEY_PARAM_PUB_KEY, pub.data(),
                                         pub.size()) != 1) {
        return std::nullopt;
    }
    std::unique_ptr<OSSL_PARAM, decltype(&OSSL_PARAM_free)> params(
        OSSL_PARAM_BLD_to_param(bld.get()), OSSL_PARAM_free);
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(
        EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr), EVP_PKEY_CTX_free);
    EVP_PKEY* raw = nullptr;
    if (!params || !ctx || EVP_PKEY_fromdata_init(ctx.get()) != 1 ||
        EVP_PKEY_fromdata(ctx.get(), &raw, EVP_PKEY_KEYPAIR, params.get()) != 1) {
        return std::nullopt;
    }
    std::unique_ptr<evp_pkey_st, KeyDeleter> key(raw);
    const auto derived = publicPoint(key.get());
    if (!derived || *derived != pub) {
        return std::nullopt;
    }
    return EphemeralKey(std::move(key), pub);
}

std::optional<EphemeralKey> EphemeralKey::generate() {
    std::unique_ptr<evp_pkey_st, KeyDeleter> key(EVP_EC_gen("P-256"));
    if (!key) {
        return std::nullopt;
    }
    const auto pub = publicPoint(key.get());
    if (!pub) {
        return std::nullopt;
    }
    return EphemeralKey(std::move(key), *pub);
}

std::optional<Secret32> EphemeralKey::agree(const PairPublicKey& peer) const {
    if (peer[0] != 0x04) {
        return std::nullopt;
    }
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> import(
        EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr), EVP_PKEY_CTX_free);
    if (!import || EVP_PKEY_fromdata_init(import.get()) != 1) {
        return std::nullopt;
    }
    char group[] = "P-256";
    const OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group, 0),
        OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY,
                                          const_cast<std::uint8_t*>(peer.data()), peer.size()),
        OSSL_PARAM_construct_end(),
    };
    EVP_PKEY* raw = nullptr;
    if (EVP_PKEY_fromdata(import.get(), &raw, EVP_PKEY_PUBLIC_KEY,
                          const_cast<OSSL_PARAM*>(params)) != 1) {
        return std::nullopt;  // Not on the curve, or malformed.
    }
    const std::unique_ptr<evp_pkey_st, KeyDeleter> peerKey(raw);
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> check(
        EVP_PKEY_CTX_new_from_pkey(nullptr, peerKey.get(), nullptr), EVP_PKEY_CTX_free);
    if (!check || EVP_PKEY_public_check(check.get()) != 1) {
        return std::nullopt;
    }
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> derive(
        EVP_PKEY_CTX_new_from_pkey(nullptr, key_.get(), nullptr), EVP_PKEY_CTX_free);
    if (!derive || EVP_PKEY_derive_init(derive.get()) != 1 ||
        EVP_PKEY_derive_set_peer(derive.get(), peerKey.get()) != 1) {
        return std::nullopt;
    }
    Secret32 shared{};
    std::size_t len = shared.size();
    if (EVP_PKEY_derive(derive.get(), shared.data(), &len) != 1 || len != shared.size()) {
        OPENSSL_cleanse(shared.data(), shared.size());
        return std::nullopt;
    }
    return shared;
}

std::optional<Digest32> pairCommit(const PairPublicKey& clientKey, const Nonce16& nc) {
    return sha256({asBytes(kPairCommitLabel), clientKey, nc});
}

std::optional<Digest32> pairRequestProof(const Secret32& token, std::uint16_t version,
                                         const Digest32& commit, ByteSpan deviceName) {
    const std::array<std::uint8_t, 2> v{static_cast<std::uint8_t>(version & 0xFF),
                                        static_cast<std::uint8_t>(version >> 8)};
    return hmacSha256(token, {asBytes(kPairRequestLabel), v, commit, deviceName});
}

std::optional<Digest32> pairHostProof(const Secret32& token, const Digest32& commit,
                                      const PairPublicKey& hostKey) {
    return hmacSha256(token, {asBytes(kPairHostLabel), commit, hostKey});
}

std::optional<Digest32> pairTranscript(const Digest32& commit, const PairPublicKey& hostKey,
                                       const PairPublicKey& clientKey, const Nonce16& nc) {
    return sha256({asBytes(kPairTranscriptLabel), commit, hostKey, clientKey, nc});
}

std::optional<std::string> pairCode(const Digest32& transcript) {
    const auto d = sha256({asBytes(kPairCodeLabel), transcript});
    if (!d) {
        return std::nullopt;
    }
    const std::uint32_t n = (static_cast<std::uint32_t>((*d)[0]) << 24) |
                            (static_cast<std::uint32_t>((*d)[1]) << 16) |
                            (static_cast<std::uint32_t>((*d)[2]) << 8) | (*d)[3];
    std::string code(6, '0');
    std::uint32_t v = n % 1'000'000;
    for (int i = 5; i >= 0; --i) {
        code[static_cast<std::size_t>(i)] = static_cast<char>('0' + v % 10);
        v /= 10;
    }
    return code;
}

std::optional<Key16> pairKey(const Secret32& shared, const Digest32& transcript) {
    Key16 key{};
    if (!hkdfSha256(shared, transcript, asBytes(keyLabel(Channel::Pair)), key)) {
        return std::nullopt;
    }
    return key;
}

std::optional<SealedSecret> sealPairSecret(const Key16& key, ByteSpan aad, const Secret32& secret) {
    auto channel = AeadChannel::create(key, Channel::Pair);
    SealedSecret out{};
    if (!channel || !channel->seal(0, aad, secret, out)) {
        return std::nullopt;
    }
    return out;
}

std::optional<Secret32> openPairSecret(const Key16& key, ByteSpan aad, const SealedSecret& sealed) {
    auto channel = AeadChannel::create(key, Channel::Pair);
    Secret32 out{};
    if (!channel || !channel->open(0, aad, sealed, out)) {
        OPENSSL_cleanse(out.data(), out.size());
        return std::nullopt;
    }
    return out;
}

// --- AeadChannel ---

void AeadChannel::CtxDeleter::operator()(evp_cipher_ctx_st* ctx) const noexcept {
    EVP_CIPHER_CTX_free(ctx);
}

std::optional<AeadChannel> AeadChannel::create(const Key16& key, Channel channel) {
    if (aes128Gcm() == nullptr) {
        return std::nullopt;
    }
    std::unique_ptr<evp_cipher_ctx_st, CtxDeleter> ctx(EVP_CIPHER_CTX_new());
    if (!ctx) {
        return std::nullopt;
    }
    return AeadChannel(std::move(ctx), key, channel);
}

AeadChannel::AeadChannel(std::unique_ptr<evp_cipher_ctx_st, CtxDeleter> ctx, const Key16& key,
                         Channel channel)
    : ctx_(std::move(ctx)), key_(key), channel_(channel) {}

AeadChannel::AeadChannel(AeadChannel&&) noexcept = default;
AeadChannel& AeadChannel::operator=(AeadChannel&&) noexcept = default;

AeadChannel::~AeadChannel() {
    OPENSSL_cleanse(key_.data(), key_.size());
}

bool AeadChannel::init(std::uint64_t counter, bool encrypt) {
    const AeadNonce nonce = makeNonce(channel_, counter);
    const int enc = encrypt ? 1 : 0;
    if (keyedFor_ != enc) {
        // Key schedule once per direction; later messages only change the IV.
        if (EVP_CipherInit_ex2(ctx_.get(), aes128Gcm(), key_.data(), nonce.data(), enc, nullptr) !=
            1) {
            keyedFor_ = -1;
            return false;
        }
        keyedFor_ = enc;
        return true;
    }
    return EVP_CipherInit_ex2(ctx_.get(), nullptr, nullptr, nonce.data(), enc, nullptr) == 1;
}

bool AeadChannel::seal(std::uint64_t counter, ByteSpan aad, ByteSpan plaintext,
                       std::span<std::uint8_t> out) {
    if (out.size() != plaintext.size() + kGcmTag || !fitsInt(plaintext.size()) ||
        !fitsInt(aad.size()) || !init(counter, true)) {
        return false;
    }
    int len = 0;
    if (!aad.empty() && EVP_CipherUpdate(ctx_.get(), nullptr, &len, aad.data(),
                                         static_cast<int>(aad.size())) != 1) {
        return false;
    }
    if (!plaintext.empty() && EVP_CipherUpdate(ctx_.get(), out.data(), &len, plaintext.data(),
                                               static_cast<int>(plaintext.size())) != 1) {
        return false;
    }
    int finalLen = 0;
    if (EVP_CipherFinal_ex(ctx_.get(), out.data() + plaintext.size(), &finalLen) != 1 ||
        finalLen != 0) {
        return false;
    }
    return EVP_CIPHER_CTX_ctrl(ctx_.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(kGcmTag),
                               out.data() + plaintext.size()) == 1;
}

bool AeadChannel::open(std::uint64_t counter, ByteSpan aad, ByteSpan sealed,
                       std::span<std::uint8_t> out) {
    if (sealed.size() < kGcmTag || out.size() != sealed.size() - kGcmTag ||
        !fitsInt(sealed.size()) || !fitsInt(aad.size()) || !init(counter, false)) {
        return false;
    }
    const std::size_t ctLen = sealed.size() - kGcmTag;
    std::array<std::uint8_t, kGcmTag> tag{};
    std::memcpy(tag.data(), sealed.data() + ctLen, kGcmTag);

    int len = 0;
    if (!aad.empty() && EVP_CipherUpdate(ctx_.get(), nullptr, &len, aad.data(),
                                         static_cast<int>(aad.size())) != 1) {
        return false;
    }
    if (ctLen > 0 && EVP_CipherUpdate(ctx_.get(), out.data(), &len, sealed.data(),
                                      static_cast<int>(ctLen)) != 1) {
        return false;
    }
    if (EVP_CIPHER_CTX_ctrl(ctx_.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(kGcmTag),
                            tag.data()) != 1) {
        return false;
    }
    int finalLen = 0;
    return EVP_CipherFinal_ex(ctx_.get(), out.data() + ctLen, &finalLen) == 1;
}

}  // namespace lanrd::crypto
