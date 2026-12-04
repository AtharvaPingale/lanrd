// gen_vectors: writes or checks the cross-language test vectors (PLAN.md 9.2, P1.3).
//
//   gen_vectors write <dir>   write protocol/test-vectors/*.json
//   gen_vectors check <dir>   exit 1 if the files in <dir> differ from what this build generates
//
// Everything is derived from fixed inputs with lanrd_common, so the output is deterministic.
// u64 values are written as decimal strings (JSON numbers can't hold every u64 exactly);
// byte strings are lowercase hex.

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "lanrd/bytes.h"
#include "lanrd/constants.h"
#include "lanrd/crypto.h"
#include "lanrd/pairing_uri.h"
#include "lanrd/replay_window.h"
#include "lanrd/wire.h"

namespace {

using json = nlohmann::ordered_json;
using Bytes = std::vector<std::uint8_t>;
namespace w = lanrd::wire;
namespace c = lanrd::crypto;

[[noreturn]] void die(const std::string& message) {
    std::fprintf(stderr, "gen_vectors: %s\n", message.c_str());
    std::exit(2);
}

std::string hex(std::span<const std::uint8_t> b) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(b.size() * 2);
    for (std::uint8_t v : b) {
        out.push_back(kDigits[v >> 4]);
        out.push_back(kDigits[v & 0xF]);
    }
    return out;
}

std::string hex(const std::string& s) {
    return hex(std::span(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
}

std::string u64(std::uint64_t v) {
    return std::to_string(v);
}

template <std::size_t N>
std::array<std::uint8_t, N> sequence(std::uint8_t start) {
    std::array<std::uint8_t, N> a{};
    for (std::size_t i = 0; i < N; ++i)
        a[i] = static_cast<std::uint8_t>(start + i);
    return a;
}

Bytes encode(const w::ControlMessage& m) {
    Bytes out;
    if (!w::encodeControl(m, out))
        die("encodeControl failed");
    return out;
}

std::string_view keyName(lanrd::Channel ch) {
    switch (ch) {
        case lanrd::Channel::CtrlC2H:
            return "ctrl_c2h";
        case lanrd::Channel::CtrlH2C:
            return "ctrl_h2c";
        case lanrd::Channel::Video:
            return "video";
        case lanrd::Channel::Input:
            return "input";
        case lanrd::Channel::Nack:
            return "nack";
        case lanrd::Channel::Pair:
            return "pair";
    }
    return "?";
}

// --- Fixed inputs (the same as host/tests/crypto_test.cpp) ---

const c::Secret32 kSecret = sequence<32>(0x00);
const c::Nonce16 kNc = sequence<16>(0xC0);
const c::Nonce16 kNh = sequence<16>(0xA0);

w::Hello fixedHello() {
    w::Hello h;
    h.version = lanrd::kProtocolVersion;
    h.nc = kNc;
    h.deviceId = sequence<lanrd::kDeviceIdSize>(0x50);
    h.videoPort = 9000;
    h.clientScreenW = 3120;
    h.clientScreenH = 1440;
    h.deviceName = "Example Phone 01";
    return h;
}

struct Handshake {
    Bytes helloMsg;
    std::array<std::uint8_t, c::kHelloAckCoreSize> ackCore{};
    c::Digest32 transcript{};
    c::Digest32 hostProof{};
    c::Digest32 clientProof{};
    c::SessionKeys keys;
};

Handshake runHandshake() {
    Handshake h;
    h.helloMsg = encode(fixedHello());
    h.ackCore = c::helloAckCore(lanrd::kProtocolVersion, kNh);
    const auto t = c::transcriptHash(h.helloMsg, h.ackCore);
    if (!t)
        die("transcriptHash failed");
    h.transcript = *t;
    const auto hp = c::hostProof(kSecret, h.transcript);
    const auto cp = c::clientProof(kSecret, h.transcript);
    const auto keys = c::deriveSessionKeys(kSecret, h.transcript);
    if (!hp || !cp || !keys)
        die("key schedule failed");
    h.hostProof = *hp;
    h.clientProof = *cp;
    h.keys = *keys;
    return h;
}

// --- Files ---

json hkdfVectors() {
    const Bytes ikm(22, 0x0b);
    const Bytes salt = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
                        0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c};
    const Bytes info = {0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9};
    Bytes okm(42);
    if (!c::hkdfSha256(ikm, salt, info, okm))
        die("hkdf failed");
    json j = json::array();
    j.push_back({{"name", "rfc5869-case1"},
                 {"ikm", hex(ikm)},
                 {"salt", hex(salt)},
                 {"info", hex(info)},
                 {"length", okm.size()},
                 {"okm", hex(okm)}});
    return j;
}

json handshakeVectors(const Handshake& h) {
    const w::Hello hello = fixedHello();
    json keys;
    for (lanrd::Channel ch : {lanrd::Channel::CtrlC2H, lanrd::Channel::CtrlH2C,
                              lanrd::Channel::Video, lanrd::Channel::Input, lanrd::Channel::Nack}) {
        keys[std::string(keyName(ch))] = {{"label", std::string(lanrd::keyLabel(ch))},
                                          {"channel_id", static_cast<std::uint32_t>(ch)},
                                          {"key", hex(h.keys.forChannel(ch))}};
    }
    json j;
    j["secret"] = hex(kSecret);
    j["hello"] = {{"version", hello.version},
                  {"nc", hex(hello.nc)},
                  {"device_id", hex(hello.deviceId)},
                  {"video_port", hello.videoPort},
                  {"client_screen_w", hello.clientScreenW},
                  {"client_screen_h", hello.clientScreenH},
                  {"device_name", hello.deviceName}};
    j["nh"] = hex(kNh);
    j["hello_msg"] = hex(h.helloMsg);
    j["hello_ack_core"] = hex(h.ackCore);
    j["transcript"] = hex(h.transcript);
    j["host_proof"] = hex(h.hostProof);
    j["client_proof"] = hex(h.clientProof);
    j["hello_ack_msg"] = hex(encode(w::HelloAck{lanrd::kProtocolVersion, kNh, h.hostProof}));
    j["auth_msg"] = hex(encode(w::Auth{h.clientProof}));
    j["keys"] = keys;
    return j;
}

// --- Pairing (D-068): fixed keys, so every value is reproducible on the phone ---

struct PairingFixture {
    c::Secret32 token = sequence<32>(0x20);
    c::Secret32 clientPrivate;
    c::Secret32 hostPrivate;
    c::Nonce16 nc = sequence<16>(0xC0);
    std::string deviceName = "Example Phone 01";
    w::Bytes8 deviceId = sequence<lanrd::kDeviceIdSize>(0x50);
    std::uint16_t controlPort = lanrd::kHostControlPort;
    c::Secret32 deviceSecret = sequence<32>(0x70);

    PairingFixture() {
        clientPrivate.fill(0x11);
        hostPrivate.fill(0x22);
    }
};

struct PairingValues {
    c::PairPublicKey clientKey{}, hostKey{};
    c::Digest32 commit{}, tokenProof{}, hostProof{}, transcript{};
    c::Secret32 shared{};
    std::string code;
    c::Key16 key{};
    std::array<std::uint8_t, 10> aad{};
    c::SealedSecret sealed{};
};

PairingValues pairingValues(const PairingFixture& f) {
    PairingValues v;
    const auto client = c::EphemeralKey::fromPrivateKey(f.clientPrivate);
    const auto host = c::EphemeralKey::fromPrivateKey(f.hostPrivate);
    if (!client || !host)
        die("pairing keys failed");
    v.clientKey = client->publicKey();
    v.hostKey = host->publicKey();
    const auto commit = c::pairCommit(v.clientKey, f.nc);
    if (!commit)
        die("pairCommit failed");
    v.commit = *commit;
    const auto nameBytes =
        std::span(reinterpret_cast<const std::uint8_t*>(f.deviceName.data()), f.deviceName.size());
    const auto tokenProof =
        c::pairRequestProof(f.token, lanrd::kProtocolVersion, v.commit, nameBytes);
    const auto hostProof = c::pairHostProof(f.token, v.commit, v.hostKey);
    const auto transcript = c::pairTranscript(v.commit, v.hostKey, v.clientKey, f.nc);
    const auto sharedClient = client->agree(v.hostKey);
    const auto sharedHost = host->agree(v.clientKey);
    if (!tokenProof || !hostProof || !transcript || !sharedClient || !sharedHost ||
        *sharedClient != *sharedHost)
        die("pairing key agreement failed");
    v.tokenProof = *tokenProof;
    v.hostProof = *hostProof;
    v.transcript = *transcript;
    v.shared = *sharedClient;
    const auto code = c::pairCode(v.transcript);
    const auto key = c::pairKey(v.shared, v.transcript);
    if (!code || !key)
        die("pairing code or key failed");
    v.code = *code;
    v.key = *key;
    v.aad = {};
    std::copy(f.deviceId.begin(), f.deviceId.end(), v.aad.begin());
    v.aad[8] = static_cast<std::uint8_t>(f.controlPort & 0xFF);
    v.aad[9] = static_cast<std::uint8_t>(f.controlPort >> 8);
    const auto sealed = c::sealPairSecret(v.key, v.aad, f.deviceSecret);
    if (!sealed)
        die("sealPairSecret failed");
    v.sealed = *sealed;
    return v;
}

w::PairRequest pairRequestOf(const PairingFixture& f, const PairingValues& v) {
    w::PairRequest m;
    m.version = lanrd::kProtocolVersion;
    m.commit = v.commit;
    m.tokenProof = v.tokenProof;
    m.deviceName = f.deviceName;
    return m;
}

w::PairHostKey pairHostKeyOf(const PairingValues& v) {
    return w::PairHostKey{v.hostKey, v.hostProof};
}

w::PairReveal pairRevealOf(const PairingFixture& f, const PairingValues& v) {
    return w::PairReveal{v.clientKey, f.nc};
}

w::PairResult pairResultOf(const PairingFixture& f, const PairingValues& v) {
    w::PairResult m;
    m.approved = true;
    m.deviceId = f.deviceId;
    m.controlPort = f.controlPort;
    m.sealedSecret = v.sealed;
    return m;
}

json pairingVectors() {
    const PairingFixture f;
    const PairingValues v = pairingValues(f);
    json j;
    j["token"] = hex(f.token);
    j["client_private"] = hex(f.clientPrivate);
    j["host_private"] = hex(f.hostPrivate);
    j["nc"] = hex(f.nc);
    j["device_name"] = f.deviceName;
    j["device_id"] = hex(f.deviceId);
    j["control_port"] = f.controlPort;
    j["device_secret"] = hex(f.deviceSecret);
    j["client_public"] = hex(v.clientKey);
    j["host_public"] = hex(v.hostKey);
    j["commit"] = hex(v.commit);
    j["token_proof"] = hex(v.tokenProof);
    j["host_proof"] = hex(v.hostProof);
    j["shared_secret"] = hex(v.shared);
    j["transcript"] = hex(v.transcript);
    j["code"] = v.code;
    j["pair_key"] = hex(v.key);
    j["aad"] = hex(v.aad);
    j["sealed_secret"] = hex(v.sealed);
    j["pair_request_msg"] = hex(encode(pairRequestOf(f, v)));
    j["pair_host_key_msg"] = hex(encode(pairHostKeyOf(v)));
    j["pair_reveal_msg"] = hex(encode(pairRevealOf(f, v)));
    j["pair_result_msg"] = hex(encode(pairResultOf(f, v)));
    j["pair_denied_msg"] = hex(encode(w::PairResult{}));
    return j;
}

json controlVectors(const Handshake& h) {
    json j = json::array();
    auto add = [&j](std::string_view name, const w::ControlMessage& m, json fields) {
        const Bytes body = encode(m);
        j.push_back({{"name", std::string(name)},
                     {"type", body[0]},
                     {"fields", std::move(fields)},
                     {"body", hex(body)}});
    };
    const w::Hello hello = fixedHello();
    add("HELLO", hello,
        {{"version", hello.version},
         {"nc", hex(hello.nc)},
         {"device_id", hex(hello.deviceId)},
         {"video_port", hello.videoPort},
         {"client_screen_w", hello.clientScreenW},
         {"client_screen_h", hello.clientScreenH},
         {"device_name", hello.deviceName}});
    add("HELLO_ACK", w::HelloAck{lanrd::kProtocolVersion, kNh, h.hostProof},
        {{"version", lanrd::kProtocolVersion}, {"nh", hex(kNh)}, {"host_proof", hex(h.hostProof)}});
    add("AUTH", w::Auth{h.clientProof}, {{"client_proof", hex(h.clientProof)}});
    {
        const PairingFixture f;
        const PairingValues v = pairingValues(f);
        add("PAIR_REQUEST", pairRequestOf(f, v),
            {{"version", lanrd::kProtocolVersion},
             {"commit", hex(v.commit)},
             {"token_proof", hex(v.tokenProof)},
             {"device_name", f.deviceName}});
        add("PAIR_HOST_KEY", pairHostKeyOf(v),
            {{"host_key", hex(v.hostKey)}, {"host_proof", hex(v.hostProof)}});
        add("PAIR_REVEAL", pairRevealOf(f, v),
            {{"client_key", hex(v.clientKey)}, {"nc", hex(f.nc)}});
        add("PAIR_RESULT", pairResultOf(f, v),
            {{"approved", true},
             {"device_id", hex(f.deviceId)},
             {"control_port", f.controlPort},
             {"sealed_secret", hex(v.sealed)}});
        add("PAIR_RESULT_DENIED", w::PairResult{}, {{"approved", false}});
    }
    add("STREAM_CONFIG", w::StreamConfig{1, 0x01020304, 3440, 1440, 60, 20000, w::kCodecH264, 9001},
        {{"epoch", 1},
         {"first_frame_id", 0x01020304},
         {"width", 3440},
         {"height", 1440},
         {"fps", 60},
         {"bitrate_kbps", 20000},
         {"codec", 1},
         {"input_port", 9001}});
    add("START", w::Start{1}, {{"epoch", 1}});
    add("STOP", w::Stop{}, json::object());
    add("PING", w::Ping{42, 0x1122334455667788ULL},
        {{"ping_id", 42}, {"client_ts_us", u64(0x1122334455667788ULL)}});
    add("PONG", w::Pong{42, 0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL},
        {{"ping_id", 42},
         {"client_ts_us", u64(0x1122334455667788ULL)},
         {"host_ts_us", u64(0x99AABBCCDDEEFF00ULL)}});
    add("RESTART_ENCODER", w::RestartEncoder{1}, {{"epoch", 1}});
    add("CLIENT_STATS", w::ClientStats{3600, 2, 50, 48, 85, 31},
        {{"frames_rendered", 3600},
         {"frames_unrecovered", 2},
         {"packets_lost", 50},
         {"packets_recovered", 48},
         {"decode_p50", 85},
         {"net_p50", 31}});
    add("MOUSE_BUTTON", w::MouseButton{2, 1, 65535, 0},
        {{"button", 2}, {"down", 1}, {"x", 65535}, {"y", 0}});
    add("KEY", w::Key{0x5B, 0, w::kKeyFlagDown | w::kKeyFlagExtended},
        {{"vk", 0x5B}, {"scan", 0}, {"flags", 3}});
    const std::string text = "Hello, \xE4\xB8\x96\xE7\x95\x8C \xF0\x9F\x91\x8B";
    add("TEXT", w::Text{text}, {{"text", text}, {"text_utf8", hex(text)}});
    add("RELEASE_ALL", w::ReleaseAll{}, json::object());
    add("ERROR", w::Error{4, "screen locked"}, {{"code", 4}, {"message", "screen locked"}});
    return j;
}

json mouseAbsJson(const w::MouseAbs& m) {
    return {{"type", "MOUSE_ABS"}, {"x", m.x}, {"y", m.y}};
}

json scrollJson(const w::Scroll& s) {
    return {{"type", "SCROLL"}, {"dx", s.dx}, {"dy", s.dy}};
}

json nackJson(const w::Nack& n) {
    json ranges = json::array();
    for (const w::NackRange& r : n.activeRanges()) {
        ranges.push_back({{"first_index", r.firstIndex}, {"count", r.count}});
    }
    return {{"epoch", n.epoch}, {"frame_id", n.frameId}, {"ranges", ranges}};
}

w::Nack makeNack(std::uint8_t epoch, std::uint32_t frameId,
                 std::initializer_list<w::NackRange> ranges) {
    w::Nack n;
    n.epoch = epoch;
    n.frameId = frameId;
    for (const auto& r : ranges)
        n.ranges[n.rangeCount++] = r;
    return n;
}

Bytes inputPlaintext(const w::InputEvent& e) {
    Bytes out(w::kInputPlaintextSize);
    if (w::encodeInput(e, out) != out.size())
        die("encodeInput failed");
    return out;
}

Bytes nackPlaintext(const w::Nack& n) {
    Bytes out(w::kMaxNackPlaintext);
    const std::size_t len = w::encodeNack(n, out);
    if (len == 0)
        die("encodeNack failed");
    out.resize(len);
    return out;
}

const w::MouseAbs kMouse{32768, 16384};
const w::Scroll kScroll{-120, 360};
const w::Nack kNackRanges = makeNack(1, 7, {{3, 1}, {10, 5}});
const w::Nack kNackWhole = makeNack(1, 8, {w::kWholeFrame});

json udpPlaintextVectors() {
    json j;
    j["input"] = json::array({
        {{"event", mouseAbsJson(kMouse)}, {"plaintext", hex(inputPlaintext(kMouse))}},
        {{"event", scrollJson(kScroll)}, {"plaintext", hex(inputPlaintext(kScroll))}},
    });
    j["nack"] = json::array({
        {{"name", "ranges"},
         {"nack", nackJson(kNackRanges)},
         {"plaintext", hex(nackPlaintext(kNackRanges))}},
        {{"name", "whole_frame"},
         {"nack", nackJson(kNackWhole)},
         {"plaintext", hex(nackPlaintext(kNackWhole))}},
    });
    return j;
}

c::AeadChannel channelFor(const Handshake& h, lanrd::Channel ch) {
    auto a = c::AeadChannel::create(h.keys.forChannel(ch), ch);
    if (!a)
        die("AeadChannel::create failed");
    return std::move(*a);
}

json sealedControl(const Handshake& h, lanrd::Channel ch, std::uint64_t counter,
                   const w::ControlMessage& m, std::string_view name) {
    const Bytes body = encode(m);
    const auto len = static_cast<std::uint32_t>(body.size() + lanrd::kGcmTag);
    Bytes frame(lanrd::kControlLengthPrefix + len);
    w::writeFrameLength(std::span<std::uint8_t, lanrd::kControlLengthPrefix>(frame.data(), 4), len);
    c::AeadChannel aead = channelFor(h, ch);
    if (!aead.seal(counter, std::span(frame).first(4), body, std::span(frame).subspan(4))) {
        die("seal failed");
    }
    return {{"name", std::string(name)},
            {"key", std::string(keyName(ch))},
            {"counter", u64(counter)},
            {"body", hex(body)},
            {"aad", hex(std::span(frame).first(4))},
            {"frame", hex(frame)}};
}

json sealedVideo(const Handshake& h) {
    w::VideoHeader hdr;
    hdr.flags = w::kVideoFlagKeyframe | w::kVideoFlagLast;
    hdr.epoch = 1;
    hdr.seq = 5;
    hdr.frameId = 0x01020304;
    hdr.packetIndex = 0;
    hdr.packetCount = 1;
    hdr.hostSendTsUs = 123456789;
    // The start of an Annex-B access unit: SPS NAL header and a few bytes.
    const Bytes plaintext = {0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x33, 0xAC, 0xD9, 0x40,
                             0x78, 0x02, 0x27, 0xE5, 0xC0, 0x44, 0x00, 0x00, 0x03, 0x00, 0x04};
    Bytes d(lanrd::kVideoHeaderSize + plaintext.size() + lanrd::kGcmTag);
    w::writeVideoHeader(
        std::span<std::uint8_t, lanrd::kVideoHeaderSize>(d.data(), lanrd::kVideoHeaderSize), hdr);
    c::AeadChannel aead = channelFor(h, lanrd::Channel::Video);
    if (!aead.seal(hdr.seq, std::span(d).first(lanrd::kVideoHeaderSize), plaintext,
                   std::span(d).subspan(lanrd::kVideoHeaderSize))) {
        die("seal failed");
    }
    return {{"name", "video"},
            {"key", "video"},
            {"header",
             {{"flags", hdr.flags},
              {"epoch", hdr.epoch},
              {"seq", u64(hdr.seq)},
              {"frame_id", hdr.frameId},
              {"packet_index", hdr.packetIndex},
              {"packet_count", hdr.packetCount},
              {"host_send_ts_us", hdr.hostSendTsUs}}},
            {"plaintext", hex(plaintext)},
            {"datagram", hex(d)}};
}

json sealedClient(const Handshake& h, w::ClientKind kind, std::uint64_t seq, const Bytes& plaintext,
                  std::string_view name, json decoded) {
    const lanrd::Channel ch =
        kind == w::ClientKind::Input ? lanrd::Channel::Input : lanrd::Channel::Nack;
    Bytes d(lanrd::kClientUdpHeaderSize + plaintext.size() + lanrd::kGcmTag);
    w::writeClientUdpHeader(
        std::span<std::uint8_t, lanrd::kClientUdpHeaderSize>(d.data(), lanrd::kClientUdpHeaderSize),
        {kind, seq});
    c::AeadChannel aead = channelFor(h, ch);
    if (!aead.seal(seq, std::span(d).first(lanrd::kClientUdpHeaderSize), plaintext,
                   std::span(d).subspan(lanrd::kClientUdpHeaderSize))) {
        die("seal failed");
    }
    return {{"name", std::string(name)},
            {"key", std::string(keyName(ch))},
            {"kind", static_cast<int>(kind)},
            {"seq", u64(seq)},
            {"decoded", std::move(decoded)},
            {"plaintext", hex(plaintext)},
            {"datagram", hex(d)}};
}

json sealedVectors(const Handshake& h) {
    json j = json::array();
    // The host's first sealed message is STREAM_CONFIG (counter 0); the client answers START.
    j.push_back(sealedControl(h, lanrd::Channel::CtrlH2C, 0,
                              w::StreamConfig{1, 0, 3440, 1440, 60, 20000, w::kCodecH264, 9001},
                              "control_h2c_stream_config"));
    j.push_back(sealedControl(h, lanrd::Channel::CtrlC2H, 0, w::Start{1}, "control_c2h_start"));
    j.push_back(
        sealedControl(h, lanrd::Channel::CtrlC2H, 1, w::Ping{1, 1000000}, "control_c2h_ping"));
    j.push_back(sealedVideo(h));
    j.push_back(sealedClient(h, w::ClientKind::Input, 3, inputPlaintext(kMouse), "input_mouse_abs",
                             mouseAbsJson(kMouse)));
    j.push_back(sealedClient(h, w::ClientKind::Nack, 0, nackPlaintext(kNackRanges), "nack_ranges",
                             nackJson(kNackRanges)));
    j.push_back(sealedClient(h, w::ClientKind::Nack, 1, nackPlaintext(kNackWhole),
                             "nack_whole_frame", nackJson(kNackWhole)));
    return j;
}

// A script of replay-window operations with the expected check() results. "commit": false models
// a packet that failed authentication (PROTOCOL.md section 5).
json replayVectors() {
    struct Step {
        std::uint64_t seq;
        bool commit;
    };
    const std::uint64_t big = std::uint64_t{1} << 63;
    const std::vector<Step> steps = {
        {0, true},
        {5, true},
        {5, true},
        {3, true},
        {3, true},
        {9000, true},
        {807, true},
        {808, true},
        {809, true},
        {809, true},
        {9000, true},
        {big, false},
        {9001, true},
        {20000, true},
        {11809, true},
        {11808, true},
        {19999, true},
        {20000, true},
        {~std::uint64_t{0} - 1, true},
        {~std::uint64_t{0}, true},
        {~std::uint64_t{0}, true},
    };
    lanrd::ReplayWindow window;
    json out = json::array();
    for (const Step& s : steps) {
        const bool accepted = window.check(s.seq);
        if (accepted && s.commit)
            window.commit(s.seq);
        out.push_back({{"seq", u64(s.seq)}, {"commit", s.commit}, {"expect_accept", accepted}});
    }
    return {{"window", lanrd::kReplayWindow}, {"steps", out}};
}

// Pairing URIs (PROTOCOL.md section 7): valid ones with the fields they parse to, and invalid
// ones every parser must reject. Each entry is checked against the C++ parser here.
json pairingUriVectors() {
    namespace p = lanrd::pairing;
    json valid = json::array();
    auto addValid = [&valid](std::string_view name, const std::string& uri,
                             const p::PairingUri& want) {
        const auto got = p::parseUri(uri);
        if (!got || !(*got == want))
            die("pairing URI vector does not parse as expected: " + uri);
        valid.push_back({{"name", name},
                         {"uri", uri},
                         {"h", p::formatIpv4(want.hostIp)},
                         {"p", want.port},
                         {"id", hex(want.hostId)},
                         {"t", hex(want.token)},
                         {"canonical", p::makeUri(want) == uri}});
    };
    p::PairingUri a;
    a.hostIp = 0xC0A80105;
    a.port = lanrd::kHostControlPort;
    a.hostId = sequence<lanrd::kHostIdSize>(0x10);
    a.token = sequence<lanrd::kSecretSize>(0);
    addValid("typical", p::makeUri(a), a);
    const std::string k = p::base64UrlEncode(a.token);
    const std::string id = p::hostIdHex(a.hostId);
    addValid("reordered", "lanrd://pair?t=" + k + "&id=" + id + "&p=9002&h=192.168.1.5", a);
    p::PairingUri b;
    b.hostIp = 0x0A000202;
    b.port = 65535;
    b.hostId.fill(0xFF);
    b.token.fill(0xFF);
    addValid("emulator_max_port", p::makeUri(b), b);
    p::PairingUri c = b;
    c.hostIp = 0;
    c.port = 1;
    c.hostId.fill(0);
    c.token.fill(0);
    addValid("zeros_min_port", p::makeUri(c), c);

    json invalid = json::array();
    const std::string good = p::makeUri(a);
    const std::string tail = "&id=" + id + "&t=" + k;
    auto addInvalid = [&invalid](std::string_view reason, const std::string& uri) {
        if (p::parseUri(uri))
            die("invalid pairing URI vector parses: " + uri);
        invalid.push_back({{"reason", reason}, {"uri", uri}});
    };
    addInvalid("empty", "");
    addInvalid("scheme case", "LANRD" + good.substr(5));
    addInvalid("other scheme", "https" + good.substr(5));
    addInvalid("path case", "lanrd://Pair?" + good.substr(13));
    addInvalid("leading space", " " + good);
    addInvalid("trailing newline", good + "\n");
    addInvalid("no parameters", "lanrd://pair?");
    addInvalid("missing h", "lanrd://pair?p=9002" + tail);
    addInvalid("missing t", "lanrd://pair?h=192.168.1.5&p=9002&id=" + id);
    addInvalid("duplicate p", "lanrd://pair?h=192.168.1.5&p=9002&p=9003" + tail);
    addInvalid("unknown parameter", good + "&v=1");
    addInvalid("empty parameter", good + "&");
    addInvalid("fragment", good + "#x");
    addInvalid("h with three parts", "lanrd://pair?h=192.168.1&p=9002" + tail);
    addInvalid("h leading zero", "lanrd://pair?h=192.168.01.5&p=9002" + tail);
    addInvalid("h part over 255", "lanrd://pair?h=192.168.1.256&p=9002" + tail);
    addInvalid("h hostname", "lanrd://pair?h=myhost&p=9002" + tail);
    addInvalid("p zero", "lanrd://pair?h=192.168.1.5&p=0" + tail);
    addInvalid("p over 65535", "lanrd://pair?h=192.168.1.5&p=65536" + tail);
    addInvalid("p leading zero", "lanrd://pair?h=192.168.1.5&p=09002" + tail);
    addInvalid("p sign", "lanrd://pair?h=192.168.1.5&p=+9002" + tail);
    addInvalid("id uppercase",
               "lanrd://pair?h=192.168.1.5&p=9002&id=" + std::string(16, 'A') + "&t=" + k);
    addInvalid("id 14 chars", "lanrd://pair?h=192.168.1.5&p=9002&id=" + id.substr(2) + "&t=" + k);
    addInvalid("t padded", good + "=");
    addInvalid("t 31 bytes", "lanrd://pair?h=192.168.1.5&p=9002&id=" + id +
                                 "&t=" + p::base64UrlEncode(std::span(a.token).first(31)));
    addInvalid("t 33 bytes", "lanrd://pair?h=192.168.1.5&p=9002&id=" + id + "&t=" + k + "AA");
    addInvalid("t non-zero unused bits",
               "lanrd://pair?h=192.168.1.5&p=9002&id=" + id + "&t=" + k.substr(0, 42) + "9");
    addInvalid("t standard alphabet",
               "lanrd://pair?h=192.168.1.5&p=9002&id=" + id + "&t=" + std::string(42, '+') + "8");
    addInvalid("percent-encoded", "lanrd://pair?h=192.168.1.5&p=90%302" + tail);
    return {{"valid", valid}, {"invalid", invalid}};
}

std::map<std::string, std::string> generate() {
    const Handshake h = runHandshake();
    std::map<std::string, std::string> files;
    auto put = [&files](const std::string& name, const json& j) { files[name] = j.dump(2) + "\n"; };
    put("hkdf.json", hkdfVectors());
    put("handshake.json", handshakeVectors(h));
    put("control_messages.json", controlVectors(h));
    put("udp_plaintexts.json", udpPlaintextVectors());
    put("sealed_packets.json", sealedVectors(h));
    put("replay_window.json", replayVectors());
    put("pairing_uri.json", pairingUriVectors());
    put("pairing.json", pairingVectors());
    return files;
}

std::optional<std::string> readFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in)
        return std::nullopt;
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3 ||
        (std::string_view(argv[1]) != "write" && std::string_view(argv[1]) != "check")) {
        std::fputs("usage: gen_vectors (write | check) <dir>\n", stderr);
        return 2;
    }
    const std::string_view mode = argv[1];
    const std::filesystem::path dir = argv[2];
    const auto files = generate();

    if (mode == "write") {
        std::filesystem::create_directories(dir);
        for (const auto& [name, content] : files) {
            std::ofstream out(dir / name, std::ios::binary | std::ios::trunc);
            out << content;
            if (!out)
                die("cannot write " + (dir / name).string());
            std::printf("wrote %s\n", (dir / name).string().c_str());
        }
        return 0;
    }

    int stale = 0;
    for (const auto& [name, content] : files) {
        const auto existing = readFile(dir / name);
        if (!existing) {
            std::fprintf(stderr, "missing: %s\n", (dir / name).string().c_str());
            ++stale;
        } else if (*existing != content) {
            std::fprintf(stderr, "out of date: %s\n", (dir / name).string().c_str());
            ++stale;
        }
    }
    if (stale > 0) {
        std::fprintf(stderr,
                     "%d test-vector file(s) don't match this build. Regenerate with:\n"
                     "  gen_vectors write %s\n"
                     "and update the Kotlin implementation in the same commit (PLAN.md rule 5).\n",
                     stale, dir.string().c_str());
        return 1;
    }
    std::printf("all %zu test-vector files are up to date\n", files.size());
    return 0;
}
