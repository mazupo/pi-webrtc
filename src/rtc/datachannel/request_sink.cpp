#include "rtc/datachannel/request_sink.h"

#include "common/logging.h"

namespace {

constexpr uint64_t kMaxQueued = 4 * 1024 * 1024;

} // namespace

Answer::Answer(std::shared_ptr<RtcChannel> channel, std::string request_id, std::string asker,
               std::string to)
    : channel_(std::move(channel)),
      request_id_(std::move(request_id)),
      asker_(std::move(asker)),
      to_(std::move(to)) {}

const std::string &Answer::asker() const { return asker_; }

bool Answer::HasChannel() const {
    if (!channel_) {
        ERROR_PRINT("No channel to answer request %s on", request_id_.c_str());
    }
    return channel_ != nullptr;
}

bool Answer::IsBusy() const {
    if (channel_->Queued() < kMaxQueued) {
        return false;
    }
    channel_->FailStream(request_id_, "busy", to_);
    return true;
}

void Answer::Send(const protocol::Response &response) const {
    if (!HasChannel()) {
        return;
    }
    protocol::Packet pkt;
    pkt.set_request_id(request_id_);
    *pkt.mutable_response() = response;
    channel_->Send(pkt, to_);
}

void Answer::Send(const protocol::QueryFileResponse &response) const {
    if (!HasChannel()) {
        return;
    }
    std::string body;
    if (!response.SerializeToString(&body)) {
        ERROR_PRINT("Failed to serialize QueryFileResponse");
        return;
    }
    channel_->SendStream(request_id_, "application/x-protobuf",
                         reinterpret_cast<const uint8_t *>(body.data()), body.size(), to_);
}

void Answer::Send(libjpeg_encoder::JpegBuffer image) const {
    if (!HasChannel() || IsBusy()) {
        return;
    }
    channel_->SendStream(request_id_, "image/jpeg", image.start.get(), image.length, to_);
    DEBUG_PRINT("Image sent: %lu bytes", image.length);
}

void Answer::SendFile(std::ifstream &file, uint64_t offset, uint64_t length,
                      const std::string &mime_type) const {
    if (!HasChannel() || IsBusy()) {
        return;
    }
    channel_->SendStream(request_id_, mime_type, file, offset, length, to_);
}

void Answer::Fail(const std::string &reason) const {
    if (!HasChannel()) {
        return;
    }
    channel_->FailStream(request_id_, reason, to_);
}
