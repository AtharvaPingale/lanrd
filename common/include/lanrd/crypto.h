#pragma once

// Cryptography for protocol version 2 (PLAN.md 5.2, protocol/PROTOCOL.md sections 3 and 7), on
// OpenSSL 3.
// Nothing here throws; failures are reported as false / nullopt. Fetched algorithm handles are
// created once and shared; an AeadChannel holds its own cipher context and is not thread-safe
// (each channel's counter and context belong to one thread, PLAN.md 7.4).

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "lanrd/constants.h"

struct evp_cipher_ctx_st;  // EVP_CIPHER_CTX
struct evp_pkey_st;        // EVP_PKEY

namespace lanrd::crypto {

using Key16 = std::array<std::uint8_t, kSessionKeySize>;
using Digest32 = std::array<std::uint8_t, 32>;
using Secret32 = std::array<std::uint8_t, kSecretSize>;
using Nonce16 = std::array<std::uint8_t, kNonceSize>;
using AeadNonce = std::array<std::uint8_t, kAeadNonceSize>;
using PairPublicKey = std::array<std::uint8_t, kPairPublicKeySize>;
using SealedSecret = std::array<std::uint8_t, kPairSealedSecretSize>;
using ByteSpan = std::span<const std::uint8_t>;

// --- Primitives ---

// SHA-256 of the concatenation of `parts`.
std::optional<Digest32> sha256(std::initializer_list<ByteSpan> parts);

// HMAC-SHA256(key, concatenation of `parts`).
std::optional<Digest32> hmacSha256(ByteSpan key, std::initializer_list<ByteSpan> parts);

// HKDF-SHA256 (RFC 5869): extract with `salt`, expand with `info` into `out` (up to 8160 bytes).
bool hkdfSha256(ByteSpan ikm, ByteSpan salt, ByteSpan info, std::span<std::uint8_t> out);

// CSPRNG (RAND_bytes).
bool randomBytes(std::span<std::uint8_t> out);

// Constant-time comparison (CRYPTO_memcmp). False if the sizes differ.
bool constantTimeEqual(ByteSpan a, ByteSpan b);

// --- Handshake and key schedule (PLAN.md 5.2) ---

// HELLO_ACK_core = 0x02 ‖ version (u16 LE) ‖ Nh: HELLO_ACK without host_proof.
inline constexpr std::size_t kHelloAckCoreSize = 1 + 2 + kNonceSize;
std::array<std::uint8_t, kHelloAckCoreSize> helloAckCore(std::uint16_t version, const Nonce16& nh);

// T = SHA-256(HELLO_msg ‖ HELLO_ACK_core), where HELLO_msg is the encoded HELLO body.
std::optional<Digest32> transcriptHash(ByteSpan helloMessage, ByteSpan helloAckCoreBytes);

std::optional<Digest32> hostProof(const Secret32& s, const Digest32& transcript);
std::optional<Digest32> clientProof(const Secret32& s, const Digest32& transcript);

struct SessionKeys {
    Key16 ctrlC2H{};
    Key16 ctrlH2C{};
    Key16 video{};
    Key16 input{};
    Key16 nack{};

    const Key16& forChannel(Channel channel) const;
};

// key(label) = HKDF-SHA256(IKM = S, salt = T, info = label, L = 16) for all five channels.
std::optional<SessionKeys> deriveSessionKeys(const Secret32& s, const Digest32& transcript);

// --- Pairing (protocol/PROTOCOL.md section 7, D-068) ---

// A P-256 key pair that lives for one pairing. The public key is the 65-byte uncompressed point.
class EphemeralKey {
public:
    static std::optional<EphemeralKey> generate();
    // A key pair from a fixed 32-byte private scalar, for the test vectors only.
    static std::optional<EphemeralKey> fromPrivateKey(const Secret32& scalar);

    EphemeralKey(EphemeralKey&&) noexcept;
    EphemeralKey& operator=(EphemeralKey&&) noexcept;
    ~EphemeralKey();

    const PairPublicKey& publicKey() const { return public_; }

    // The ECDH shared secret with `peer`. Fails if `peer` is not a valid point on the curve.
    std::optional<Secret32> agree(const PairPublicKey& peer) const;

private:
    struct KeyDeleter {
        void operator()(evp_pkey_st* key) const noexcept;
    };
    EphemeralKey(std::unique_ptr<evp_pkey_st, KeyDeleter> key, const PairPublicKey& pub);

    std::unique_ptr<evp_pkey_st, KeyDeleter> key_;
    PairPublicKey public_{};
};

// commit = SHA-256("lanrd-v2-pair-commit" ‖ client_public_key ‖ nc)
std::optional<Digest32> pairCommit(const PairPublicKey& clientKey, const Nonce16& nc);
// HMAC(token, "lanrd-v2-pair-request" ‖ version (u16 LE) ‖ commit ‖ device_name)
std::optional<Digest32> pairRequestProof(const Secret32& token, std::uint16_t version,
                                         const Digest32& commit, ByteSpan deviceName);
// HMAC(token, "lanrd-v2-pair-host" ‖ commit ‖ host_public_key)
std::optional<Digest32> pairHostProof(const Secret32& token, const Digest32& commit,
                                      const PairPublicKey& hostKey);
// T = SHA-256("lanrd-v2-pair-transcript" ‖ commit ‖ host_key ‖ client_key ‖ nc)
std::optional<Digest32> pairTranscript(const Digest32& commit, const PairPublicKey& hostKey,
                                       const PairPublicKey& clientKey, const Nonce16& nc);
// The six digits both screens show: the first 4 bytes of SHA-256("lanrd-v2-pair-code" ‖ T) as a
// big-endian u32, modulo 1,000,000, zero-padded.
std::optional<std::string> pairCode(const Digest32& transcript);
// HKDF-SHA256(IKM = ECDH secret, salt = T, info = "lanrd-v2-pair-secret", L = 16)
std::optional<Key16> pairKey(const Secret32& shared, const Digest32& transcript);

// AES-128-GCM of the device secret with counter 0 under `key` (one key per pairing, so one use).
// `aad` binds the device id and control port sent next to it.
std::optional<SealedSecret> sealPairSecret(const Key16& key, ByteSpan aad, const Secret32& secret);
std::optional<Secret32> openPairSecret(const Key16& key, ByteSpan aad, const SealedSecret& sealed);

// --- AEAD ---

// The 12-byte GCM nonce: channel_id (u32 LE) ‖ counter (u64 LE).
AeadNonce makeNonce(Channel channel, std::uint64_t counter);

// AES-128-GCM with a 16-byte tag for one key and channel. The caller supplies the counter: the
// implicit control counter, or the `seq` field of a UDP packet.
class AeadChannel {
public:
    static std::optional<AeadChannel> create(const Key16& key, Channel channel);

    AeadChannel(AeadChannel&&) noexcept;
    AeadChannel& operator=(AeadChannel&&) noexcept;
    ~AeadChannel();

    // Writes ciphertext ‖ tag to `out`, which must hold plaintext.size() + kGcmTag bytes.
    // `out` may be the same memory as `plaintext` (in place).
    bool seal(std::uint64_t counter, ByteSpan aad, ByteSpan plaintext, std::span<std::uint8_t> out);

    // `sealed` is ciphertext ‖ tag. Writes the plaintext to `out`, which must hold
    // sealed.size() - kGcmTag bytes. Returns false if authentication fails; `out` is then
    // unspecified and must not be used.
    bool open(std::uint64_t counter, ByteSpan aad, ByteSpan sealed, std::span<std::uint8_t> out);

    Channel channel() const { return channel_; }

private:
    struct CtxDeleter {
        void operator()(evp_cipher_ctx_st* ctx) const noexcept;
    };

    AeadChannel(std::unique_ptr<evp_cipher_ctx_st, CtxDeleter> ctx, const Key16& key,
                Channel channel);
    bool init(std::uint64_t counter, bool encrypt);

    std::unique_ptr<evp_cipher_ctx_st, CtxDeleter> ctx_;
    Key16 key_{};
    Channel channel_;
    int keyedFor_ = -1;  // -1: not keyed yet; 1: encrypt; 0: decrypt
};

}  // namespace lanrd::crypto
