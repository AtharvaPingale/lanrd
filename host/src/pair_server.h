#pragma once

// The host side of one pairing exchange (protocol/PROTOCOL.md section 7, D-068), on a connection
// the caller has accepted. It proves the phone knows the QR token, exchanges keys, derives the
// six-digit code (not shown, D-069), asks `approver` whether the user at the PC accepts the phone,
// and only then creates the phone's own secret, stores it and sends it, sealed.

#include <chrono>
#include <functional>
#include <string>

#include "lanrd/crypto.h"

#include "device_store.h"
#include "transport.h"

namespace lanrd::host {

// The user's decision. `deviceName` was chosen by the phone and has been made printable.
class PairApprover {
public:
    virtual ~PairApprover() = default;
    // Blocks until the user answers or `timeout` passes (then false).
    virtual bool approve(const std::string& deviceName, const std::string& code,
                         std::chrono::seconds timeout) = 0;
};

enum class PairOutcome {
    Approved,     // `device` was stored and sent.
    Denied,       // The user said no (or did not answer in time); the phone was told.
    BadRequest,   // Not a pairing request, a wrong token proof, or a broken exchange. Nothing
                  // reached the user, so the token can still be used by the real phone.
    StoreFailed,  // The user approved but the phone could not be saved; the phone was told no.
};

struct PairExchangeResult {
    PairOutcome outcome = PairOutcome::BadRequest;
    std::string deviceName;  // Printable version of the phone's name.
    std::string code;        // The six digits, once known.
    std::string detail;      // For the log: why a BadRequest or StoreFailed happened.
};

// `store` saves the new phone and returns false if it can't; it runs before the phone is told.
PairExchangeResult runHostPairing(Transport& transport, const crypto::Secret32& token,
                                  std::uint16_t controlPort, PairApprover& approver,
                                  const std::function<bool(const PairedDevice&)>& store);

// A phone-chosen name made safe to print: control characters become '?', and at most 40
// characters are kept.
std::string printableName(const std::string& name);

}  // namespace lanrd::host
