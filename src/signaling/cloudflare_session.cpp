#include "signaling/cloudflare_session.h"

#include <algorithm>

#include "common/logging.h"

namespace net = boost::asio;
using PeerState = webrtc::PeerConnectionInterface::PeerConnectionState;

namespace {

constexpr int kPingIntervalSec = 15;
constexpr int kPingTimeoutSec = 35;
constexpr int kConnectTimeoutSec = 20;
constexpr int kPeerDownGraceSec = 10;
// Cloudflare keeps the connection through an outage at least this long.
constexpr int kIceTimeoutMs = 30000;
constexpr int kHealthIntervalSec = 2;
constexpr int kPublishRetrySec = 3;
constexpr int kNominationCheckMs = 250;

std::string Join(const google::protobuf::RepeatedPtrField<std::string> &items) {
    std::string out;
    for (const auto &item : items) {
        out += (out.empty() ? "" : ", ") + item;
    }
    return out.empty() ? "none" : out;
}

} // namespace

std::shared_ptr<CloudflareSession>
CloudflareSession::Create(SfuConfig config, std::shared_ptr<PeerFactory> peer_factory,
                          net::io_context &ioc, SfuLink *link) {
    return std::make_shared<CloudflareSession>(config, peer_factory, ioc, link);
}

CloudflareSession::CloudflareSession(SfuConfig config, std::shared_ptr<PeerFactory> peer_factory,
                                     net::io_context &ioc, SfuLink *link)
    : link_(link),
      peer_factory_(peer_factory),
      config_(config),
      ioc_(ioc),
      health_timer_(ioc),
      retry_timer_(ioc) {}

std::string CloudflareSession::SocketUrl(const std::string &url, const std::string &token) const {
    return url + (url.find('?') == std::string::npos ? "?" : "&") + "access_token=" + token;
}

void CloudflareSession::OnOpen() {
    link_->StartPing("ping", true, kPingIntervalSec, kPingTimeoutSec);
}

void CloudflareSession::OnSocketClosed(int code) {
    if (code == protocol::CLOSE_CODE_REPLACED || code == protocol::CLOSE_CODE_ID_IN_USE) {
        // Two devices with one --uid. Or the worker still has the last run of this device, e.g.
        // after a power cut: it lets go once that connection misses its pings for 45 s.
        link_->OnIdInUse();
        Stop();
    }
}

void CloudflareSession::Stop() {
    StopPublishing();
    publishing_ = false;
}

bool CloudflareSession::Send(const protocol::DeviceRequest &request) {
    return link_->Send(request.SerializeAsString());
}

void CloudflareSession::SendReady() {
    ready_sent_ = true;
    protocol::DeviceRequest request;
    request.mutable_ready();
    Send(request);
}

// -----------------------------------------------------------------------------
// Worker messages
// -----------------------------------------------------------------------------

void CloudflareSession::OnMessage(const std::string &data) {
    protocol::DeviceResponse response;
    if (!response.ParseFromString(data)) {
        DEBUG_PRINT("Ignored a worker message that is not a DeviceResponse.");
        return;
    }

    switch (response.message_case()) {
        case protocol::DeviceResponse::kJoined:
            OnJoined(response.joined());
            break;
        case protocol::DeviceResponse::kWake:
            OnWake();
            break;
        case protocol::DeviceResponse::kAnswer:
            OnAnswer(response.answer());
            break;
        case protocol::DeviceResponse::kSleep:
            OnSleep();
            break;
        case protocol::DeviceResponse::kError:
            OnError(response.error());
            break;
        case protocol::DeviceResponse::kChannels:
            OnChannels(response.channels());
            break;
        case protocol::DeviceResponse::kControl:
            OnControl(response.control());
            break;
        case protocol::DeviceResponse::kOffer:
            OnVoicesOffer(response.offer());
            break;
        default:
            DEBUG_PRINT("Ignored worker message %d.", response.message_case());
            break;
    }
}

void CloudflareSession::OnJoined(const protocol::DeviceJoined &joined) {
    link_->OnJoined();

    ice_servers_.clear();
    for (const auto &item : joined.ice_servers()) {
        webrtc::PeerConnectionInterface::IceServer server;
        server.urls.assign(item.urls().begin(), item.urls().end());
        server.username = item.username();
        server.password = item.credential();
        if (!server.urls.empty()) {
            ice_servers_.push_back(std::move(server));
        }
    }

    INFO_PRINT("Connected to the Cloudflare worker as %s in room(s) %s (%s, generation %u)",
               config_.uid.c_str(), Join(joined.rooms()).c_str(),
               protocol::DeviceState_Name(joined.state()).c_str(), joined.generation());

    // Replies to offers on the old connection are lost.
    unanswered_ = 0;
    if (!publishing_) {
        return;
    }
    // The network is back, so the media gets its time to follow.
    if (peer_down_since_) {
        peer_down_since_ = std::chrono::steady_clock::now();
    }
    // Without the generation of an answer in the token, the worker starts over and says so here.
    if (joined.state() == protocol::DEVICE_STATE_SLEEPING) {
        INFO_PRINT("The worker ended the publication while the device was away. Stopping the "
                   "stream.");
        Stop();
    } else if (peer_ && peer_->is_connected()) {
        // `ready` may have been lost with the old connection.
        SendReady();
    }
}

void CloudflareSession::OnWake() {
    if (publishing_) {
        // The worker repeats a wake when `ready` did not come in time.
        INFO_PRINT("The worker asked to publish again. Starting over.");
    } else {
        INFO_PRINT("Someone is watching. Publishing to Cloudflare.");
    }
    publishing_ = true;
    StartPublishing();
}

void CloudflareSession::OnAnswer(const protocol::PublishAnswer &answer) {
    unanswered_ = std::max(0, unanswered_ - 1);
    if (!peer_ || !offer_sent_ || unanswered_ > 0) {
        DEBUG_PRINT("Ignored the answer to an older offer (generation %u).", answer.generation());
        return;
    }
    generation_ = answer.generation();
    INFO_PRINT("Got the SFU answer (generation %u). Connecting.", generation_);
    peer_->SetRemoteSdp(answer.sdp(), "answer");
}

void CloudflareSession::OnSleep() {
    if (publishing_) {
        INFO_PRINT("Nobody is watching. Stopping the Cloudflare stream.");
    }
    Stop();
}

void CloudflareSession::OnError(const protocol::SignalError &error) {
    auto where = error.request().empty() ? std::string() : " for " + error.request();
    ERROR_PRINT("The Cloudflare worker reported %s%s: %s",
                protocol::ErrorCode_Name(error.code()).c_str(), where.c_str(),
                error.message().c_str());

    // NO_DATA_CHANNELS comes after the answer: the video still goes out, with no data channels.
    if (error.request() != "offer" || error.code() == protocol::ERROR_CODE_NO_DATA_CHANNELS) {
        return;
    }
    unanswered_ = std::max(0, unanswered_ - 1);
    if (!offer_sent_ || unanswered_ > 0) {
        return; // the reply to an older offer
    }
    if (error.code() == protocol::ERROR_CODE_WAKE_STALE) {
        // The worker sends a new wake if someone still watches.
        Stop();
    } else {
        RetryPublishing("the worker could not publish the offer", kPublishRetrySec);
    }
}

void CloudflareSession::OnChannels(const protocol::DeviceChannels &channels) {
    if (!peer_ || generation_ == 0 || unanswered_ > 0) {
        DEBUG_PRINT("Ignored data channels for an older offer.");
        return;
    }
    for (const auto &channel : channels.channels()) {
        auto role = RoleFromLabel(channel.label());
        if (!role) {
            continue;
        }
        // A reconnect sends the same channels again.
        if (!peer_->GetChannel(*role)) {
            peer_->CreateDataChannel(*role, static_cast<int>(channel.id()));
        }
    }
    INFO_PRINT("Opened the data channels (generation %u).", generation_);
}

void CloudflareSession::OnControl(const protocol::ControlChanged &control) {
    std::string controller;
    if (control.has_controller()) {
        controller = control.controller().room() + "/" + control.controller().viewer_id();
    }
    if (peer_) {
        peer_->SetAsker(controller);
    }
    link_->SetController(controller);
}

// -----------------------------------------------------------------------------
// Publishing
// -----------------------------------------------------------------------------

// The viewers' voices changed: the SFU's offer for this PeerConnection. The peer answers it, and
// the audio device plays what arrives, as with a viewer's microphone over MQTT.
void CloudflareSession::OnVoicesOffer(const protocol::SubscribeOffer &offer) {
    if (!peer_ || generation_ == 0 || unanswered_ > 0) {
        DEBUG_PRINT("Ignored an offer for an older publication.");
        return;
    }
    INFO_PRINT("Playing the voices of %d viewer(s).", offer.tracks_size());
    peer_->SetRemoteSdp(offer.sdp(), "offer");
}

void CloudflareSession::StartPublishing() {
    StopPublishing();
    auto publication = publication_;

    if (!peer_factory_) {
        ERROR_PRINT("The peer factory is not initialized.");
        return;
    }

    PeerConfig config;
    config.backend = SignalingBackend::Cloudflare;
    config.is_publisher = true;
    // The SFU is ICE-lite, so the offer needs no local candidates.
    config.has_candidates_in_sdp = false;
    config.no_data_channels = true;
    config.servers = ice_servers_;
    // The SFU may hold DTLS until the pair is nominated. Check often so that happens early.
    config.ice_check_interval_strong_connectivity = kNominationCheckMs;
    config.stable_writable_connection_ping_interval_ms = kNominationCheckMs;
    config.ice_inactive_timeout = kIceTimeoutMs;

    peer_ = peer_factory_->CreatePeerConnection(config);
    if (!peer_) {
        RetryPublishing("could not create the PeerConnection", kPublishRetrySec);
        return;
    }
    peer_->SetAsker(link_->controller());

    // Any channel puts an m=application section in the offer. The worker sends the ids of
    // _lossy, _reliable and reply after the answer.
    webrtc::DataChannelInit init;
    init.negotiated = true;
    init.id = 0;
    auto result = peer_->GetPeer()->CreateDataChannelOrError("server-events", &init);
    if (!result.ok()) {
        ERROR_PRINT("Could not add data channels to the offer: %s", result.error().message());
    }

    RtcPeer *raw_peer = peer_.get();
    peer_->OnLocalSdp([weak_self = weak_from_this(), publication, raw_peer](
                          const std::string &, const std::string &sdp, const std::string &type) {
        if (type == "answer") {
            // To the SFU's offer for the viewers' voices.
            auto self = weak_self.lock();
            if (!self) {
                return;
            }
            net::post(self->ioc_, [weak_self, publication, sdp]() {
                auto self = weak_self.lock();
                if (!self || publication != self->publication_) {
                    return;
                }
                protocol::DeviceRequest request;
                request.mutable_answer()->set_sdp(sdp);
                self->Send(request);
            });
            return;
        }
        if (type != "offer") {
            return;
        }
        // On the signaling thread, after the local description set the mids.
        protocol::DeviceRequest request;
        auto *offer = request.mutable_offer();
        offer->set_sdp(sdp);
        for (const auto &transceiver : raw_peer->LocalTracks()) {
            auto *track = offer->add_tracks();
            track->set_mid(*transceiver->mid());
            track->set_track_name(transceiver->sender()->track()->id());
        }
        auto self = weak_self.lock();
        if (!self) {
            return;
        }
        net::post(self->ioc_, [weak_self, publication, request]() mutable {
            auto self = weak_self.lock();
            if (!self || publication != self->publication_) {
                return;
            }
            if (request.offer().tracks().empty()) {
                self->RetryPublishing("the offer has no tracks", kPublishRetrySec);
                return;
            }
            request.mutable_offer()->set_data_channels(true);
            // With --no-audio there is nothing to play them on.
            request.mutable_offer()->set_voices(!self->config_.no_audio);
            if (self->Send(request)) {
                self->unanswered_++;
                self->offer_sent_ = true;
            }
        });
    });

    peer_->OnConnectionState([weak_self = weak_from_this(), publication](PeerState state) {
        auto self = weak_self.lock();
        if (!self) {
            return;
        }
        net::post(self->ioc_, [weak_self, publication, state]() {
            auto self = weak_self.lock();
            if (!self || publication != self->publication_) {
                return;
            }
            self->OnPeerState(state);
        });
    });

    peer_->CreateOffer();
    peer_down_since_ = std::chrono::steady_clock::now();
    MonitorPeer(publication);
}

void CloudflareSession::StopPublishing() {
    publication_++;
    health_timer_.cancel();
    retry_timer_.cancel();

    if (peer_) {
        peer_->Terminate();
        peer_ = nullptr;
    }

    generation_ = 0;
    offer_sent_ = false;
    ready_sent_ = false;
    peer_was_connected_ = false;
    peer_down_since_.reset();
}

void CloudflareSession::RetryPublishing(const std::string &reason, int delay_sec) {
    if (!publishing_) {
        return;
    }
    StopPublishing();
    ERROR_PRINT("Cloudflare publishing failed (%s), trying again in %ds", reason.c_str(),
                delay_sec);

    // A new offer starts a new generation. A sleep or wake meanwhile cancels the timer.
    retry_timer_.expires_after(std::chrono::seconds(delay_sec));
    retry_timer_.async_wait([weak_self = weak_from_this()](const boost::system::error_code &ec) {
        auto self = weak_self.lock();
        if (ec || !self || !self->publishing_) {
            return;
        }
        self->StartPublishing();
    });
}

void CloudflareSession::OnPeerState(PeerState state) {
    if (state == PeerState::kConnected) {
        peer_was_connected_ = true;
        peer_down_since_.reset();
        if (!ready_sent_) {
            INFO_PRINT("Publishing to Cloudflare (generation %u).", generation_);
            SendReady();
        }
    } else if (state == PeerState::kDisconnected) {
        peer_down_since_ = std::chrono::steady_clock::now();
    } else if (state == PeerState::kFailed) {
        RetryPublishing("the PeerConnection failed", 0);
    }
}

void CloudflareSession::MonitorPeer(uint64_t publication) {
    health_timer_.expires_after(std::chrono::seconds(kHealthIntervalSec));
    health_timer_.async_wait(
        [weak_self = weak_from_this(), publication](const boost::system::error_code &ec) {
            auto self = weak_self.lock();
            if (ec || !self || publication != self->publication_) {
                return;
            }

            if (!self->peer_ || self->peer_->is_expired()) {
                self->RetryPublishing("the PeerConnection closed", kPublishRetrySec);
                return;
            }

            if (self->peer_down_since_) {
                // Then ICE may still recover, and a new offer would not get through.
                bool network_is_out = self->peer_was_connected_ && !self->link_->CheckServer();
                // Before the first connect: the connect timeout. After: time for ICE to recover.
                auto limit = self->peer_was_connected_ ? kPeerDownGraceSec : kConnectTimeoutSec;
                auto down = std::chrono::steady_clock::now() - *self->peer_down_since_;
                if (!network_is_out && down >= std::chrono::seconds(limit)) {
                    self->RetryPublishing(self->peer_was_connected_
                                              ? "the PeerConnection dropped"
                                              : "the PeerConnection did not connect",
                                          0);
                    return;
                }
            }

            self->MonitorPeer(publication);
        });
}
