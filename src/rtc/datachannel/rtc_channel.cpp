#include "rtc/datachannel/rtc_channel.h"

#include <algorithm>

#include <rtc_base/crypto_random.h>

#include "common/logging.h"

namespace {

// Answers go Low; IPC streams stay in order with the other IPC.
SendPriority StreamPriority(const std::string &request_id) {
    return request_id.empty() ? SendPriority::Medium : SendPriority::Low;
}

} // namespace

webrtc::DataChannelInit RoleInit(ChannelRole role) {
    webrtc::DataChannelInit init;
    switch (role) {
        case ChannelRole::Reliable:
        case ChannelRole::Reply:
            init.ordered = true;
            break;
        case ChannelRole::Lossy:
            init.ordered = false;
            init.maxRetransmits = 0;
            break;
    }

    return init;
}

RtcChannel::RtcChannel(ChannelRole role,
                       webrtc::scoped_refptr<webrtc::DataChannelInterface> data_channel,
                       std::unique_ptr<ChannelFraming> framing,
                       std::shared_ptr<SendScheduler> scheduler, RequestFunc on_request)
    : data_channel(data_channel),
      role_(role),
      id_(webrtc::CreateRandomUuid()),
      label_(data_channel->label()),
      framing_(std::move(framing)),
      scheduler_(std::move(scheduler)),
      on_request_(std::move(on_request)) {
    data_channel->RegisterObserver(this);
    // OnStateChange only reports changes.
    SetState(data_channel->state());
    scheduler_->AddSink(this);
}

RtcChannel::~RtcChannel() {
    // In case Terminate did not run.
    scheduler_->RemoveSink(this);
    DEBUG_PRINT("datachannel (%s) is released!", label_.c_str());
}

bool RtcChannel::IsOpen() const { return is_opened_ && !is_closed_; }

uint64_t RtcChannel::Queued() const { return scheduler_->Queued(this); }

void RtcChannel::DropQueued() { scheduler_->DropQueued(this); }

// Once closed, it stays closed.
void RtcChannel::SetState(webrtc::DataChannelInterface::DataState state) {
    if (state == webrtc::DataChannelInterface::kOpen) {
        is_opened_ = true;
    } else if (state != webrtc::DataChannelInterface::kConnecting) {
        is_closed_ = true;
    }
}

// Does not block: SendAsync() only posts.
void RtcChannel::Write(const std::string &bytes) {
    webrtc::CopyOnWriteBuffer buffer(bytes.data(), bytes.size());
    data_channel->SendAsync(webrtc::DataBuffer(buffer, true), nullptr);
}

void RtcChannel::OnStateChange() {
    // On the signaling thread, so state() does not block.
    auto state = data_channel->state();
    DEBUG_PRINT("[%s] OnStateChange => %s", label_.c_str(),
                webrtc::DataChannelInterface::DataStateString(state));
    SetState(state);
    // Its count must not hold back the other channels.
    if (state == webrtc::DataChannelInterface::kClosing ||
        state == webrtc::DataChannelInterface::kClosed) {
        scheduler_->RemoveSink(this);
    }
}

void RtcChannel::OnBufferedAmountChange(uint64_t sent_data_size) {
    scheduler_->OnSent(this, sent_data_size);
}

void RtcChannel::Terminate() {
    // No OnStateChange comes after this.
    is_closed_ = true;
    scheduler_->RemoveSink(this);

    data_channel->UnregisterObserver();
    data_channel->Close();
}

void RtcChannel::OnMessage(const webrtc::DataBuffer &buffer) {
    std::string payload;
    std::string remote_id;
    if (!framing_->Decode(buffer, &payload, &remote_id)) {
        return;
    }

    protocol::Packet packet;
    if (!packet.ParseFromString(payload)) {
        ERROR_PRINT("(%s) Failed to parse incoming packet", label_.c_str());
        return;
    }

    DEBUG_PRINT("(%s) Received packet body case: %d", label_.c_str(),
                static_cast<int>(packet.body_case()));

    if (!packet.has_request() && !packet.has_delivery()) {
        OnPacket(packet, remote_id);
    } else if (on_request_) {
        on_request_(packet, remote_id);
    } else {
        DEBUG_PRINT("(%s) Ignoring a request or delivery: this channel takes none", label_.c_str());
    }
}

void RtcChannel::OnPacket(const protocol::Packet &packet, const std::string &remote_id) {
    DEBUG_PRINT("(%s) Ignoring packet with body case %d", label_.c_str(),
                static_cast<int>(packet.body_case()));
}

void RtcChannel::Send(const protocol::Packet &packet, const std::string &to) {
    auto priority =
        packet.has_request() || packet.has_response() ? SendPriority::High : SendPriority::Medium;
    Enqueue(packet, priority, to);
}

void RtcChannel::SendNow(const protocol::Packet &packet, const std::string &to) {
    auto framed = Frame(packet, to);
    if (!framed.empty() && IsOpen()) {
        Write(framed);
    }
}

std::string RtcChannel::Frame(const protocol::Packet &packet, const std::string &to) {
    std::string buf;
    if (!packet.SerializeToString(&buf)) {
        ERROR_PRINT("(%s) Failed to serialize outgoing packet", label_.c_str());
        return {};
    }
    return framing_->Encode(reinterpret_cast<const uint8_t *>(buf.data()), buf.size(), to);
}

void RtcChannel::Enqueue(const protocol::Packet &packet, SendPriority priority,
                         const std::string &to, const std::string &stream_id) {
    auto framed = Frame(packet, to);
    if (framed.empty()) {
        return;
    }
    scheduler_->Enqueue(this, priority, std::move(framed), stream_id);
}

std::string RtcChannel::SendStreamHeader(const std::string &request_id,
                                         const std::string &mime_type, uint64_t total_length,
                                         uint64_t file_size, const std::string &to) {
    auto stream_id = webrtc::CreateRandomUuid();

    protocol::Packet pkt;
    pkt.set_request_id(request_id);
    auto *stream = pkt.mutable_stream();
    stream->set_stream_id(stream_id);
    auto *header = stream->mutable_header();
    header->set_total_length(total_length);
    if (!mime_type.empty()) {
        header->set_mime_type(mime_type);
    }
    if (file_size > 0) {
        header->set_file_size(file_size);
    }
    Enqueue(pkt, StreamPriority(request_id), to, stream_id);

    return stream_id;
}

void RtcChannel::SendStreamChunk(SendPriority priority, const std::string &stream_id, size_t offset,
                                 const char *data, size_t size, const std::string &to) {
    protocol::Packet pkt;
    auto *stream = pkt.mutable_stream();
    stream->set_stream_id(stream_id);
    auto *chunk = stream->mutable_chunk();
    chunk->set_offset(offset);
    chunk->set_data(data, size);
    Enqueue(pkt, priority, to, stream_id);
}

void RtcChannel::SendStreamTrailer(SendPriority priority, const std::string &stream_id,
                                   const std::string &reason, const std::string &to) {
    protocol::Packet pkt;
    auto *stream = pkt.mutable_stream();
    stream->set_stream_id(stream_id);
    auto *trailer = stream->mutable_trailer();
    if (!reason.empty()) {
        trailer->set_reason(reason);
    }
    Enqueue(pkt, priority, to, stream_id);
}

void RtcChannel::SendStream(const std::string &request_id, const std::string &mime_type,
                            const uint8_t *data, size_t size, const std::string &to) {
    auto priority = StreamPriority(request_id);
    auto stream_id = SendStreamHeader(request_id, mime_type, size, 0, to);

    size_t offset = 0;
    while (offset < size) {
        auto read_size = std::min(kStreamChunkSize, size - offset);
        SendStreamChunk(priority, stream_id, offset, reinterpret_cast<const char *>(data) + offset,
                        read_size, to);
        offset += read_size;
    }

    SendStreamTrailer(priority, stream_id, "", to);
}

void RtcChannel::SendStream(const std::string &request_id, const std::string &mime_type,
                            std::ifstream &file, uint64_t offset, uint64_t length,
                            const std::string &to) {
    if (!file.is_open()) {
        ERROR_PRINT("SendStream: file is not open, aborting transfer");
        return;
    }

    file.seekg(0, std::ios::end);
    uint64_t file_size = file.tellg();
    offset = std::min(offset, file_size);
    length = std::min(length, file_size - offset);
    file.seekg(offset);

    auto priority = StreamPriority(request_id);
    auto stream_id = SendStreamHeader(request_id, mime_type, length, file_size, to);

    std::vector<char> buffer(kStreamChunkSize);
    uint64_t sent = 0;
    while (sent < length) {
        auto want = std::min<uint64_t>(kStreamChunkSize, length - sent);
        file.read(buffer.data(), want);
        size_t read_size = file.gcount();
        if (read_size == 0) {
            break;
        }
        SendStreamChunk(priority, stream_id, sent, buffer.data(), read_size, to);
        sent += read_size;
    }

    if (sent != length) {
        ERROR_PRINT("File transfer read %llu of %llu bytes, aborting stream",
                    static_cast<unsigned long long>(sent), static_cast<unsigned long long>(length));
        SendStreamTrailer(priority, stream_id, "read error", to);
        return;
    }

    SendStreamTrailer(priority, stream_id, "", to);
}

void RtcChannel::FailStream(const std::string &request_id, const std::string &reason,
                            const std::string &to) {
    auto stream_id = SendStreamHeader(request_id, "", 0, 0, to);
    SendStreamTrailer(StreamPriority(request_id), stream_id, reason, to);
}
