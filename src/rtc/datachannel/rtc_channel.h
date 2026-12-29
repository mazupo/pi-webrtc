#ifndef RTC_CHANNEL_H_
#define RTC_CHANNEL_H_

#include <atomic>
#include <cstdint>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "proto/packet.pb.h"
#include <api/data_channel_interface.h>

#include "rtc/datachannel/channel_framing.h"
#include "rtc/datachannel/send_scheduler.h"

// What a data channel is *for*. Label, stream id and SCTP options belong to the role;
// how a channel is opened and framed does not -- that varies by backend, applied by
// RtcPeer.
enum class ChannelRole {
    // IPC, udp-like. Unordered and un-retransmitted: late is as good as lost.
    Lossy,
    // Requests, answers and IPC, tcp-like.
    Reliable,
    // Answers for the Cloudflare controller, the only viewer that pulls it.
    Reply,
};

// `_lossy` and `_reliable` are LiveKit's reserved labels, hence the underscores.
constexpr std::string_view RoleLabel(ChannelRole role) {
    switch (role) {
        case ChannelRole::Lossy:
            return "_lossy";
        case ChannelRole::Reliable:
            return "_reliable";
        case ChannelRole::Reply:
            return "reply";
    }
    return "unknown";
}

constexpr std::optional<ChannelRole> RoleFromLabel(std::string_view label) {
    for (auto role : {ChannelRole::Lossy, ChannelRole::Reliable, ChannelRole::Reply}) {
        if (RoleLabel(role) == label) {
            return role;
        }
    }
    return std::nullopt;
}

// Default SCTP stream id of a role, used when the channel is negotiated out-of-band and
// nothing supplies one. Lossy and Reliable keep their old ids for older clients.
constexpr int RoleId(ChannelRole role) {
    switch (role) {
        case ChannelRole::Lossy:
            return 2;
        case ChannelRole::Reliable:
            return 3;
        case ChannelRole::Reply:
            return 4;
    }
    return -1;
}

// The SCTP options a role needs. Whether it is also pre-negotiated depends on the
// backend, and RtcPeer applies that.
webrtc::DataChannelInit RoleInit(ChannelRole role);

// Bulk content is split at this size before being wrapped in a Stream.Chunk. LiveKit passes
// packets of up to 64 KB, with the framing and who gets them.
inline constexpr size_t kStreamChunkSize = 14 * 1024;

// What every data channel shares: framing, stream writing, and sending through the peer's
// scheduler, which never blocks the caller. Requests and deliveries go to `on_request`,
// other packets to OnPacket().
class RtcChannel : public webrtc::DataChannelObserver,
                   public SendSink {
  public:
    using RequestFunc =
        std::function<void(const protocol::Packet &packet, const std::string &remote_id)>;

    RtcChannel(ChannelRole role, webrtc::scoped_refptr<webrtc::DataChannelInterface> data_channel,
               std::unique_ptr<ChannelFraming> framing, std::shared_ptr<SendScheduler> scheduler,
               RequestFunc on_request = nullptr);
    virtual ~RtcChannel();

    RtcChannel(const RtcChannel &) = delete;
    RtcChannel &operator=(const RtcChannel &) = delete;

    ChannelRole role() const { return role_; }
    std::string id() const { return id_; }
    std::string label() const { return label_; }
    bool IsOpen() const final;
    // Bytes of answers (not IPC) still waiting to be written.
    uint64_t Queued() const;
    void DropQueued();

    void Terminate();

    // `to` is the one client to send to, if the backend can.
    void Send(const protocol::Packet &packet, const std::string &to = "");
    // Sends a body as one Stream: header, chunks and trailer.
    void SendStream(const std::string &request_id, const std::string &mime_type,
                    const uint8_t *data, size_t size, const std::string &to = "");
    // `length` bytes of `file` from `offset`, or up to its end.
    void SendStream(const std::string &request_id, const std::string &mime_type,
                    std::ifstream &file, uint64_t offset, uint64_t length,
                    const std::string &to = "");
    // An empty stream that ends with `reason`: the request failed.
    void FailStream(const std::string &request_id, const std::string &reason,
                    const std::string &to = "");

    // webrtc::DataChannelObserver
    void OnStateChange() override;
    void OnMessage(const webrtc::DataBuffer &buffer) override;
    void OnBufferedAmountChange(uint64_t sent_data_size) override;

    // Skips the scheduler, where file data may hold it up.
    void SendNow(const protocol::Packet &packet, const std::string &to);

    // Ignores it by default.
    virtual void OnPacket(const protocol::Packet &packet, const std::string &remote_id);

  protected:
    webrtc::scoped_refptr<webrtc::DataChannelInterface> data_channel;

  private:
    // SendSink
    void Write(const std::string &bytes) final;
    void SetState(webrtc::DataChannelInterface::DataState state);
    // Ready for the wire, or empty if it cannot go.
    std::string Frame(const protocol::Packet &packet, const std::string &to);
    void Enqueue(const protocol::Packet &packet, SendPriority priority, const std::string &to,
                 const std::string &stream_id = "");
    std::string SendStreamHeader(const std::string &request_id, const std::string &mime_type,
                                 uint64_t total_length, uint64_t file_size, const std::string &to);
    void SendStreamChunk(SendPriority priority, const std::string &stream_id, size_t offset,
                         const char *data, size_t size, const std::string &to);
    void SendStreamTrailer(SendPriority priority, const std::string &stream_id,
                           const std::string &reason, const std::string &to);

    ChannelRole role_;
    std::string id_;
    std::string label_;
    std::unique_ptr<ChannelFraming> framing_;
    std::shared_ptr<SendScheduler> scheduler_;
    const RequestFunc on_request_;
    std::atomic<bool> is_opened_{false};
    std::atomic<bool> is_closed_{false};
};

#endif // RTC_CHANNEL_H_
