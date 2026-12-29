#include "rtc/datachannel/delivery_inbox.h"

#include <algorithm>
#include <utility>

#include "common/logging.h"

DeliveryInbox::Taken DeliveryInbox::Take(const protocol::Delivery &delivery,
                                         const std::string &owner, const std::string &peer) {
    const auto number = delivery.number();
    if (delivery.session().empty()) {
        return {};
    }

    Taken taken;
    auto &confirm = taken.confirm.emplace();
    confirm.set_session(delivery.session());

    if (number == 0 && !sessions_.contains(delivery.session())) {
        Open(delivery.session(), owner);
    }
    auto it = sessions_.find(delivery.session());
    if (it == sessions_.end()) {
        confirm.set_unknown(true);
        return taken;
    }
    auto &session = it->second;
    if (session.owner != owner) {
        DEBUG_PRINT("Dropped a packet: its session belongs to someone else.");
        return {};
    }
    session.peer = peer;
    session.used_at = ++clock_;

    if (delivery.oldest() > session.last + 1) {
        session.last = delivery.oldest() - 1;
        session.held.erase(session.held.begin(), session.held.lower_bound(delivery.oldest()));
    }
    if (number > session.last && number <= session.last + kWindow) {
        session.held.try_emplace(number, delivery.packet());
    }
    taken.ready = Advance(session);

    confirm.set_number(session.last);
    for (const auto &[held, _] : session.held) {
        confirm.add_held(held);
    }
    return taken;
}

void DeliveryInbox::Forget(const std::string &owner) {
    std::erase_if(sessions_, [&owner](const auto &entry) {
        return entry.second.owner == owner;
    });
}

void DeliveryInbox::Leave(const std::string &peer) {
    size_t left = 0;
    for (auto &[_, session] : sessions_) {
        if (session.peer == peer) {
            session.peer.clear();
        }
        left += session.peer.empty();
    }
    for (; left > kMaxLeft; --left) {
        DropOldest();
    }
}

void DeliveryInbox::Open(const std::string &id, const std::string &owner) {
    if (sessions_.size() >= kMaxSessions) {
        DropOldest();
    }
    sessions_[id].owner = owner;
}

// Those that left go first.
void DeliveryInbox::DropOldest() {
    sessions_.erase(
        std::min_element(sessions_.begin(), sessions_.end(), [](const auto &a, const auto &b) {
            return std::pair(!a.second.peer.empty(), a.second.used_at) <
                   std::pair(!b.second.peer.empty(), b.second.used_at);
        }));
}

std::vector<protocol::Packet> DeliveryInbox::Advance(Session &session) {
    std::vector<protocol::Packet> ready;
    for (auto it = session.held.begin(); it != session.held.end() && it->first == session.last + 1;
         it = session.held.erase(it)) {
        session.last++;
        auto &packet = it->second;
        if (!packet.has_stream()) {
            ready.push_back(std::move(packet));
        } else if (auto body = session.assembler.Add(packet.stream()); !body.empty()) {
            ready.emplace_back().set_raw(std::move(body));
        }
    }
    return ready;
}
