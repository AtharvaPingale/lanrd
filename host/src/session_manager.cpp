#include "session_manager.h"

namespace lanrd::host {

void SessionManager::onAuthenticated(const std::shared_ptr<Connection>& connection,
                                     const AuthenticatedInfo& info) {
    controller_.post(event::SessionAuthenticated{connection, info});
}

void SessionManager::onControl(const std::shared_ptr<Connection>& connection,
                               const wire::ControlMessage& message) {
    if (const auto* start = std::get_if<wire::Start>(&message)) {
        controller_.post(event::Start{connection, start->epoch});
    } else if (const auto* restart = std::get_if<wire::RestartEncoder>(&message)) {
        controller_.post(event::RestartEncoder{connection, restart->epoch});
    } else if (const auto* stats = std::get_if<wire::ClientStats>(&message)) {
        std::lock_guard lock(mutex_);
        clientStats_ = *stats;
    } else if (injector_ != nullptr && controller_.isActiveLink(connection.get())) {
        // Input, only from the active session: a replaced connection's last messages are dropped.
        if (const auto* b = std::get_if<wire::MouseButton>(&message)) {
            injector_->button(b->button, b->down != 0, b->x, b->y);
        } else if (const auto* k = std::get_if<wire::Key>(&message)) {
            injector_->key(k->vk, k->scan, (k->flags & wire::kKeyFlagDown) != 0,
                           (k->flags & wire::kKeyFlagExtended) != 0);
        } else if (const auto* t = std::get_if<wire::Text>(&message)) {
            injector_->text(t->utf8);
        } else if (std::holds_alternative<wire::ReleaseAll>(message)) {
            injector_->releaseAll();
        }
    }
}

void SessionManager::onClosed(const std::shared_ptr<Connection>& connection, CloseReason reason) {
    controller_.post(event::LinkClosed{connection, reason});
}

std::optional<wire::ClientStats> SessionManager::latestClientStats() const {
    std::lock_guard lock(mutex_);
    return clientStats_;
}

}  // namespace lanrd::host
