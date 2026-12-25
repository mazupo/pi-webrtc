#include "rtc/datachannel/channel_framing.h"

#include <utility>

#include "proto/livekit_models.pb.h"

#include "common/logging.h"

namespace {

constexpr const char *kIpcTopic = "ipc_topic";
constexpr const char *kServerTopic = "mazupo";

} // namespace

std::string ChannelAudience::SetController(const std::string &controller) {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(controller_, controller);
}

std::string ChannelAudience::controller() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return controller_;
}

void ChannelAudience::SetIpcViewers(std::set<std::string> viewers) {
    std::lock_guard<std::mutex> lock(mutex_);
    ipc_viewers_ = std::move(viewers);
}

std::set<std::string> ChannelAudience::ipc_viewers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ipc_viewers_;
}

PlainFraming::PlainFraming(std::shared_ptr<ChannelAudience> audience)
    : audience_(std::move(audience)) {}

std::string PlainFraming::Encode(const uint8_t *data, size_t size, const std::string &to) {
    return std::string(reinterpret_cast<const char *>(data), size);
}

bool PlainFraming::Decode(const webrtc::DataBuffer &buffer, std::string *out,
                          std::string *remote_id) {
    out->assign(reinterpret_cast<const char *>(buffer.data.data<uint8_t>()), buffer.data.size());
    // Empty until the server names the controller. The SFU lets nobody else send.
    *remote_id = audience_->controller();
    return true;
}

LiveKitFraming::LiveKitFraming(std::shared_ptr<ChannelAudience> audience,
                               OnServerMessageFunc on_server_message)
    : audience_(std::move(audience)),
      on_server_message_(std::move(on_server_message)) {}

std::string LiveKitFraming::Encode(const uint8_t *data, size_t size, const std::string &to) {
    auto receivers = to.empty() ? audience_->ipc_viewers() : std::set<std::string>{to};
    // LiveKit would send it to everyone.
    if (receivers.empty()) {
        return {};
    }

    livekit::DataPacket packet;
    packet.mutable_destination_identities()->Add(receivers.begin(), receivers.end());
    auto *user = packet.mutable_user();
    user->set_payload(data, size);
    user->set_topic(kIpcTopic);

    std::string serialized;
    if (!packet.SerializeToString(&serialized)) {
        ERROR_PRINT("Failed to serialize LiveKit DataPacket");
        return {};
    }
    return serialized;
}

bool LiveKitFraming::Decode(const webrtc::DataBuffer &buffer, std::string *out,
                            std::string *remote_id) {
    livekit::DataPacket packet;
    if (!packet.ParseFromArray(buffer.data.data(), buffer.data.size())) {
        DEBUG_PRINT("Failed to parse LiveKit DataPacket");
        return false;
    }

    if (!packet.has_user()) {
        DEBUG_PRINT("Unknown LiveKit DataPacket type");
        return false;
    }

    const auto &user = packet.user();
    DEBUG_PRINT("Received USER packet: participant_identity=%s, topic=%s",
                packet.participant_identity().c_str(), user.topic().c_str());

    // LiveKit names the sender of every packet but the server's.
    if (packet.participant_identity().empty()) {
        if (user.topic() == kServerTopic && on_server_message_) {
            on_server_message_(user.payload());
        }
        return false;
    }
    if (packet.participant_identity() != audience_->controller()) {
        DEBUG_PRINT("Dropped a packet: its sender does not control the device.");
        return false;
    }

    *out = user.payload();
    *remote_id = packet.participant_identity();
    return true;
}
