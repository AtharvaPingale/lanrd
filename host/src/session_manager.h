#pragma once

// SessionManager (PLAN.md 6.1.6): the owner of every Connection. It turns their callbacks
// into StreamController events, so session installation, replacement and teardown happen on
// the encoder-supervisor thread, in order with every other stream request. It also keeps the
// latest CLIENT_STATS for the stats log. MOUSE_BUTTON, KEY, TEXT and RELEASE_ALL go to the
// InputInjector, but only from the active session's connection (PLAN.md 7.1).

#include <mutex>
#include <optional>

#include "connection.h"
#include "input_injector.h"
#include "stream_controller.h"

namespace lanrd::host {

class SessionManager final : public ConnectionOwner {
public:
    // `injector` may be null (tests that don't care about input).
    SessionManager(StreamController& controller, InputInjector* injector)
        : controller_(controller), injector_(injector) {}

    void onAuthenticated(const std::shared_ptr<Connection>& connection,
                         const AuthenticatedInfo& info) override;
    void onControl(const std::shared_ptr<Connection>& connection,
                   const wire::ControlMessage& message) override;
    void onClosed(const std::shared_ptr<Connection>& connection, CloseReason reason) override;

    std::optional<wire::ClientStats> latestClientStats() const;

private:
    StreamController& controller_;
    InputInjector* injector_;
    mutable std::mutex mutex_;
    std::optional<wire::ClientStats> clientStats_;  // Guarded by mutex_.
};

}  // namespace lanrd::host
