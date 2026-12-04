#pragma once

// Host discovery (DECISIONS.md D-066): the host announces itself on the local network as a
// DNS-SD service `_lanrd._tcp` (multicast DNS), so the phone can find the PC it is paired with
// even after the PC's IP address changed. The announcement holds only the host id and the
// control port: nothing secret, and nothing is trusted from it, because the handshake still
// proves that the host knows the pairing secret.
//
//   instance  lanrd-<16 hex chars of the host id>._lanrd._tcp.local
//   host      <computer name>.local   (its addresses are added by Windows)
//   port      the control port
//   TXT       id=<16 hex chars>  v=<protocol version>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "lanrd/pairing_uri.h"

namespace lanrd::host {

struct ServiceAnnouncement {
    std::wstring instance;  // "lanrd-<id>._lanrd._tcp.local"
    std::wstring host;      // "<computer name>.local"
    std::uint16_t port = 0;
    std::vector<std::pair<std::wstring, std::wstring>> txt;
};

// What the announcement for this host looks like. `computerName` is the DNS host name.
ServiceAnnouncement makeAnnouncement(const pairing::HostId& hostId, std::uint16_t controlPort,
                                     const std::wstring& computerName);

// Registers and removes a service. WinDnsSd implements it with the Windows DNS-SD API; tests
// use a fake.
class DnsSdApi {
public:
    virtual ~DnsSdApi() = default;
    virtual bool registerService(const ServiceAnnouncement& service, std::wstring& error) = 0;
    virtual void unregisterService() = 0;
};

class WinDnsSd final : public DnsSdApi {
public:
    WinDnsSd();
    ~WinDnsSd() override;
    bool registerService(const ServiceAnnouncement& service, std::wstring& error) override;
    void unregisterService() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Announces for as long as it lives. Failure is not fatal: the host works without it, and the
// phone falls back to the address it was paired with.
class Discovery {
public:
    Discovery(DnsSdApi& api, const pairing::HostId& hostId, std::uint16_t controlPort,
              const std::wstring& computerName);
    ~Discovery();
    Discovery(const Discovery&) = delete;
    Discovery& operator=(const Discovery&) = delete;

    bool start(std::wstring& error);

private:
    DnsSdApi& api_;
    ServiceAnnouncement service_;
    bool registered_ = false;
};

// This PC's DNS host name, or "lanrd-host" if it can't be read.
std::wstring localComputerName();

}  // namespace lanrd::host
