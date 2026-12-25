#include "signaling/livekit_session.h"

#include <utility>

#include <nlohmann/json.hpp>

#include "common/json_field.h"
#include "common/logging.h"

namespace net = boost::asio;
using json = nlohmann::json;
using PeerState = webrtc::PeerConnectionInterface::PeerConnectionState;

namespace {

constexpr const char *kProtocolVersion = "15";
// ICE may recover by itself.
constexpr int kMediaDownSec = 3;
// As cf-sfu-worker does.
constexpr int kIdleSec = 30;

std::string PingFrame() {
    livekit::SignalRequest request;
    request.mutable_ping_req()->set_timestamp(1);
    return request.SerializeAsString();
}

void SetSdp(livekit::SessionDescription *description, const std::string &type,
            const std::string &sdp) {
    description->set_type(type);
    description->set_sdp(sdp);
}

livekit::SignalRequest AddTrack(const webrtc::MediaStreamTrackInterface &track) {
    bool is_video = track.kind() == webrtc::MediaStreamTrackInterface::kVideoKind;
    livekit::SignalRequest request;
    auto *add = request.mutable_add_track();
    // LiveKit finds the track in the SDP by its id.
    add->set_cid(track.id());
    add->set_name(track.id());
    add->set_type(is_video ? livekit::TrackType::VIDEO : livekit::TrackType::AUDIO);
    add->set_source(is_video ? livekit::TrackSource::CAMERA : livekit::TrackSource::MICROPHONE);
    // Everyone at LiveKit sees it, so it must not hold the uid.
    add->set_stream("device");
    return request;
}

std::set<std::string> Identities(const json &list) {
    std::set<std::string> identities;
    for (const auto &identity : list) {
        if (identity.is_string()) {
            identities.insert(identity.get<std::string>());
        }
    }
    return identities;
}

} // namespace

std::shared_ptr<LiveKitSession> LiveKitSession::Create(SfuConfig config,
                                                       std::shared_ptr<PeerFactory> peer_factory,
                                                       net::io_context &ioc, SfuLink *link) {
    return std::make_shared<LiveKitSession>(config, peer_factory, ioc, link);
}

LiveKitSession::LiveKitSession(SfuConfig config, std::shared_ptr<PeerFactory> peer_factory,
                               net::io_context &ioc, SfuLink *link)
    : link_(link),
      peer_factory_(peer_factory),
      config_(config),
      ioc_(ioc),
      media_timer_(ioc),
      idle_timer_(ioc) {}

std::string LiveKitSession::SocketUrl(const std::string &url, const std::string &token) const {
    auto base = url.substr(0, url.find_last_not_of('/') + 1);
    return base + "/rtc?access_token=" + token + "&protocol=" + kProtocolVersion +
           "&sdk=cpp&auto_subscribe=0";
}

void LiveKitSession::Stop() {
    // Without it, LiveKit keeps the device in the room for a while.
    livekit::SignalRequest request;
    request.mutable_leave()->set_reason(livekit::DisconnectReason::CLIENT_INITIATED);
    Send(request);
    ClosePeers();
}

void LiveKitSession::Send(const livekit::SignalRequest &request) {
    link_->Send(request.SerializeAsString());
}

// -----------------------------------------------------------------------------
// LiveKit messages
// -----------------------------------------------------------------------------

void LiveKitSession::OnMessage(const std::string &data) {
    livekit::SignalResponse response;
    if (!response.ParseFromString(data)) {
        DEBUG_PRINT("Ignored a LiveKit message that is not a SignalResponse.");
        return;
    }

    switch (response.message_case()) {
        case livekit::SignalResponse::kJoin:
            OnJoin(response.join());
            break;
        case livekit::SignalResponse::kAnswer:
            if (publisher_) {
                publisher_->SetRemoteSdp(response.answer().sdp(), "answer");
            }
            break;
        case livekit::SignalResponse::kOffer:
            if (subscriber_) {
                subscriber_->SetRemoteSdp(response.offer().sdp(), "offer");
            }
            break;
        case livekit::SignalResponse::kTrickle:
            OnTrickle(response.trickle());
            break;
        case livekit::SignalResponse::kUpdate:
            OnParticipants(response.update().participants());
            break;
        case livekit::SignalResponse::kLeave:
            OnLeave(response.leave());
            break;
        default:
            break;
    }
}

void LiveKitSession::OnJoin(const livekit::JoinResponse &join) {
    INFO_PRINT("Joined LiveKit as %s.", config_.uid.c_str());
    link_->OnJoined();
    link_->StartPing(PingFrame(), false, join.ping_interval(), join.ping_timeout());

    ClosePeers();
    participants_.clear();
    viewers_.clear();
    // Before the first track: nobody may watch until the server says who.
    SendPermission();

    PeerConfig config;
    config.backend = SignalingBackend::LiveKit;
    for (const auto &item : join.ice_servers()) {
        webrtc::PeerConnectionInterface::IceServer server;
        server.urls.assign(item.urls().begin(), item.urls().end());
        server.username = item.username();
        server.password = item.credential();
        config.servers.push_back(std::move(server));
    }
    if (join.client_configuration().force_relay() == livekit::ClientConfigSetting::ENABLED) {
        config.type = webrtc::PeerConnectionInterface::kRelay;
    }

    publisher_ = CreatePeer(config, livekit::SignalTarget::PUBLISHER);
    config.is_publisher = false;
    config.data_channel_only = true;
    subscriber_ = CreatePeer(config, livekit::SignalTarget::SUBSCRIBER);
    if (!publisher_ || !subscriber_) {
        ClosePeers();
        link_->Reconnect("could not create the PeerConnections");
        return;
    }
    // Requests come in on the subscriber, and LiveKit takes data on the publisher only.
    subscriber_->AnswerThrough(publisher_);
    OnParticipants(join.other_participants());
    publisher_->CreateOffer();
    sending_ = true;
    UpdateSending();
}

void LiveKitSession::OnTrickle(const livekit::TrickleRequest &trickle) {
    auto &peer = trickle.target() == livekit::SignalTarget::PUBLISHER ? publisher_ : subscriber_;
    auto init = json::parse(trickle.candidateinit(), nullptr, false);
    if (!peer || !init.is_object()) {
        return;
    }
    auto candidate = StringField(init, "candidate");
    if (candidate.empty()) {
        return;
    }
    auto index = init.find("sdpMLineIndex");
    peer->SetRemoteIce(StringField(init, "sdpMid"),
                       index != init.end() && index->is_number() ? index->get<int>() : 0,
                       candidate);
}

void LiveKitSession::OnParticipants(const Participants &participants) {
    for (const auto &info : participants) {
        auto it = participants_.find(info.identity());
        if (info.state() == livekit::ParticipantInfo::DISCONNECTED) {
            // A newer connection of the same viewer stays.
            if (it != participants_.end() && it->second.sid == info.sid()) {
                participants_.erase(it);
            }
            continue;
        }
        Participant participant{info.sid(), {}};
        for (const auto &track : info.tracks()) {
            if (track.type() == livekit::TrackType::AUDIO) {
                participant.audio_tracks.push_back(track.sid());
            }
        }
        participants_[info.identity()] = std::move(participant);
    }
    SubscribeVoices();
}

void LiveKitSession::OnLeave(const livekit::LeaveRequest &leave) {
    if (leave.reason() == livekit::DisconnectReason::DUPLICATE_IDENTITY) {
        link_->OnIdInUse();
        ClosePeers();
    }
    link_->Reconnect("LiveKit ended the connection, " +
                     livekit::DisconnectReason_Name(leave.reason()));
}

// -----------------------------------------------------------------------------
// Who may watch, who controls, and who is heard
// -----------------------------------------------------------------------------

void LiveKitSession::OnServerMessage(const std::string &controller,
                                     const std::set<std::string> &viewers,
                                     const std::set<std::string> &ipc_viewers) {
    link_->SetController(controller);
    publisher_->SetIpcViewers(ipc_viewers);
    if (viewers == viewers_) {
        return;
    }
    viewers_ = viewers;
    INFO_PRINT("%zu viewer(s) may watch.", viewers_.size());
    SendPermission();
    SubscribeVoices();
    UpdateSending();
}

void LiveKitSession::SendPermission() {
    livekit::SignalRequest request;
    auto *permission = request.mutable_subscription_permission();
    permission->set_all_participants(false);
    for (const auto &viewer : viewers_) {
        auto *track = permission->add_track_permissions();
        track->set_participant_identity(viewer);
        track->set_all_tracks(true);
    }
    Send(request);
}

void LiveKitSession::UpdateSending() {
    idle_timer_.cancel();
    if (!viewers_.empty()) {
        if (!sending_) {
            INFO_PRINT("Someone is watching. Encoding again.");
            sending_ = true;
            publisher_->SetSending(true);
        }
        return;
    }
    if (!sending_) {
        return;
    }
    idle_timer_.expires_after(std::chrono::seconds(kIdleSec));
    idle_timer_.async_wait(
        [weak_self = weak_from_this(), session = session_](const boost::system::error_code &ec) {
            auto self = weak_self.lock();
            // Someone may have come after the timer went off.
            if (ec || !self || session != self->session_ || !self->viewers_.empty()) {
                return;
            }
            INFO_PRINT("Nobody is watching. Stopped encoding.");
            self->sending_ = false;
            self->publisher_->SetSending(false);
        });
}

void LiveKitSession::SubscribeVoices() {
    if (config_.no_audio) {
        return;
    }
    std::set<std::string> voices;
    for (const auto &viewer : viewers_) {
        auto it = participants_.find(viewer);
        if (it != participants_.end()) {
            voices.insert(it->second.audio_tracks.begin(), it->second.audio_tracks.end());
        }
    }

    livekit::SignalRequest add, remove;
    add.mutable_subscription()->set_subscribe(true);
    for (const auto &sid : voices) {
        if (!voices_.count(sid)) {
            add.mutable_subscription()->add_track_sids(sid);
        }
    }
    for (const auto &sid : voices_) {
        if (!voices.count(sid)) {
            remove.mutable_subscription()->add_track_sids(sid);
        }
    }
    voices_ = std::move(voices);
    for (const auto *request : {&add, &remove}) {
        if (request->subscription().track_sids_size() > 0) {
            Send(*request);
            INFO_PRINT("Playing the voices of %zu viewer(s).", voices_.size());
        }
    }
}

// -----------------------------------------------------------------------------
// PeerConnections
// -----------------------------------------------------------------------------

webrtc::scoped_refptr<RtcPeer> LiveKitSession::CreatePeer(PeerConfig config,
                                                          livekit::SignalTarget target) {
    auto peer = peer_factory_ ? peer_factory_->CreatePeerConnection(config) : nullptr;
    if (!peer) {
        return nullptr;
    }

    // From the signaling thread to ours, unless the peers were replaced.
    auto post = [weak_self = weak_from_this(), session = session_, &ioc = ioc_](auto func) {
        net::post(ioc, [weak_self, session, func = std::move(func)]() {
            auto self = weak_self.lock();
            if (self && session == self->session_) {
                func(*self);
            }
        });
    };

    RtcPeer *raw_peer = peer.get();
    peer->OnLocalSdp(
        [post, raw_peer](const std::string &, const std::string &sdp, const std::string &type) {
            std::vector<livekit::SignalRequest> requests;
            if (type == "offer") {
                for (const auto &transceiver : raw_peer->LocalTracks()) {
                    requests.push_back(AddTrack(*transceiver->sender()->track()));
                }
                SetSdp(requests.emplace_back().mutable_offer(), type, sdp);
            } else {
                SetSdp(requests.emplace_back().mutable_answer(), type, sdp);
            }
            post([requests](LiveKitSession &self) {
                for (const auto &request : requests) {
                    self.Send(request);
                }
            });
        });
    peer->OnLocalIce([post, target](const std::string &, const std::string &sdp_mid,
                                    int sdp_mline_index, const std::string &candidate) {
        json init = {
            {"candidate", candidate}, {"sdpMid", sdp_mid}, {"sdpMLineIndex", sdp_mline_index}};
        livekit::SignalRequest request;
        request.mutable_trickle()->set_target(target);
        request.mutable_trickle()->set_candidateinit(init.dump());
        post([request](LiveKitSession &self) {
            self.Send(request);
        });
    });
    peer->OnConnectionState([post, target](PeerState state) {
        post([target, state](LiveKitSession &self) {
            self.OnPeerState(target, state);
        });
    });
    peer->OnServerMessage([post, raw_peer](const std::string &text) {
        auto message = json::parse(text, nullptr, false);
        if (!message.is_object() || !message["viewers"].is_array()) {
            ERROR_PRINT("Ignored a message from the server with no viewers.");
            return;
        }
        // At once: the first request of a new controller may come right behind.
        auto controller = StringField(message, "controller");
        raw_peer->SetAsker(controller);
        post([controller, viewers = Identities(message["viewers"]),
              ipc_viewers = Identities(message["data"])](LiveKitSession &self) {
            self.OnServerMessage(controller, viewers, ipc_viewers);
        });
    });
    return peer;
}

void LiveKitSession::OnPeerState(livekit::SignalTarget target, PeerState state) {
    switch (state) {
        case PeerState::kConnected:
            down_.erase(target);
            if (target == livekit::SignalTarget::PUBLISHER) {
                INFO_PRINT("Publishing to LiveKit.");
            }
            break;
        case PeerState::kDisconnected:
            down_.insert(target);
            WaitForMedia();
            break;
        case PeerState::kFailed:
        case PeerState::kClosed:
            link_->OnMediaLost("the PeerConnection failed");
            break;
        default:
            break;
    }
}

// Joins again unless both PeerConnections are back in time.
void LiveKitSession::WaitForMedia() {
    media_timer_.expires_after(std::chrono::seconds(kMediaDownSec));
    media_timer_.async_wait(
        [weak_self = weak_from_this(), session = session_](const boost::system::error_code &ec) {
            auto self = weak_self.lock();
            if (!ec && self && session == self->session_ && !self->down_.empty()) {
                self->link_->OnMediaLost("the media connection is down");
            }
        });
}

void LiveKitSession::ClosePeers() {
    session_++;
    media_timer_.cancel();
    idle_timer_.cancel();
    down_.clear();
    voices_.clear();
    for (auto *peer : {&publisher_, &subscriber_}) {
        if (*peer) {
            (*peer)->Terminate();
            *peer = nullptr;
        }
    }
}
