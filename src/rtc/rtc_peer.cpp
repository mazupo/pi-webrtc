#include "rtc/rtc_peer.h"

#include <regex>
#include <utility>

#include <rtc_base/crypto_random.h>
#include <rtc_base/thread.h>

#include "rtc/datachannel/channel_framing.h"

namespace {

// One that came earlier is from the last viewer in control.
constexpr auto kMaxEarly = std::chrono::milliseconds(50);
constexpr auto kAnswerTimeout = webrtc::TimeDelta::Seconds(5);
constexpr int kMaxOffers = 2;

} // namespace

webrtc::scoped_refptr<RtcPeer> RtcPeer::Create(PeerConfig config) {
    return webrtc::make_ref_counted<RtcPeer>(std::move(config));
}

RtcPeer::RtcPeer(PeerConfig config)
    : id_(webrtc::CreateRandomUuid()),
      timeout_(config.timeout),
      backend_(config.backend),
      is_publisher_(config.is_publisher),
      has_candidates_in_sdp_(config.has_candidates_in_sdp) {
    if (!is_sfu_peer()) {
        audience_->SetController(id_);
    }
}

RtcPeer::~RtcPeer() {
    Terminate();
    DEBUG_PRINT("peer connection (%s) was released!", id_.c_str());
}

void RtcPeer::CreateOffer() {
    if (signaling_state_ == webrtc::PeerConnectionInterface::SignalingState::kHaveLocalOffer) {
        DEBUG_PRINT("CreateOffer ignored: a local offer is already pending (%s).", id_.c_str());
        return;
    }

    if (can_renegotiate()) {
        offers_sent_ = 1;
        AwaitAnswer();
    }
    peer_connection_->CreateOffer(this, webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
}

void RtcPeer::OfferIfNeeded() {
    if (needs_renegotiation_ && !expects_offer_.load() && is_connected_.load() &&
        signaling_state_ == webrtc::PeerConnectionInterface::SignalingState::kStable) {
        needs_renegotiation_ = false;
        DEBUG_PRINT("Triggering renegotiation (%s).", id_.c_str());
        CreateOffer();
    }
}

// Our offer, or its answer, may get lost: send it again, then let the viewer's own offer win.
void RtcPeer::AwaitAnswer() {
    PostDelayed(answer_safety_, kAnswerTimeout, [this]() {
        if (++offers_sent_ <= kMaxOffers) {
            SendOfferAgain();
        } else if (!crossed_offer_.empty()) {
            offers_sent_ = 0;
            ApplyRemoteSdp(std::exchange(crossed_offer_, {}), "offer");
        }
    });
}

void RtcPeer::SendOfferAgain() {
    EmitLocalSdp();
    AwaitAnswer();
}

void RtcPeer::StopAwaitingAnswer() {
    RenewSafetyFlag(answer_safety_);
    offers_sent_ = 0;
    crossed_offer_.clear();
}

std::vector<RtcPeer::SenderState> RtcPeer::ActiveSenders() const {
    std::vector<SenderState> senders;
    for (auto &transceiver : LocalTracks()) {
        auto direction = transceiver->current_direction();
        if (direction == webrtc::RtpTransceiverDirection::kSendRecv ||
            direction == webrtc::RtpTransceiverDirection::kSendOnly) {
            auto sender = transceiver->sender();
            senders.emplace_back(sender, sender->GetParameters());
        }
    }
    return senders;
}

// A rollback takes the tracks off their encoders and forgets the limits we set.
void RtcPeer::RestoreSenders() {
    for (auto &[sender, before] : std::exchange(rolled_back_, {})) {
        sender->SetTrack(sender->track().get());

        auto parameters = sender->GetParameters();
        parameters.encodings = before.encodings;
        parameters.degradation_preference = before.degradation_preference;
        auto result = sender->SetParameters(parameters);
        if (!result.ok()) {
            ERROR_PRINT("Failed to restore the sender parameters, %s", result.message());
        }
    }
}

void RtcPeer::ExpectOffer() { expects_offer_.store(true); }

void RtcPeer::RenewSafetyFlag(webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> &flag) {
    if (flag) {
        flag->SetNotAlive();
    }
    flag = webrtc::PendingTaskSafetyFlag::CreateDetached();
}

// Replaces the task that still waits on this flag.
void RtcPeer::PostDelayed(webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> &flag,
                          webrtc::TimeDelta delay, absl::AnyInvocable<void() &&> task) {
    RenewSafetyFlag(flag);
    webrtc::Thread::Current()->PostDelayedTask(webrtc::SafeTask(flag, std::move(task)), delay);
}

// Closes the connection unless it connects within timeout_; re-arming restarts the wait.
void RtcPeer::ArmConnectDeadline() {
    DEBUG_PRINT("Arming connect deadline for %d seconds (%s).", timeout_, id_.c_str());
    PostDelayed(connect_deadline_safety_, webrtc::TimeDelta::Seconds(timeout_), [this]() {
        if (peer_connection_ && !is_connected_.load()) {
            DEBUG_PRINT("Not connected within %d seconds. Closing connection (%s).", timeout_,
                        id_.c_str());
            peer_connection_->Close();
        }
    });
}

void RtcPeer::Terminate() {
    // The destructor calls it again.
    if (is_terminating_.exchange(true)) {
        return;
    }
    is_connected_.store(false);
    is_expired_.store(true);

    if (connect_deadline_safety_) {
        connect_deadline_safety_->SetNotAlive();
    }
    if (sdp_emit_safety_) {
        sdp_emit_safety_->SetNotAlive();
    }
    if (peer_connection_) {
        peer_connection_->Close();
        if (backend_ == SignalingBackend::Mqtt) {
            peer_connection_->signaling_thread()->BlockingCall([this]() {
                delivery_inbox_->Leave(id_);
            });
        }
        peer_connection_ = nullptr;
    }
    on_local_sdp_fn_ = nullptr;
    on_local_ice_fn_ = nullptr;
    on_connection_state_fn_ = nullptr;

    TerminateChannels();
    scheduler_->Stop();
    answer_peer_ = nullptr;
    // An MQTT peer has one viewer. SFU services report who left themselves.
    if (backend_ == SignalingBackend::Mqtt && request_sink_) {
        request_sink_->OnAskerGone(id_);
    }
}

std::string RtcPeer::id() const { return id_; }

// SFU peers renegotiate through their own way; WHEP cannot deliver later offers.
bool RtcPeer::can_renegotiate() const { return backend_ == SignalingBackend::Mqtt; }

bool RtcPeer::is_sfu_peer() const {
    return backend_ == SignalingBackend::LiveKit || backend_ == SignalingBackend::Cloudflare;
}

bool RtcPeer::is_publisher() const { return is_publisher_; }

bool RtcPeer::is_connected() const { return is_connected_.load(); }

bool RtcPeer::is_expired() const { return is_expired_.load(); }

void RtcPeer::SetSink(webrtc::VideoSinkInterface<webrtc::VideoFrame> *video_sink_obj) {
    custom_video_sink_ = std::move(video_sink_obj);
}

void RtcPeer::SetPeer(webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer) {
    peer_connection_ = std::move(peer);
}

webrtc::scoped_refptr<webrtc::PeerConnectionInterface> RtcPeer::GetPeer() {
    return peer_connection_;
}

void RtcPeer::SetSctpFactory(SctpFactory *factory) { sctp_factory_ = factory; }

void RtcPeer::SetEndpointRegistry(std::shared_ptr<EndpointRegistry> registry) {
    endpoint_registry_ = std::move(registry);
}

SignalingBackend RtcPeer::backend() const { return backend_; }

void RtcPeer::SetRequestSink(RequestSink *sink) { request_sink_ = sink; }

void RtcPeer::SetDeliveryInbox(DeliveryInbox *inbox) { delivery_inbox_ = inbox; }

void RtcPeer::AnswerThrough(webrtc::scoped_refptr<RtcPeer> peer) { answer_peer_ = std::move(peer); }

void RtcPeer::SetAsker(const std::string &asker) {
    if (!peer_connection_) {
        return;
    }
    // On the thread that reads the packets, so none of the old controller's comes after this.
    peer_connection_->signaling_thread()->BlockingCall([this, &asker]() {
        auto previous = audience_->SetController(asker);
        if (previous == asker) {
            return;
        }
        if (!previous.empty()) {
            delivery_inbox_->Forget(previous);
        }
        // Nobody waits for them any more.
        if (auto channel = AnswerChannel()) {
            channel->DropQueued();
        }
        // Its gamepad must not stay next to the new one.
        if (endpoint_registry_) {
            endpoint_registry_->OnRemoteClosed(previous);
        }
        if (asker.empty()) {
            return;
        }
        for (const auto &[packet, came_at] : std::exchange(early_requests_, {})) {
            if (std::chrono::steady_clock::now() - came_at < kMaxEarly) {
                HandleRequest(packet, asker);
            }
        }
    });
}

void RtcPeer::SetIpcViewers(std::set<std::string> viewers) {
    audience_->SetIpcViewers(std::move(viewers));
}

// Fires once on the signaling thread, after the callback that expired the peer returns.
void RtcPeer::OnExpired(OnExpiredFunc func) { on_expired_fn_ = std::move(func); }

void RtcPeer::OnConnectionState(OnConnectionStateFunc func) {
    on_connection_state_fn_ = std::move(func);
}

void RtcPeer::OnServerMessage(OnServerMessageFunc func) { on_server_message_fn_ = std::move(func); }

std::vector<webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>> RtcPeer::LocalTracks() const {
    std::vector<webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>> transceivers;
    if (!peer_connection_) {
        return transceivers;
    }
    for (auto &transceiver : peer_connection_->GetTransceivers()) {
        auto sender = transceiver->sender();
        if (sender && sender->track() && transceiver->mid()) {
            transceivers.push_back(transceiver);
        }
    }
    return transceivers;
}

void RtcPeer::SetSending(bool on) {
    if (on) {
        for (auto &[sender, track] : paused_) {
            sender->SetTrack(track.get());
        }
        paused_.clear();
        return;
    }
    for (auto &transceiver : LocalTracks()) {
        auto sender = transceiver->sender();
        paused_.emplace_back(sender, sender->track());
        sender->SetTrack(nullptr);
    }
}

void RtcPeer::OnDropOver() {
    if (is_terminating_.load()) {
        return;
    }
    sctp_factory_->OnDropOver();
    for (auto &transceiver : LocalTracks()) {
        if (transceiver->media_type() == webrtc::MediaType::VIDEO) {
            // This call restarts the stream, so no old frames are resent. No selector is used.
            transceiver->sender()->SetEncoderSelector(nullptr);
        }
    }
}

void RtcPeer::MarkExpired() {
    if (is_expired_.exchange(true) || !on_expired_fn_) {
        return;
    }
    // Holds copies only, so the listener may release this peer before the task runs.
    webrtc::Thread::Current()->PostTask([fn = on_expired_fn_, id = id_]() {
        fn(id);
    });
}

std::shared_ptr<RtcChannel> RtcPeer::CreateDataChannel(ChannelRole role, std::optional<int> id) {
    auto init = RoleInit(role);
    // Only LiveKit opens channels in-band.
    if (backend_ != SignalingBackend::LiveKit) {
        init.negotiated = true;
        init.id = id.value_or(RoleId(role));
    }
    auto label = std::string(RoleLabel(role));
    auto result = peer_connection_->CreateDataChannelOrError(label, &init);

    if (!result.ok()) {
        ERROR_PRINT("Failed to create data channel: %s", label.c_str());
        return nullptr;
    }

    return AddChannel(role, result.MoveValue());
}

std::shared_ptr<RtcChannel>
RtcPeer::AddChannel(ChannelRole role, webrtc::scoped_refptr<webrtc::DataChannelInterface> dc) {
    auto framing = ([this]() {
        switch (backend_) {
            case SignalingBackend::LiveKit:
                return LiveKitFraming::Create(audience_, on_server_message_fn_);
            default:
                return PlainFraming::Create(audience_);
        }
    })();

    auto on_request = [this, role](const protocol::Packet &packet, const std::string &remote_id) {
        if (packet.has_delivery()) {
            HandleDelivery(packet.delivery(), remote_id);
        } else if (role == ChannelRole::Reliable) {
            HandleRequest(packet, remote_id);
        }
    };

    std::shared_ptr<RtcChannel> channel;
    switch (role) {
        case ChannelRole::Lossy:
        case ChannelRole::Reliable:
            channel = IpcChannel::Create(role, std::move(dc), std::move(framing), scheduler_,
                                         endpoint_registry_, std::move(on_request));
            break;
        case ChannelRole::Reply:
            channel =
                std::make_shared<RtcChannel>(role, std::move(dc), std::move(framing), scheduler_);
            break;
    }

    std::shared_ptr<RtcChannel> replaced;
    {
        std::lock_guard<std::mutex> lock(channels_mutex_);
        replaced = std::exchange(channels_[role], channel);
    }
    // Stop the old channel with the same label, so it no longer calls us.
    if (replaced) {
        replaced->Terminate();
    }
    DEBUG_PRINT("The %s data channel is established successfully.",
                std::string(RoleLabel(role)).c_str());

    return channel;
}

void RtcPeer::HandleRequest(const protocol::Packet &packet, const std::string &remote_id) {
    const auto &request = packet.request();
    if (request.has_disconnect()) {
        // Over an SFU it would close the device's own connection.
        if (!is_sfu_peer() && peer_connection_) {
            DEBUG_PRINT(
                "Received DISCONNECT (%s). Closing peer connection.",
                protocol::DisconnectRequest_DisconnectReason_Name(request.disconnect().reason())
                    .c_str());
            peer_connection_->Close();
        }
        return;
    }
    if (!request_sink_) {
        return;
    }
    if (remote_id.empty()) {
        early_requests_.emplace_back(packet, std::chrono::steady_clock::now());
        return;
    }
    // Only the asker gets the answer: LiveKit addresses it, and only the Cloudflare controller
    // pulls reply.
    request_sink_->OnRequest(request, Answer(AnswerChannel(), packet.request_id(), remote_id));
}

void RtcPeer::HandleDelivery(const protocol::Delivery &delivery, const std::string &remote_id) {
    // No controller yet: the client sends it again.
    if (remote_id.empty()) {
        return;
    }
    // May come late from the last controller.
    if (backend_ == SignalingBackend::Cloudflare && delivery.viewer() != remote_id) {
        DEBUG_PRINT("Dropped a packet: its sender no longer controls the device.");
        return;
    }

    // An MQTT client keeps its session over a reconnect.
    auto taken = delivery_inbox_->Take(delivery, is_sfu_peer() ? remote_id : "", id_);
    if (taken.confirm) {
        if (auto channel = AnswerPeer().GetChannel(ChannelRole::Lossy)) {
            protocol::Packet reply;
            *reply.mutable_confirm() = std::move(*taken.confirm);
            channel->SendNow(reply, remote_id);
        }
    }
    auto ipc = GetChannel(ChannelRole::Lossy);
    for (const auto &ready : taken.ready) {
        if (ready.has_request()) {
            HandleRequest(ready, remote_id);
        } else if (ipc) {
            ipc->OnPacket(ready, remote_id);
        }
    }
}

const RtcPeer &RtcPeer::AnswerPeer() const { return answer_peer_ ? *answer_peer_ : *this; }

std::shared_ptr<RtcChannel> RtcPeer::AnswerChannel() const {
    return AnswerPeer().GetChannel(
        backend_ == SignalingBackend::Cloudflare ? ChannelRole::Reply : ChannelRole::Reliable);
}

std::shared_ptr<RtcChannel> RtcPeer::GetChannel(ChannelRole role) const {
    std::lock_guard<std::mutex> lock(channels_mutex_);
    auto it = channels_.find(role);
    return it == channels_.end() ? nullptr : it->second;
}

void RtcPeer::TerminateChannels() {
    std::map<ChannelRole, std::shared_ptr<RtcChannel>> channels;
    {
        std::lock_guard<std::mutex> lock(channels_mutex_);
        channels.swap(channels_);
    }
    for (auto &[role, channel] : channels) {
        channel->Terminate();
    }
}

bool RtcPeer::RestartIce(std::string ice_ufrag, std::string ice_pwd) {
    if (!peer_connection_ || !peer_connection_->remote_description()) {
        ERROR_PRINT("RestartIce ignored: peer connection (%s) is gone or has no remote sdp.",
                    id_.c_str());
        return false;
    }

    std::string remote_sdp;
    peer_connection_->remote_description()->ToString(&remote_sdp);

    // replace all ice_ufrag and ice_pwd in sdp, and drop the old candidates.
    std::regex ufrag_regex(R"(a=ice-ufrag:([^\r\n]+))");
    std::regex pwd_regex(R"(a=ice-pwd:([^\r\n]+))");
    std::regex candidate_regex(R"(a=(candidate:[^\r\n]*|end-of-candidates)\r?\n)");
    remote_sdp = std::regex_replace(remote_sdp, ufrag_regex, "a=ice-ufrag:" + ice_ufrag);
    remote_sdp = std::regex_replace(remote_sdp, pwd_regex, "a=ice-pwd:" + ice_pwd);
    remote_sdp = std::regex_replace(remote_sdp, candidate_regex, "");
    SetRemoteSdp(remote_sdp, "offer");
    return true;
}

void RtcPeer::OnSignalingChange(webrtc::PeerConnectionInterface::SignalingState new_state) {
    signaling_state_ = new_state;
    auto state = webrtc::PeerConnectionInterface::AsString(new_state);
    DEBUG_PRINT("OnSignalingChange => %s", std::string(state).c_str());
    if (new_state != webrtc::PeerConnectionInterface::SignalingState::kHaveLocalOffer) {
        StopAwaitingAnswer();
    }
    if (new_state == webrtc::PeerConnectionInterface::SignalingState::kStable &&
        !rolled_back_.empty()) {
        webrtc::Thread::Current()->PostTask([self = webrtc::scoped_refptr<RtcPeer>(this)]() {
            self->RestoreSenders();
        });
    }
    if (new_state == webrtc::PeerConnectionInterface::SignalingState::kHaveRemoteOffer) {
        ArmConnectDeadline();
    }
}

void RtcPeer::OnDataChannel(webrtc::scoped_refptr<webrtc::DataChannelInterface> channel) {
    DEBUG_PRINT("On remote DataChannel => %s", channel->label().c_str());

    // WHEP carries no DataChannel.
    if (backend_ == SignalingBackend::Whep) {
        DEBUG_PRINT("Ignoring remote DataChannel on a WHEP peer => %s", channel->label().c_str());
        return;
    }

    auto role = RoleFromLabel(channel->label());
    if (!role) {
        DEBUG_PRINT("Ignoring remote DataChannel with unknown label => %s",
                    channel->label().c_str());
        return;
    }

    AddChannel(*role, std::move(channel));
}

void RtcPeer::OnIceGatheringChange(webrtc::PeerConnectionInterface::IceGatheringState new_state) {
    auto state = webrtc::PeerConnectionInterface::AsString(new_state);
    DEBUG_PRINT("OnIceGatheringChange => %s", std::string(state).c_str());
    if (new_state == webrtc::PeerConnectionInterface::kIceGatheringComplete && sdp_emit_safety_ &&
        sdp_emit_safety_->alive()) {
        SendLocalSdp();
    }
}

void RtcPeer::OnConnectionChange(webrtc::PeerConnectionInterface::PeerConnectionState new_state) {
    auto state = webrtc::PeerConnectionInterface::AsString(new_state);
    DEBUG_PRINT("OnConnectionChange => %s", std::string(state).c_str());
    if (new_state == webrtc::PeerConnectionInterface::PeerConnectionState::kConnected) {
        is_connected_.store(true);
        if (std::exchange(was_connected_, true)) {
            OnDropOver();
        }
        // Cancel the pending connect deadline.
        RenewSafetyFlag(connect_deadline_safety_);
        OfferIfNeeded();
    } else if (new_state == webrtc::PeerConnectionInterface::PeerConnectionState::kFailed) {
        is_connected_.store(false);
        ArmConnectDeadline();
    } else if (new_state == webrtc::PeerConnectionInterface::PeerConnectionState::kClosed) {
        is_connected_.store(false);
        MarkExpired();
    }

    if (!is_terminating_.load() && on_connection_state_fn_) {
        on_connection_state_fn_(new_state);
    }
}

void RtcPeer::OnIceCandidate(const webrtc::IceCandidateInterface *candidate) {
    if (has_candidates_in_sdp_ && modified_desc_) {
        modified_desc_->AddCandidate(candidate);
    }

    if (!is_terminating_.load() && on_local_ice_fn_) {
        std::string candidate_str;
        candidate->ToString(&candidate_str);
        on_local_ice_fn_(id_, candidate->sdp_mid(), candidate->sdp_mline_index(), candidate_str);
    }
}

void RtcPeer::OnIceSelectedCandidatePairChanged(const webrtc::CandidatePairChangeEvent &) {
    if (is_connected_.load()) {
        DEBUG_PRINT("The peer connection moved to another path (%s).", id_.c_str());
        OnDropOver();
    }
}

void RtcPeer::OnRenegotiationNeeded() {
    if (!can_renegotiate()) {
        return;
    }
    DEBUG_PRINT("OnRenegotiationNeeded for peer %s", id_.c_str());
    needs_renegotiation_ = true;
    OfferIfNeeded();
}

void RtcPeer::OnTrack(webrtc::scoped_refptr<webrtc::RtpTransceiverInterface> transceiver) {
    if (transceiver->receiver()->media_type() == webrtc::MediaType::VIDEO && custom_video_sink_) {
        auto track = transceiver->receiver()->track();
        auto remote_video_track = static_cast<webrtc::VideoTrackInterface *>(track.get());
        DEBUG_PRINT("OnTrack => custom sink(%s) is added!", track->id().c_str());
        remote_video_track->AddOrUpdateSink(custom_video_sink_, webrtc::VideoSinkWants());
    }
}

void RtcPeer::OnSuccess(webrtc::SessionDescriptionInterface *desc) {
    std::string sdp;
    desc->ToString(&sdp);

    /* An in-bound DataChannel created by the server side will not connect if the SDP is set to
     * passive. */
    // modified_sdp_ = ModifySetupAttribute(sdp, "passive");
    modified_sdp_ = sdp;
    webrtc::SdpParseError modified_desc_error_;
    modified_desc_ =
        webrtc::CreateSessionDescription(desc->GetType(), modified_sdp_, &modified_desc_error_);
    if (!modified_desc_) {
        ERROR_PRINT("Failed to create session description: %s",
                    modified_desc_error_.description.c_str());
        return;
    }

    // A copy, because libwebrtc frees one that it refuses.
    peer_connection_->SetLocalDescription(SetSessionDescription::Create().get(),
                                          modified_desc_->Clone().release());

    if (desc->GetType() == webrtc::SdpType::kAnswer) {
        refused_offers_ = 0;
    } else if (signaling_state_ !=
               webrtc::PeerConnectionInterface::SignalingState::kHaveLocalOffer) {
        StopAwaitingAnswer();
        return;
    }

    if (has_candidates_in_sdp_) {
        EmitLocalSdp(1);
    } else {
        EmitLocalSdp();
    }
}

void RtcPeer::EmitLocalSdp(int delay_sec) {
    if (!on_local_sdp_fn_) {
        return;
    }

    // Either way, this replaces an SDP emit still scheduled.
    if (delay_sec > 0) {
        PostDelayed(sdp_emit_safety_, webrtc::TimeDelta::Seconds(delay_sec), [this]() {
            SendLocalSdp();
        });
    } else {
        RenewSafetyFlag(sdp_emit_safety_);
        SendLocalSdp();
    }
}

void RtcPeer::SendLocalSdp() {
    sdp_emit_safety_->SetNotAlive();
    if (is_terminating_.load() || !on_local_sdp_fn_) {
        return;
    }
    std::string type = webrtc::SdpTypeToString(modified_desc_->GetType());
    modified_desc_->ToString(&modified_sdp_);
    on_local_sdp_fn_(id_, modified_sdp_, type);
}

void RtcPeer::FlushPendingIce() {
    std::vector<PendingIceCandidate> candidates;
    {
        std::lock_guard<std::mutex> lock(pending_ice_mutex_);
        candidates.swap(pending_ice_candidates_);
    }
    if (candidates.empty()) {
        return;
    }
    DEBUG_PRINT("Flushing %zu buffered ICE candidates.", candidates.size());
    for (const auto &ice : candidates) {
        webrtc::SdpParseError error;
        std::unique_ptr<webrtc::IceCandidateInterface> candidate(
            webrtc::CreateIceCandidate(ice.sdp_mid, ice.sdp_mline_index, ice.candidate, &error));
        if (!candidate.get()) {
            ERROR_PRINT("Can't parse buffered candidate: %s", error.description.c_str());
            continue;
        }
        if (!peer_connection_->AddIceCandidate(candidate.get())) {
            ERROR_PRINT("Failed to apply buffered ICE candidate!");
        }
    }
}

void RtcPeer::OnFailure(webrtc::RTCError error) {
    auto type = ToString(error.type());
    ERROR_PRINT("%s; %s", std::string(type).c_str(), error.message());
    if (offers_sent_ > 0) { // making our offer failed
        auto crossed_offer = std::exchange(crossed_offer_, {});
        StopAwaitingAnswer();
        if (!crossed_offer.empty()) {
            ApplyRemoteSdp(crossed_offer, "offer");
        }
        return;
    }
    // We cannot take the viewer's offer. Ours makes both sides agree on the tracks again. After a
    // rollback, the video stops without it.
    if (can_renegotiate() && (!rolled_back_.empty() || ++refused_offers_ <= kMaxOffers)) {
        needs_renegotiation_ = true;
        OfferIfNeeded();
    }
}

void RtcPeer::SetRemoteSdp(const std::string &sdp, const std::string &sdp_type) {
    if (!peer_connection_) {
        DEBUG_PRINT("SetRemoteSdp ignored: peer connection (%s) is gone.", id_.c_str());
        return;
    }
    // On the thread that makes our offers, so none starts in between.
    peer_connection_->signaling_thread()->BlockingCall([this, &sdp, &sdp_type]() {
        expects_offer_.store(false);
        if (!ApplyRemoteSdp(sdp, sdp_type)) {
            OfferIfNeeded(); // the tracks added for it still need one
        }
    });
}

// False if it is of no use.
bool RtcPeer::ApplyRemoteSdp(const std::string &sdp, const std::string &sdp_type) {
    const bool is_negotiating =
        signaling_state_ == webrtc::PeerConnectionInterface::SignalingState::kHaveLocalOffer ||
        signaling_state_ == webrtc::PeerConnectionInterface::SignalingState::kHaveRemoteOffer;
    if (!is_negotiating && sdp_type != "offer") {
        return false;
    }

    std::optional<webrtc::SdpType> type_maybe = webrtc::SdpTypeFromString(sdp_type);
    if (!type_maybe) {
        ERROR_PRINT("Unknown SDP type: %s", sdp_type.c_str());
        return false;
    }
    webrtc::SdpType type = *type_maybe;

    // Two offers crossed. The browser drops its own for ours, then offers again. If we did the
    // same, the two sides would no longer agree on the tracks.
    if (type == webrtc::SdpType::kOffer && offers_sent_ > 0) {
        DEBUG_PRINT("An offer crossed ours (%s).", id_.c_str());
        crossed_offer_ = sdp;
        if (offers_sent_ > kMaxOffers) { // the viewer may have been offline
            offers_sent_ = kMaxOffers;
            SendOfferAgain();
        }
        if (!is_connected_.load()) {
            ArmConnectDeadline();
        }
        return true;
    }

    webrtc::SdpParseError error;
    std::unique_ptr<webrtc::SessionDescriptionInterface> session_description =
        webrtc::CreateSessionDescription(type, sdp, &error);
    if (!session_description) {
        ERROR_PRINT("Can't parse received session description message. %s",
                    error.description.c_str());
        return false;
    }

    std::vector<SenderState> senders;
    if (type == webrtc::SdpType::kOffer &&
        signaling_state_ == webrtc::PeerConnectionInterface::SignalingState::kHaveLocalOffer) {
        senders = ActiveSenders();
    }
    peer_connection_->SetRemoteDescription(SetSessionDescription::Create([this]() {
                                               FlushPendingIce();
                                           }).get(),
                                           session_description.release());
    // Only now: the rollback itself passes through stable, which is too early to restore them.
    if (rolled_back_.empty()) {
        rolled_back_ = std::move(senders);
    }

    if (type == webrtc::SdpType::kOffer) {
        if (is_sfu_peer() && !is_publisher_) {
            for (auto &transceiver : peer_connection_->GetTransceivers()) {
                if (transceiver->media_type() == webrtc::MediaType::VIDEO) {
                    transceiver->SetDirectionWithError(webrtc::RtpTransceiverDirection::kInactive);
                }
            }
        }
        peer_connection_->CreateAnswer(this,
                                       webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
    }
    return true;
}

void RtcPeer::SetRemoteIce(const std::string &sdp_mid, int sdp_mline_index,
                           const std::string &candidate) {
    if (!peer_connection_) {
        DEBUG_PRINT("SetRemoteIce ignored: peer connection (%s) is gone.", id_.c_str());
        return;
    }

    // Only reject ICE before remote description is established (no session yet).
    if (!peer_connection_->remote_description()) {
        DEBUG_PRINT("Buffering early ICE candidate (no remote description yet).");
        std::lock_guard<std::mutex> lock(pending_ice_mutex_);
        pending_ice_candidates_.push_back({sdp_mid, sdp_mline_index, candidate});
        return;
    }

    webrtc::SdpParseError error;
    std::unique_ptr<webrtc::IceCandidateInterface> ice(
        webrtc::CreateIceCandidate(sdp_mid, sdp_mline_index, candidate, &error));
    if (!ice.get()) {
        ERROR_PRINT("Can't parse received candidate message. %s", error.description.c_str());
        return;
    }

    if (!peer_connection_->AddIceCandidate(ice.get())) {
        ERROR_PRINT("Failed to apply the received candidate!");
        return;
    }
}

std::string RtcPeer::ModifySetupAttribute(const std::string &sdp, const std::string &new_setup) {
    std::string modified_sdp = sdp;
    const std::string target = "a=setup:";
    size_t pos = 0;

    while ((pos = modified_sdp.find(target, pos)) != std::string::npos) {
        size_t end_pos = modified_sdp.find("\r\n", pos);
        if (end_pos != std::string::npos) {
            modified_sdp.replace(pos, end_pos - pos, target + new_setup);
            pos = end_pos;
        } else {
            break;
        }
    }

    return modified_sdp;
}
