#pragma once

// One client session of lanrd-test-client: the TCP control channel (handshake, sealed
// messages, PING, CLIENT_STATS, RESTART_ENCODER), the UDP video socket (check -> open ->
// commit), and a FrameAssembler that writes emitted frames to the output file and sends NACKs.
// Single-threaded: the main loop calls step() whenever a socket may be readable.

#include <winsock2.h>

#include <cstdint>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "lanrd/crypto.h"
#include "lanrd/frame_assembler.h"
#include "lanrd/pairing_uri.h"
#include "lanrd/replay_window.h"
#include "lanrd/wire.h"

#include "credentials.h"
#include "drop_sim.h"
#include "net.h"
#include "options.h"

namespace lanrd::testclient {

struct EpochRecord {
    std::uint8_t epoch = 0;
    std::uint32_t firstFrameId = 0;
    std::uint16_t width = 0;
    std::uint16_t height = 0;
    std::uint8_t fps = 0;
    bool firstEmittedChecked = false;
    bool firstEmittedOk = false;          // The first emitted frame was first_frame_id, a keyframe.
    std::uint64_t frameIdViolations = 0;  // Packets with frame_id older than first_frame_id.
};

struct SessionCounters {
    std::uint64_t datagrams = 0;
    std::uint64_t malformed = 0;
    std::uint64_t otherEpoch = 0;
    std::uint64_t aeadFailures = 0;  // Video and control.
    std::uint64_t replayed = 0;
    std::uint64_t nacksSent = 0;
    std::uint64_t restartsSent = 0;
    std::uint64_t portUnreachable = 0;  // WSAECONNRESET on the video socket.
    std::vector<std::uint16_t> hostErrors;
    std::uint64_t minRttUs = 0;
    std::uint64_t lostByReason[5] = {};  // Indexed by LossReason.
};

class Session final : public AssemblerOutput {
public:
    Session(std::string name, const Credentials& credentials, const Options& options,
            DropSimulator& drops);
    ~Session() override = default;

    // Binds the UDP socket, connects TCP and completes the handshake (blocking, up to
    // HANDSHAKE_TIMEOUT). False with `error` on any failure.
    bool open(std::string& error);

    // Reads whatever is waiting on both sockets, then runs the assembler tick and timers.
    void step(std::uint64_t nowUs);

    // Sockets to wait on (only those still open).
    void pollFds(std::vector<WSAPOLLFD>& fds) const;

    void sendRestart();
    void sendStop();
    // INPUT over UDP (K_input), and RELEASE_ALL over TCP (--input-test).
    void sendMouseAbs(std::uint16_t x, std::uint16_t y);
    void sendReleaseAll();
    bool streaming() const { return framesWritten_ > 0 || assembler_.stats().framesEmitted > 0; }
    void closeUdp();  // --abrupt-reconnect: stop receiving video without telling the host.
    void setWriter(std::ofstream* out) { out_ = out; }

    bool closed() const { return closed_; }
    const std::string& closeReason() const { return closeReason_; }
    const std::string& name() const { return name_; }
    const std::vector<EpochRecord>& epochs() const { return epochs_; }
    const AssemblerStats& assemblerStats() const { return assembler_.stats(); }
    const SessionCounters& counters() const { return counters_; }
    // (epoch, frame_id) of every frame that got a WHOLE_FRAME NACK.
    const std::set<std::pair<std::uint8_t, std::uint32_t>>& wholeFrameNacked() const {
        return wholeFrameNacked_;
    }
    std::uint64_t framesWritten() const { return framesWritten_; }

    // AssemblerOutput
    EmitResult tryQueueFrame(std::uint32_t frameId, bool keyframe,
                             std::span<const std::uint8_t> annexB,
                             std::uint64_t completeUs) override;
    void sendNack(const wire::Nack& nack) override;
    void onAwaitingEpoch(std::uint8_t epoch) override;
    void onFrameLost(std::uint32_t frameId, LossReason reason) override;

private:
    bool handshake(std::string& error);
    std::optional<std::vector<std::uint8_t>> takeFrame(std::array<std::uint8_t, 4>& prefix,
                                                       bool& bad);
    std::optional<std::vector<std::uint8_t>> waitFrame(std::uint64_t deadlineUs,
                                                       std::array<std::uint8_t, 4>& prefix);
    bool pumpTcp();
    bool sendMessage(const wire::ControlMessage& m);
    void readControl(std::uint64_t nowUs);
    void handleControl(const wire::ControlMessage& m, std::uint64_t nowUs);
    void readVideo(std::uint64_t nowUs);
    void close(std::string reason);

    std::string name_;
    Credentials uri_;
    const Options& options_;
    DropSimulator& drops_;
    std::ofstream* out_ = nullptr;

    net::UniqueSocket tcp_;
    net::UniqueSocket udp_;
    bool udpConnected_ = false;
    bool closed_ = false;
    std::string closeReason_;
    std::vector<std::uint8_t> rx_;

    std::optional<crypto::SessionKeys> keys_;
    std::optional<crypto::AeadChannel> ctrlSealer_;
    std::optional<crypto::AeadChannel> ctrlOpener_;
    std::optional<crypto::AeadChannel> videoOpener_;
    std::optional<crypto::AeadChannel> nackSealer_;
    std::optional<crypto::AeadChannel> inputSealer_;
    std::uint64_t inputCounter_ = 0;
    std::uint64_t ctrlSendCounter_ = 0;
    std::uint64_t ctrlRecvCounter_ = 0;
    std::uint64_t nackCounter_ = 0;
    ReplayWindow videoWindow_;

    FrameAssembler assembler_;
    bool configured_ = false;
    std::uint8_t epoch_ = 0;
    std::vector<EpochRecord> epochs_;
    bool awaiting_ = false;

    std::uint64_t lastControlUs_ = 0;
    std::uint64_t nextPingUs_ = 0;
    std::uint64_t nextStatsUs_ = 0;
    std::uint64_t lastRestartUs_ = 0;
    std::uint32_t pingId_ = 0;
    std::vector<std::uint64_t> rtts_;  // The last 10.

    std::vector<std::uint8_t> datagram_;
    std::vector<std::uint8_t> plain_;
    std::uint64_t framesWritten_ = 0;
    SessionCounters counters_;
    std::set<std::pair<std::uint8_t, std::uint32_t>> wholeFrameNacked_;
};

}  // namespace lanrd::testclient
