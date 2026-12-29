#ifndef DELIVERY_INBOX_H_
#define DELIVERY_INBOX_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "proto/packet.pb.h"

#include "rtc/datachannel/stream_assembler.h"

// Gives out resent packets once and in order. Signaling thread only.
class DeliveryInbox {
  public:
    static constexpr uint64_t kWindow = 64;
    static constexpr size_t kMaxSessions = 64;
    static constexpr size_t kMaxLeft = 4;

    struct Taken {
        // A stream comes as one raw packet.
        std::vector<protocol::Packet> ready;
        std::optional<protocol::Confirm> confirm;
    };

    Taken Take(const protocol::Delivery &delivery, const std::string &owner,
               const std::string &peer);
    void Forget(const std::string &owner);
    // The client may come back on a new peer, so the last few sessions stay.
    void Leave(const std::string &peer);

  private:
    struct Session {
        std::string owner;
        // Empty once it left.
        std::string peer;
        // All up to this one are done.
        uint64_t last = 0;
        std::map<uint64_t, protocol::Packet> held;
        StreamAssembler assembler;
        uint64_t used_at = 0;
    };

    void Open(const std::string &id, const std::string &owner);
    void DropOldest();
    static std::vector<protocol::Packet> Advance(Session &session);

    std::map<std::string, Session> sessions_;
    uint64_t clock_ = 0;
};

#endif // DELIVERY_INBOX_H_
