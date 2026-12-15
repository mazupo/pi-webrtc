#include "rtc/datachannel/ipc_channel.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>

#include "common/logging.h"
#include "ipc/ipc_endpoint.h"

namespace {

// A lossy sender silent this long is taken to have restarted its sequence.
constexpr auto kSequenceResetGap = std::chrono::seconds(1);

// The most one channel keeps of streams still coming in.
constexpr uint64_t kMaxAssembling = 16 * 1024 * 1024;

// A stream with no chunk for this long is dropped.
constexpr auto kStalledStream = std::chrono::seconds(10);

// IPC payloads are opaque bytes. Rendering them as printable text lets a test read what
// the peer sent straight off the log, with no socket client attached.
[[maybe_unused]] std::string Preview(const std::string &data) {
    constexpr size_t kMaxPreview = 256;
    std::string out;
    for (size_t i = 0; i < std::min(data.size(), kMaxPreview); ++i) {
        auto c = static_cast<unsigned char>(data[i]);
        if (std::isprint(c)) {
            out += static_cast<char>(c);
        } else {
            char buf[5];
            std::snprintf(buf, sizeof(buf), "\\x%02x", c);
            out += buf;
        }
    }
    if (data.size() > kMaxPreview) {
        out += "...";
    }
    return out;
}

} // namespace

std::shared_ptr<IpcChannel> IpcChannel::Create(
    ChannelRole role, webrtc::scoped_refptr<webrtc::DataChannelInterface> data_channel,
    std::unique_ptr<ChannelFraming> framing, std::shared_ptr<SendScheduler> scheduler,
    std::shared_ptr<EndpointRegistry> endpoints, RequestFunc on_request) {
    return std::make_shared<IpcChannel>(role, std::move(data_channel), std::move(framing),
                                        std::move(scheduler), std::move(endpoints),
                                        std::move(on_request));
}

IpcChannel::IpcChannel(ChannelRole role,
                       webrtc::scoped_refptr<webrtc::DataChannelInterface> data_channel,
                       std::unique_ptr<ChannelFraming> framing,
                       std::shared_ptr<SendScheduler> scheduler,
                       std::shared_ptr<EndpointRegistry> endpoints, RequestFunc on_request)
    : RtcChannel(role, std::move(data_channel), std::move(framing), std::move(scheduler),
                 std::move(on_request)),
      endpoints_(std::move(endpoints)) {
    if (endpoints_ && IsOutboundSink()) {
        endpoints_->RegisterMessageCallback(id(), [this](const std::string &msg) {
            SendToPeer(msg);
        });
    }
}

IpcChannel::~IpcChannel() {
    if (endpoints_ && IsOutboundSink()) {
        endpoints_->UnregisterMessageCallback(id());
    }
    NotifyRemotesClosed();
}

// Tells the endpoints that everyone who spoke through this channel is gone.
void IpcChannel::NotifyRemotesClosed() {
    std::set<std::string> remote_ids;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        remote_ids.swap(remote_ids_);
    }
    if (!endpoints_) {
        return;
    }
    for (const auto &remote_id : remote_ids) {
        endpoints_->OnRemoteClosed(remote_id);
    }
}

bool IpcChannel::AcceptSequence(const std::string &remote_id, const std::string &endpoint,
                                uint64_t sequence) {
    // The ordered channel already delivers in send order, so it has nothing to reject.
    if (role() != ChannelRole::Lossy || sequence == 0) {
        return true;
    }

    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mutex_);
    auto &last = last_sequence_[{remote_id, endpoint}];
    if (sequence <= last.sequence && now - last.received_at < kSequenceResetGap) {
        return false;
    }
    last = {sequence, now};
    return true;
}

void IpcChannel::WriteToEndpoint(const std::string &endpoint, const std::string &remote_id,
                                 const std::string &payload) {
    if (endpoints_ && endpoints_->Write(endpoint, remote_id, payload)) {
        std::lock_guard<std::mutex> lock(mutex_);
        remote_ids_.insert(remote_id);
        return;
    }
    DEBUG_PRINT("(%s) Dropping %zu bytes for unserved IPC endpoint '%s'", label().c_str(),
                payload.size(), endpoint.c_str());
}

void IpcChannel::OnPacket(const protocol::Packet &packet, const std::string &remote_id) {
    // IPC is off.
    if (!endpoints_) {
        return;
    }

    if (packet.has_ipc()) {
        const auto &ipc = packet.ipc();
        if (!AcceptSequence(remote_id, ipc.endpoint(), ipc.sequence())) {
            DEBUG_PRINT("(%s) Dropping stale sequence %llu on IPC endpoint '%s'", label().c_str(),
                        static_cast<unsigned long long>(ipc.sequence()), ipc.endpoint().c_str());
            return;
        }
        WriteToEndpoint(ipc.endpoint(), remote_id, ipc.payload());
        return;
    }

    // A raw body is an IPC payload for the default endpoint.
    if (packet.has_raw()) {
        DEBUG_PRINT("(%s) Received %zu bytes: %s", label().c_str(), packet.raw().size(),
                    Preview(packet.raw()).c_str());
        WriteToEndpoint(IpcEndpoint::kName, remote_id, packet.raw());
        return;
    }

    if (!packet.has_stream()) {
        DEBUG_PRINT("Ignoring packet with body case %d on an IPC channel",
                    static_cast<int>(packet.body_case()));
        return;
    }

    const auto &stream = packet.stream();
    switch (stream.payload_case()) {
        case protocol::Stream::kHeader:
            OnStreamHeader(stream.stream_id(), stream.header());
            break;
        case protocol::Stream::kChunk:
            OnStreamChunk(stream.stream_id(), stream.chunk());
            break;
        case protocol::Stream::kTrailer:
            OnStreamTrailer(stream.stream_id(), stream.trailer(), remote_id);
            break;
        default:
            ERROR_PRINT("IPC stream packet without a payload");
            break;
    }
}

void IpcChannel::OnStreamHeader(const std::string &stream_id,
                                const protocol::Stream_Header &header) {
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t held = 0;
    for (auto it = assemblies_.begin(); it != assemblies_.end();) {
        // A header sent again starts over, and a stalled stream is dropped.
        if (it->first == stream_id || now - it->second.received_at > kStalledStream) {
            it = assemblies_.erase(it);
        } else {
            held += it->second.buffer.size();
            ++it;
        }
    }
    if (header.total_length() > kMaxAssembling - held) {
        ERROR_PRINT("(%s) Dropping IPC stream %s: %llu bytes, %llu already held", label().c_str(),
                    stream_id.c_str(), static_cast<unsigned long long>(header.total_length()),
                    static_cast<unsigned long long>(held));
        return;
    }

    auto &assembly = assemblies_[stream_id];
    assembly.buffer.assign(header.total_length(), '\0');
    assembly.received = 0;
    assembly.received_at = now;
    DEBUG_PRINT("(%s) Receiving stream %s of %zu bytes", label().c_str(), stream_id.c_str(),
                static_cast<size_t>(header.total_length()));
}

void IpcChannel::OnStreamChunk(const std::string &stream_id, const protocol::Stream_Chunk &chunk) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = assemblies_.find(stream_id);
    if (it == assemblies_.end()) {
        DEBUG_PRINT("IPC chunk for unknown stream %s", stream_id.c_str());
        return;
    }

    const auto &data = chunk.data();
    auto size = it->second.buffer.size();
    if (chunk.offset() > size || data.size() > size - chunk.offset()) {
        ERROR_PRINT("IPC chunk overruns the declared length of stream %s", stream_id.c_str());
        assemblies_.erase(it);
        return;
    }

    it->second.buffer.replace(chunk.offset(), data.size(), data);
    it->second.received += data.size();
    it->second.received_at = std::chrono::steady_clock::now();
}

void IpcChannel::OnStreamTrailer(const std::string &stream_id,
                                 const protocol::Stream_Trailer &trailer,
                                 const std::string &remote_id) {
    std::string body;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = assemblies_.find(stream_id);
        if (it == assemblies_.end()) {
            return;
        }

        if (!trailer.reason().empty()) {
            DEBUG_PRINT("IPC stream %s aborted: %s", stream_id.c_str(), trailer.reason().c_str());
        } else if (it->second.received != it->second.buffer.size()) {
            ERROR_PRINT("IPC stream %s ended with %zu of %zu bytes", stream_id.c_str(),
                        it->second.received, it->second.buffer.size());
        } else {
            body = std::move(it->second.buffer);
        }
        assemblies_.erase(it);
    }

    if (body.empty()) {
        return;
    }

    DEBUG_PRINT("(%s) Received stream %s, %zu bytes: %s", label().c_str(), stream_id.c_str(),
                body.size(), Preview(body).c_str());

    WriteToEndpoint(IpcEndpoint::kName, remote_id, body);
}

void IpcChannel::SendToPeer(const std::string &message) {
    if (!IsOpen()) {
        return;
    }

    // Small payloads ride flat, which is what the browser sends us too. Only an
    // oversized one is chunked, and only here on the ordered channel.
    if (message.size() > kStreamChunkSize) {
        SendStream("", "application/octet-stream",
                   reinterpret_cast<const uint8_t *>(message.data()), message.size());
        return;
    }

    protocol::Packet pkt;
    pkt.set_raw(message);
    Send(pkt);
}
