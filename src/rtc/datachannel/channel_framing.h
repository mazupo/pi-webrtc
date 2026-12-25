#ifndef CHANNEL_FRAMING_H_
#define CHANNEL_FRAMING_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include <api/data_channel_interface.h>

// Who a peer's channels talk to. Several threads use it.
class ChannelAudience {
  public:
    // Who sends to the device. Returns the one before.
    std::string SetController(const std::string &controller);
    std::string controller() const;
    void SetIpcViewers(std::set<std::string> viewers);
    std::set<std::string> ipc_viewers() const;

  private:
    mutable std::mutex mutex_;
    std::string controller_;
    std::set<std::string> ipc_viewers_;
};

// How a payload is wrapped for the wire.
class ChannelFraming {
  public:
    virtual ~ChannelFraming() = default;

    // Returns the bytes to put on the wire, or an empty string to drop the message. `to` is
    // the one client to send to, if the backend can.
    virtual std::string Encode(const uint8_t *data, size_t size, const std::string &to) = 0;
    // Returns false when the buffer holds nothing this channel should act on.
    // `remote_id` is who sent it.
    virtual bool Decode(const webrtc::DataBuffer &buffer, std::string *out,
                        std::string *remote_id) = 0;
};

// Payload goes on the wire as-is. Only the controller can send on this channel.
class PlainFraming : public ChannelFraming {
  public:
    static std::unique_ptr<ChannelFraming> Create(std::shared_ptr<ChannelAudience> audience) {
        return std::make_unique<PlainFraming>(std::move(audience));
    }

    explicit PlainFraming(std::shared_ptr<ChannelAudience> audience);

    std::string Encode(const uint8_t *data, size_t size, const std::string &to) override;
    bool Decode(const webrtc::DataBuffer &buffer, std::string *out,
                std::string *remote_id) override;

  private:
    std::shared_ptr<ChannelAudience> audience_;
};

// Payload rides inside a LiveKit `DataPacket.user` envelope. LiveKit lets everyone in the room
// send and receive, so this takes data from the controller only, and names who gets it.
class LiveKitFraming : public ChannelFraming {
  public:
    using OnServerMessageFunc = std::function<void(const std::string &text)>;

    static std::unique_ptr<ChannelFraming> Create(std::shared_ptr<ChannelAudience> audience,
                                                  OnServerMessageFunc on_server_message) {
        return std::make_unique<LiveKitFraming>(std::move(audience), std::move(on_server_message));
    }

    LiveKitFraming(std::shared_ptr<ChannelAudience> audience,
                   OnServerMessageFunc on_server_message);

    std::string Encode(const uint8_t *data, size_t size, const std::string &to) override;
    bool Decode(const webrtc::DataBuffer &buffer, std::string *out,
                std::string *remote_id) override;

  private:
    std::shared_ptr<ChannelAudience> audience_;
    OnServerMessageFunc on_server_message_;
};

#endif // CHANNEL_FRAMING_H_
