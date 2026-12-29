#ifndef RTC_PEER_H_
#define RTC_PEER_H_

#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <vector>

#include <absl/functional/any_invocable.h>
#include <api/data_channel_interface.h>
#include <api/peer_connection_interface.h>
#include <api/task_queue/pending_task_safety_flag.h>
#include <api/video/video_sink_interface.h>

#include <map>

#include "common/logging.h"
#include "ipc/unix_socket_server.h"
#include "rtc/datachannel/delivery_inbox.h"
#include "rtc/datachannel/ipc_channel.h"
#include "rtc/datachannel/request_sink.h"
#include "rtc/datachannel/rtc_channel.h"
#include "rtc/datachannel/sctp_factory.h"

// Which signaling backend a peer belongs to. Everything that varies between backends is
// derived from this one value, so adding a backend is a change in one place.
enum class SignalingBackend {
    // A browser peer we negotiate with over MQTT, which can carry later offers.
    Mqtt,
    Whep,
    LiveKit,
    Cloudflare,
};

struct PeerConfig : public webrtc::PeerConnectionInterface::RTCConfiguration {
    int timeout = 10;
    bool is_publisher = true;
    SignalingBackend backend = SignalingBackend::Mqtt;
    bool has_candidates_in_sdp = false;
    bool data_channel_only = false;
    bool no_data_channels = false;
    // Publish only the camera with this alias; unset publishes every camera.
    std::optional<std::string> camera_alias;
};

class SetSessionDescription : public webrtc::SetSessionDescriptionObserver {
  public:
    typedef std::function<void()> OnSuccessFunc;

    explicit SetSessionDescription(OnSuccessFunc on_success)
        : on_success_(std::move(on_success)) {}

    static webrtc::scoped_refptr<SetSessionDescription> Create(OnSuccessFunc on_success = nullptr) {
        return webrtc::make_ref_counted<SetSessionDescription>(std::move(on_success));
    }

  protected:
    void OnSuccess() override {
        INFO_PRINT("=> Set sdp success!");
        auto f = std::move(on_success_);
        if (f) {
            f();
        }
    }
    void OnFailure(webrtc::RTCError error) override {
        INFO_PRINT("=> Set sdp failed: %s", error.message());
    }

    OnSuccessFunc on_success_;
};

class SignalingMessageObserver {
  public:
    using OnLocalSdpFunc = std::function<void(const std::string &peer_id, const std::string &sdp,
                                              const std::string &type)>;
    using OnLocalIceFunc =
        std::function<void(const std::string &peer_id, const std::string &sdp_mid,
                           int sdp_mline_index, const std::string &candidate)>;

    virtual void SetRemoteSdp(const std::string &sdp, const std::string &type) = 0;
    virtual void SetRemoteIce(const std::string &sdp_mid, int sdp_mline_index,
                              const std::string &candidate) = 0;

    void OnLocalSdp(OnLocalSdpFunc func) { on_local_sdp_fn_ = std::move(func); };
    void OnLocalIce(OnLocalIceFunc func) { on_local_ice_fn_ = std::move(func); };

  protected:
    OnLocalSdpFunc on_local_sdp_fn_ = nullptr;
    OnLocalIceFunc on_local_ice_fn_ = nullptr;
};

class RtcPeer : public webrtc::PeerConnectionObserver,
                public webrtc::CreateSessionDescriptionObserver,
                public SignalingMessageObserver {
  public:
    using OnExpiredFunc = std::function<void(const std::string &peer_id)>;
    using OnConnectionStateFunc =
        std::function<void(webrtc::PeerConnectionInterface::PeerConnectionState state)>;

    using OnServerMessageFunc = std::function<void(const std::string &text)>;

    static webrtc::scoped_refptr<RtcPeer> Create(PeerConfig config);

    RtcPeer(PeerConfig config);
    ~RtcPeer();
    void CreateOffer();
    void Terminate();

    bool can_renegotiate() const;
    bool is_sfu_peer() const;
    bool is_publisher() const;
    bool is_connected() const;
    bool is_expired() const;
    std::string id() const;

    void SetSink(webrtc::VideoSinkInterface<webrtc::VideoFrame> *video_sink_obj);
    void SetPeer(webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer);
    webrtc::scoped_refptr<webrtc::PeerConnectionInterface> GetPeer();
    void SetSctpFactory(SctpFactory *factory);
    void SetEndpointRegistry(std::shared_ptr<EndpointRegistry> registry);
    void OnExpired(OnExpiredFunc func);
    void OnConnectionState(OnConnectionStateFunc func);
    // LiveKit: the server says who may watch and control.
    void OnServerMessage(OnServerMessageFunc func);
    std::vector<webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>> LocalTracks() const;
    // Stops or starts encoding. The tracks stay published.
    void SetSending(bool on);
    // Goes back to live video and control after a drop.
    void OnDropOver();
    std::shared_ptr<RtcChannel> CreateDataChannel(ChannelRole role,
                                                  std::optional<int> id = std::nullopt);
    std::shared_ptr<RtcChannel> GetChannel(ChannelRole role) const;
    SignalingBackend backend() const;
    // Set before any channel opens. Gets every request but disconnect.
    void SetRequestSink(RequestSink *sink);
    void SetDeliveryInbox(DeliveryInbox *inbox);
    // Answers on `peer`'s channels: LiveKit gets requests on one connection and answers on the
    // other.
    void AnswerThrough(webrtc::scoped_refptr<RtcPeer> peer);
    // Over an SFU: the controller, the only one who may ask. While it is empty, requests wait. A
    // new one drops the answers still waiting. Without an SFU it is this peer's id.
    void SetAsker(const std::string &asker);
    // LiveKit: the viewers who get IPC from the device.
    void SetIpcViewers(std::set<std::string> viewers);
    bool RestartIce(std::string ice_ufrag, std::string ice_pwd);
    // The viewer's offer comes next, so ours waits until it is answered.
    void ExpectOffer();

    // SignalingMessageObserver implementation.
    void SetRemoteSdp(const std::string &sdp, const std::string &type) override;
    void SetRemoteIce(const std::string &sdp_mid, int sdp_mline_index,
                      const std::string &candidate) override;

  private:
    // PeerConnectionObserver implementation.
    void OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState new_state) override;
    void OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface> channel) override;
    void
    OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState new_state) override;
    void
    OnConnectionChange(webrtc::PeerConnectionInterface::PeerConnectionState new_state) override;
    void OnIceCandidate(const webrtc::IceCandidateInterface *candidate) override;
    void OnIceSelectedCandidatePairChanged(const webrtc::CandidatePairChangeEvent &event) override;
    void OnRenegotiationNeeded() override;
    void OnTrack(webrtc::scoped_refptr<webrtc::RtpTransceiverInterface> transceiver) override;

    // CreateSessionDescriptionObserver implementation.
    void OnSuccess(webrtc::SessionDescriptionInterface *desc) override;
    void OnFailure(webrtc::RTCError error) override;

    using SenderState =
        std::pair<webrtc::scoped_refptr<webrtc::RtpSenderInterface>, webrtc::RtpParameters>;

    void OfferIfNeeded();
    void AwaitAnswer();
    void SendOfferAgain();
    void StopAwaitingAnswer();
    std::vector<SenderState> ActiveSenders() const;
    void RestoreSenders();
    bool ApplyRemoteSdp(const std::string &sdp, const std::string &type);
    std::string ModifySetupAttribute(const std::string &sdp, const std::string &new_setup);
    void EmitLocalSdp(int delay_sec = 0);
    void SendLocalSdp();
    void FlushPendingIce();
    void MarkExpired();
    void RenewSafetyFlag(webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> &flag);
    void PostDelayed(webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> &flag,
                     webrtc::TimeDelta delay, absl::AnyInvocable<void() &&> task);
    void ArmConnectDeadline();
    std::shared_ptr<RtcChannel> AddChannel(ChannelRole role,
                                           webrtc::scoped_refptr<webrtc::DataChannelInterface> dc);
    void TerminateChannels();
    void HandleRequest(const protocol::Packet &packet, const std::string &remote_id);
    void HandleDelivery(const protocol::Delivery &delivery, const std::string &remote_id);
    const RtcPeer &AnswerPeer() const;
    std::shared_ptr<RtcChannel> AnswerChannel() const;

    struct PendingIceCandidate {
        std::string sdp_mid;
        int sdp_mline_index;
        std::string candidate;
    };
    std::vector<PendingIceCandidate> pending_ice_candidates_;
    std::mutex pending_ice_mutex_;

    int timeout_;
    std::string id_;
    SignalingBackend backend_;
    bool is_publisher_;
    bool has_candidates_in_sdp_;
    bool needs_renegotiation_ = false;
    // How often we sent our offer, until its answer. Above kMaxOffers we no longer wait for it.
    // Used on the signaling thread.
    int offers_sent_ = 0;
    // The viewer's last offer that crossed ours.
    std::string crossed_offer_;
    // The senders as they were before a rollback.
    std::vector<SenderState> rolled_back_;
    // The viewer's offers we could not take since the last answer.
    int refused_offers_ = 0;
    std::atomic<bool> expects_offer_ = false;
    std::atomic<bool> is_connected_ = false;
    bool was_connected_ = false;
    std::atomic<bool> is_expired_ = false;
    std::atomic<bool> is_terminating_ = false;
    OnExpiredFunc on_expired_fn_ = nullptr;
    OnConnectionStateFunc on_connection_state_fn_ = nullptr;
    OnServerMessageFunc on_server_message_fn_ = nullptr;
    webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> connect_deadline_safety_;
    webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> sdp_emit_safety_;
    webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> answer_safety_;

    std::string modified_sdp_;
    webrtc::PeerConnectionInterface::SignalingState signaling_state_ =
        webrtc::PeerConnectionInterface::SignalingState::kStable;
    std::unique_ptr<webrtc::SessionDescriptionInterface> modified_desc_;

    SctpFactory *sctp_factory_ = nullptr;
    std::shared_ptr<EndpointRegistry> endpoint_registry_;
    mutable std::mutex channels_mutex_;
    std::map<ChannelRole, std::shared_ptr<RtcChannel>> channels_;
    std::shared_ptr<SendScheduler> scheduler_ = std::make_shared<SendScheduler>();
    RequestSink *request_sink_ = nullptr;
    DeliveryInbox *delivery_inbox_ = nullptr;
    webrtc::scoped_refptr<RtcPeer> answer_peer_;
    // While not sending, the track of each sender.
    std::vector<std::pair<webrtc::scoped_refptr<webrtc::RtpSenderInterface>,
                          webrtc::scoped_refptr<webrtc::MediaStreamTrackInterface>>>
        paused_;
    // Requests that came before the server named the controller, and when. Used on the signaling
    // thread.
    std::vector<std::pair<protocol::Packet, std::chrono::steady_clock::time_point>> early_requests_;
    const std::shared_ptr<ChannelAudience> audience_ = std::make_shared<ChannelAudience>();
    webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer_connection_;
    webrtc::VideoSinkInterface<webrtc::VideoFrame> *custom_video_sink_;
};

#endif // RTC_PEER_H_
