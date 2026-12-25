#ifndef LIVEKIT_SESSION_H_
#define LIVEKIT_SESSION_H_

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <boost/asio.hpp>

#include "proto/livekit_rtc.pb.h"
#include "rtc/peer_factory.h"
#include "signaling/sfu_session.h"
#include "signaling/signaling_config.h"

// Publishes to the LiveKit server of a self-hosted Mazupo Cloud. All devices and viewers of an
// account share one LiveKit room, so the device itself lets in only the viewers the server lists.
class LiveKitSession : public SfuSession,
                       public std::enable_shared_from_this<LiveKitSession> {
  public:
    static std::shared_ptr<LiveKitSession> Create(SfuConfig config,
                                                  std::shared_ptr<PeerFactory> peer_factory,
                                                  boost::asio::io_context &ioc, SfuLink *link);
    LiveKitSession(SfuConfig config, std::shared_ptr<PeerFactory> peer_factory,
                   boost::asio::io_context &ioc, SfuLink *link);

    std::string SocketUrl(const std::string &url, const std::string &token) const override;
    void OnOpen() override {}
    void OnMessage(const std::string &data) override;
    void OnSocketClosed(int code) override {}
    void Stop() override;
    uint32_t generation() const override { return 0; }

  private:
    using Participants = google::protobuf::RepeatedPtrField<livekit::ParticipantInfo>;

    struct Participant {
        std::string sid;
        std::vector<std::string> audio_tracks;
    };

    SfuLink *const link_;
    std::shared_ptr<PeerFactory> peer_factory_;
    SfuConfig config_;
    boost::asio::io_context &ioc_;
    boost::asio::steady_timer media_timer_, idle_timer_;
    webrtc::scoped_refptr<RtcPeer> publisher_;
    webrtc::scoped_refptr<RtcPeer> subscriber_;
    // Callbacks of older peers compare this and return.
    uint64_t session_ = 0;
    // The PeerConnections that lost LiveKit.
    std::set<livekit::SignalTarget> down_;

    // Everyone else at LiveKit, by identity.
    std::map<std::string, Participant> participants_;
    // The identities that may watch.
    std::set<std::string> viewers_;
    bool sending_ = true;
    // The viewers' audio tracks that play here.
    std::set<std::string> voices_;

    void Send(const livekit::SignalRequest &request);

    // LiveKit messages
    void OnJoin(const livekit::JoinResponse &join);
    void OnTrickle(const livekit::TrickleRequest &trickle);
    void OnParticipants(const Participants &participants);
    void OnLeave(const livekit::LeaveRequest &leave);

    // from the self-hosted server
    void OnServerMessage(const std::string &controller, const std::set<std::string> &viewers,
                         const std::set<std::string> &ipc_viewers);

    void SendPermission();
    // Encodes only while someone may watch.
    void UpdateSending();
    void SubscribeVoices();
    webrtc::scoped_refptr<RtcPeer> CreatePeer(PeerConfig config, livekit::SignalTarget target);
    void OnPeerState(livekit::SignalTarget target,
                     webrtc::PeerConnectionInterface::PeerConnectionState state);
    void WaitForMedia();
    void ClosePeers();
};

#endif // LIVEKIT_SESSION_H_
