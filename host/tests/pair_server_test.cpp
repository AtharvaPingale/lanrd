// D-068: the pairing exchange. The host side (runHostPairing) against the real client side
// (runClientPairing) over an in-memory connection, and against hand-written clients for the
// ways it must refuse.

#include "pair_server.h"

#include <future>
#include <thread>
#include <variant>

#include <gtest/gtest.h>

#include "lanrd/pair_client.h"
#include "lanrd/wire.h"

#include "control_test_client.h"
#include "memory_transport.h"

namespace {

using namespace lanrd;
using namespace std::chrono_literals;
using host::PairOutcome;
using pairing::ClientPairStatus;

crypto::Secret32 token(std::uint8_t b = 0x20) {
    return host::test::secretOf(b);
}

class FakeApprover final : public host::PairApprover {
public:
    bool approve(const std::string& name, const std::string& code, std::chrono::seconds) override {
        ++asked;
        seenName = name;
        seenCode = code;
        return answer;
    }
    bool answer = true;
    int asked = 0;
    std::string seenName;
    std::string seenCode;
};

// The client's end of an in-memory connection as a ByteStream.
class TransportStream final : public pairing::ByteStream {
public:
    explicit TransportStream(host::Transport& t) : t_(t) {}
    bool writeAll(std::span<const std::uint8_t> bytes) override { return t_.writeAll(bytes); }
    bool readExact(std::span<std::uint8_t> out, std::chrono::milliseconds timeout) override {
        return t_.readExact(out, host::Transport::Clock::now() + timeout) ==
               host::Transport::ReadStatus::Ok;
    }

private:
    host::Transport& t_;
};

struct Exchange {
    host::PairExchangeResult hostResult;
    pairing::ClientPairResult clientResult;
    std::string codeSeenByClient;
    std::vector<host::PairedDevice> stored;
};

// Runs both sides to the end.
Exchange run(FakeApprover& approver, const crypto::Secret32& hostToken,
             const crypto::Secret32& clientToken, bool storeSucceeds = true) {
    auto [hostSide, clientSide] = host::test::transportPair();
    Exchange e;
    auto hostDone = std::async(std::launch::async, [&] {
        e.hostResult = host::runHostPairing(*hostSide, hostToken, 9002, approver,
                                            [&](const host::PairedDevice& d) {
                                                if (storeSucceeds) {
                                                    e.stored.push_back(d);
                                                }
                                                return storeSucceeds;
                                            });
        hostSide->shutdown();  // The server closes the connection when it is done.
    });
    TransportStream stream(*clientSide);
    e.clientResult =
        pairing::runClientPairing(stream, clientToken, "Example Phone 01",
                                  [&](const std::string& code) { e.codeSeenByClient = code; });
    hostDone.get();
    return e;
}

TEST(PairServer, AnApprovedPhoneGetsItsOwnSecretAndBothSidesSeeTheSameCode) {
    FakeApprover approver;
    const Exchange e = run(approver, token(), token());
    ASSERT_EQ(e.hostResult.outcome, PairOutcome::Approved) << e.hostResult.detail;
    ASSERT_EQ(e.clientResult.status, ClientPairStatus::Approved) << e.clientResult.error;
    ASSERT_EQ(e.stored.size(), 1u);

    EXPECT_EQ(approver.asked, 1);
    EXPECT_EQ(approver.seenName, "Example Phone 01");
    ASSERT_EQ(approver.seenCode.size(), 6u);
    EXPECT_EQ(approver.seenCode, e.codeSeenByClient);
    EXPECT_EQ(e.hostResult.code, approver.seenCode);

    // What the phone holds is what the host stored, and the QR token is not the secret.
    EXPECT_EQ(e.clientResult.deviceId, e.stored[0].id);
    EXPECT_EQ(e.clientResult.secret, e.stored[0].secret);
    EXPECT_EQ(e.clientResult.controlPort, 9002);
    EXPECT_NE(e.clientResult.secret, token());
    EXPECT_EQ(e.stored[0].name, "Example Phone 01");
}

TEST(PairServer, EachPairingGetsADifferentCodeAndSecret) {
    FakeApprover a;
    FakeApprover b;
    const Exchange first = run(a, token(), token());
    const Exchange second = run(b, token(), token());
    ASSERT_EQ(first.clientResult.status, ClientPairStatus::Approved);
    ASSERT_EQ(second.clientResult.status, ClientPairStatus::Approved);
    EXPECT_NE(first.clientResult.secret, second.clientResult.secret);
    EXPECT_NE(first.clientResult.deviceId, second.clientResult.deviceId);
    EXPECT_NE(a.seenCode, b.seenCode);  // 1 in a million to collide.
}

TEST(PairServer, ADeniedPhoneGetsNothingAndNothingIsStored) {
    FakeApprover approver;
    approver.answer = false;
    const Exchange e = run(approver, token(), token());
    EXPECT_EQ(e.hostResult.outcome, PairOutcome::Denied);
    EXPECT_EQ(e.clientResult.status, ClientPairStatus::Denied);
    EXPECT_TRUE(e.stored.empty());
    // The phone still saw the code, so the user can tell which request was refused.
    EXPECT_EQ(e.codeSeenByClient, approver.seenCode);
    crypto::Secret32 zero{};
    EXPECT_EQ(e.clientResult.secret, zero);
}

TEST(PairServer, AWrongTokenNeverReachesTheUser) {
    FakeApprover approver;
    const Exchange e = run(approver, token(0x20), token(0x21));
    EXPECT_EQ(e.hostResult.outcome, PairOutcome::BadRequest);
    EXPECT_EQ(approver.asked, 0);
    EXPECT_TRUE(e.stored.empty());
    EXPECT_EQ(e.clientResult.status, ClientPairStatus::Failed);
}

TEST(PairServer, AFailedSaveTellsThePhoneNo) {
    FakeApprover approver;
    const Exchange e = run(approver, token(), token(), /*storeSucceeds=*/false);
    EXPECT_EQ(e.hostResult.outcome, PairOutcome::StoreFailed);
    EXPECT_EQ(e.clientResult.status, ClientPairStatus::Denied);
}

// A client written by hand, to send what the real one never would.
class ScriptedClient {
public:
    ScriptedClient() {
        auto [h, c] = host::test::transportPair();
        hostSide = std::move(h);
        client = std::make_unique<host::test::TestClient>(std::move(c), token());
    }

    wire::PairRequest request(const crypto::EphemeralKey& key, const wire::Bytes16& nc,
                              const crypto::Secret32& tok = token()) {
        wire::PairRequest r;
        r.commit = *crypto::pairCommit(key.publicKey(), nc);
        r.tokenProof = *crypto::pairRequestProof(tok, kProtocolVersion, r.commit,
                                                 std::span<const std::uint8_t>{});
        return r;  // An empty device name.
    }

    host::PairExchangeResult runHost(FakeApprover& approver) {
        return host::runHostPairing(*hostSide, token(), 9002, approver,
                                    [](const host::PairedDevice&) { return true; });
    }

    std::unique_ptr<host::test::MemoryTransport> hostSide;
    std::unique_ptr<host::test::TestClient> client;
};

TEST(PairServer, AKeyThatIsNotWhatTheClientCommittedToIsRefused) {
    ScriptedClient s;
    FakeApprover approver;
    auto key = crypto::EphemeralKey::generate();
    auto other = crypto::EphemeralKey::generate();
    wire::Bytes16 nc{};
    nc.fill(7);
    s.client->sendPlain(s.request(*key, nc));
    auto result = std::async(std::launch::async, [&] { return s.runHost(approver); });
    const auto hostKey = s.client->readPlain();
    ASSERT_TRUE(hostKey && std::holds_alternative<wire::PairHostKey>(*hostKey));
    // Reveal a different key than the one in the commitment: a man in the middle choosing a key
    // after seeing the host's.
    s.client->sendPlain(wire::PairReveal{other->publicKey(), nc});
    EXPECT_EQ(result.get().outcome, PairOutcome::BadRequest);
    EXPECT_EQ(approver.asked, 0);
}

TEST(PairServer, ARevealThatIsNotAPointOnTheCurveIsRefused) {
    ScriptedClient s;
    FakeApprover approver;
    auto key = crypto::EphemeralKey::generate();
    wire::Bytes16 nc{};
    // Commit to a bogus key, then reveal it: the commitment matches, the point is invalid.
    crypto::PairPublicKey bogus{};
    bogus.fill(0x11);
    bogus[0] = 0x04;
    wire::PairRequest r;
    r.commit = *crypto::pairCommit(bogus, nc);
    r.tokenProof = *crypto::pairRequestProof(token(), kProtocolVersion, r.commit,
                                             std::span<const std::uint8_t>{});
    s.client->sendPlain(r);
    auto result = std::async(std::launch::async, [&] { return s.runHost(approver); });
    ASSERT_TRUE(s.client->readPlain());
    s.client->sendPlain(wire::PairReveal{bogus, nc});
    EXPECT_EQ(result.get().outcome, PairOutcome::BadRequest);
    EXPECT_EQ(approver.asked, 0);
}

TEST(PairServer, AnotherProtocolVersionGetsAnError) {
    ScriptedClient s;
    FakeApprover approver;
    wire::PairRequest r;
    r.version = 1;
    s.client->sendPlain(r);
    auto result = std::async(std::launch::async, [&] { return s.runHost(approver); });
    const auto answer = s.client->readPlain();
    ASSERT_TRUE(answer && std::holds_alternative<wire::Error>(*answer));
    EXPECT_EQ(std::get<wire::Error>(*answer).code,
              static_cast<std::uint16_t>(wire::ErrorCode::VersionMismatch));
    EXPECT_EQ(result.get().outcome, PairOutcome::BadRequest);
}

TEST(PairServer, AnythingButAPairRequestFirstIsRefused) {
    ScriptedClient s;
    FakeApprover approver;
    s.client->sendPlain(wire::Hello{});  // A normal handshake on the pairing connection.
    EXPECT_EQ(s.runHost(approver).outcome, PairOutcome::BadRequest);
    EXPECT_EQ(approver.asked, 0);
}

TEST(PairServer, TheClientRefusesAHostThatDoesNotKnowTheToken) {
    auto [hostSide, clientSide] = host::test::transportPair();
    // A "host" that answers every request with a key and a made-up proof.
    host::test::TestClient fake(std::move(hostSide), token());
    auto hostKey = crypto::EphemeralKey::generate();
    auto answer = std::async(std::launch::async, [&] {
        if (fake.readPlain()) {
            wire::PairHostKey m;
            m.hostKey = hostKey->publicKey();
            m.hostProof.fill(0x33);
            fake.sendPlain(m);
        }
    });
    TransportStream stream(*clientSide);
    const auto r = pairing::runClientPairing(stream, token(), "phone", {});
    answer.get();
    EXPECT_EQ(r.status, ClientPairStatus::HostNotRecognized);
}

TEST(PairServer, NamesAreMadePrintable) {
    EXPECT_EQ(host::printableName("Test Phone"), "Test Phone");
    EXPECT_EQ(host::printableName("a\nb\x1b[31mc\x7f"), "a?b?[31mc?");
    EXPECT_EQ(host::printableName(std::string(100, 'x')).size(), 40u);
    EXPECT_EQ(host::printableName("Ren\xC3\xA9's phone"), "Ren\xC3\xA9's phone");
    EXPECT_EQ(host::printableName("bad\x80utf"), "bad?utf");
    EXPECT_EQ(host::printableName(""), "");
}

}  // namespace
