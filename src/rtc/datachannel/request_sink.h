#ifndef REQUEST_SINK_H_
#define REQUEST_SINK_H_

#include <fstream>
#include <memory>
#include <string>

#include "codecs/jpeg/libjpeg_encoder.h"
#include "proto/packet.pb.h"

#include "rtc/datachannel/rtc_channel.h"

// Sends the answer to one request, only to the client that asked.
class Answer {
  public:
    // With no channel, the answer is dropped.
    Answer(std::shared_ptr<RtcChannel> channel, std::string request_id, std::string asker);

    // Who asked, as OnAskerGone() names them.
    const std::string &asker() const;

    void Send(const protocol::Response &response) const;
    void Send(const protocol::QueryFileResponse &response) const;
    void Send(const protocol::DetectionsResponse &response) const;
    void Send(libjpeg_encoder::JpegBuffer image) const;
    void SendFile(std::ifstream &file, uint64_t offset, uint64_t length,
                  const std::string &mime_type) const;
    void Fail(const std::string &reason) const;

  private:
    void SendBody(const google::protobuf::MessageLite &body) const;
    bool HasChannel() const;
    // Fails the request with "busy" when too much already waits on the channel.
    bool IsBusy() const;

    std::shared_ptr<RtcChannel> channel_;
    std::string request_id_;
    std::string asker_;
};

// Gets the requests that come in on data channels.
class RequestSink {
  public:
    virtual ~RequestSink() = default;

    // WebRTC and signaling threads call these, so they must return at once.
    virtual void OnRequest(const protocol::Request &request, const Answer &answer) = 0;
    // An asker left or lost control. It may have asked nothing.
    virtual void OnAskerGone(const std::string &asker) = 0;
};

#endif // REQUEST_SINK_H_
