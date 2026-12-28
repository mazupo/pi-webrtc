#include "signaling/sfu_service.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <utility>

#include <nlohmann/json.hpp>

#include "common/json_field.h"
#include "common/logging.h"
#include "signaling/cloudflare_session.h"
#include "signaling/http_client.h"
#include "signaling/livekit_session.h"

namespace net = boost::asio;
namespace http = boost::beast::http;
using json = nlohmann::json;

namespace {

constexpr int kMinReconnectDelaySec = 1;
constexpr int kMaxReconnectDelaySec = 30;
constexpr int kSlowRetryCount = 4; // 16 s, then 30 s
constexpr int kApiTimeoutSec = 10;
constexpr int kCheckSec = 3;
constexpr int kLogInterval = 10;
// Not 1000/1001: those make the worker remove the device from its rooms.
constexpr int kCloseReconnecting = 3000;

// e.g. "401 key_invalid: This public key is not valid for this worker."
std::string DescribeFailure(const HttpClient::Response &res) {
    if (res.status == 0) {
        return res.body;
    }
    json obj = json::parse(res.body, nullptr, false);
    if (!obj.is_discarded() && obj.contains("error") && obj["error"].is_object()) {
        return std::to_string(res.status) + " " + StringField(obj["error"], "code") + ": " +
               StringField(obj["error"], "message");
    }
    return std::to_string(res.status) + " " + res.body;
}

// 128 random bits as hex. Only a connection with the same secret can replace this one.
std::string NewSecret() {
    std::random_device random;
    std::string out;
    for (int i = 0; i < 4; i++) {
        char part[9];
        std::snprintf(part, sizeof(part), "%08x", static_cast<unsigned>(random()));
        out += part;
    }
    return out;
}

} // namespace

std::shared_ptr<SfuService> SfuService::Create(SfuConfig config,
                                               std::shared_ptr<PeerFactory> peer_factory,
                                               net::io_context &ioc) {
    return std::make_shared<SfuService>(config, peer_factory, ioc);
}

SfuService::SfuService(SfuConfig config, std::shared_ptr<PeerFactory> peer_factory,
                       net::io_context &ioc)
    : peer_factory_(peer_factory),
      config_(config),
      ioc_(ioc),
      reconnect_timer_(ioc),
      check_timer_(ioc),
      secret_(NewSecret()) {
    token_url_ = config_.api_url + "/token";
}

SfuService::~SfuService() { Disconnect(); }

void SfuService::Connect() {
    route_ = CurrentRoute();
    network_monitor_ =
        std::make_unique<NetworkMonitor>([weak_self = weak_from_this(), &ioc = ioc_]() {
            net::post(ioc, [weak_self]() {
                auto self = weak_self.lock();
                if (self && !self->stopped_) {
                    self->OnNetworkChange();
                }
            });
        });
    StartConnection();
}

void SfuService::Disconnect() {
    stopped_ = true;
    network_monitor_ = nullptr;
    connection_++;
    reconnect_timer_.cancel();
    check_timer_.cancel();
    if (session_) {
        session_->Stop();
    }
    // A normal close: the server removes the device from its rooms right away.
    DropSocket(1000, "device stopped");
}

void SfuService::StartConnection() {
    if (stopped_) {
        return;
    }
    reconnect_pending_ = false;
    tried_at_ = std::chrono::steady_clock::now();
    RequestToken(++connection_);
}

void SfuService::RequestToken(uint64_t connection) {
    json body;
    body["device_id"] = config_.uid;
    body["room_ids"] = config_.rooms;
    body["can_subscribe"] = false;
    body["secret"] = secret_;
    // Keeps the stream across the reconnect.
    if (session_ && session_->generation() > 0) {
        body["generation"] = session_->generation();
    }

    HttpClient::Request request;
    request.method = http::verb::post;
    request.url = token_url_;
    request.body = body.dump();
    request.bearer_token = config_.api_key;
    request.timeout_sec = kApiTimeoutSec;

    HttpClient::Send(
        ioc_, std::move(request),
        [weak_self = weak_from_this(), connection](const HttpClient::Response &res) {
            auto self = weak_self.lock();
            if (!self || self->stopped_ || connection != self->connection_) {
                return;
            }

            if (!res.ok) {
                auto reason = DescribeFailure(res);
                if (res.status == 401) {
                    reason += " Check --sfu-key: it must be the server's device public key.";
                }
                self->ScheduleReconnect("no access token from " + self->token_url_ + ", " + reason,
                                        res.status == 0);
                return;
            }
            self->OnToken(connection, res.body);
        });
}

void SfuService::OnToken(uint64_t connection, const std::string &body) {
    json obj = json::parse(body, nullptr, false);
    auto token = StringField(obj, "token");
    auto url = StringField(obj, "url");
    if (token.empty() || url.empty()) {
        ScheduleReconnect("the token response has no token or url");
        return;
    }

    auto kind = StringField(obj, "kind");
    if (!session_ || kind != kind_) {
        if (session_) {
            session_->Stop();
        }
        session_ = CreateSession(kind);
        kind_ = kind;
    }
    if (!session_) {
        retry_count_ = std::max(retry_count_, kSlowRetryCount);
        ScheduleReconnect("this version does not support the server's SFU \"" + kind +
                          "\". Update pi-webrtc");
        return;
    }
    OpenSocket(connection, url, token);
}

std::shared_ptr<SfuSession> SfuService::CreateSession(const std::string &kind) {
    if (kind.empty()) {
        return CloudflareSession::Create(config_, peer_factory_, ioc_, this);
    }
    if (kind == "livekit") {
        return LiveKitSession::Create(config_, peer_factory_, ioc_, this);
    }
    return nullptr;
}

void SfuService::OpenSocket(uint64_t connection, const std::string &url, const std::string &token) {
    auto socket = WebSocketClient::Create(ioc_);
    socket_ = socket;

    socket->OnOpen([weak_self = weak_from_this(), connection]() {
        auto self = weak_self.lock();
        if (self && !self->stopped_ && connection == self->connection_) {
            self->server_ip_ = self->socket_->remote_ip();
            self->route_ = self->CurrentRoute();
            self->session_->OnOpen();
        }
    });
    socket->OnMessage([weak_self = weak_from_this(), connection](const std::string &data) {
        auto self = weak_self.lock();
        if (self && !self->stopped_ && connection == self->connection_) {
            self->session_->OnMessage(data);
        }
    });
    socket->OnClose(
        [weak_self = weak_from_this(), connection](int code, const std::string &reason) {
            auto self = weak_self.lock();
            if (self && !self->stopped_ && connection == self->connection_) {
                self->OnSocketClosed(code, reason);
            }
        });

    DEBUG_PRINT("Connecting to the SFU server at %s", url.c_str());
    // The token is base64url, so it needs no escaping.
    socket->Open(session_->SocketUrl(url, token));
}

void SfuService::OnSocketClosed(int code, const std::string &reason) {
    socket_ = nullptr;
    session_->OnSocketClosed(code);
    ScheduleReconnect(code != 0 ? "the server closed the connection, " + std::to_string(code) +
                                      " " + reason
                                : reason);
}

void SfuService::OnNetworkChange() {
    auto route = CurrentRoute();
    bool is_new = !route.empty() && route != route_;
    route_ = route;

    if (joined_connection_ == connection_) {
        if (IsAddressUp(socket_->local_ip())) {
            if (is_new) {
                CheckSocket();
            }
            return;
        }
        // Without its address, it takes a while to fail.
        if (!IsAddressUp(LocalAddressTo(server_ip_))) {
            return;
        }
    } else if (!is_new) {
        return;
    }
    INFO_PRINT("The network changed. Connecting to the SFU server again.");
    StartOver();
}

// The socket now sends through the new route, where another router may drop its packets.
void SfuService::CheckSocket() {
    socket_->Ping();
    check_timer_.expires_after(std::chrono::seconds(kCheckSec));
    check_timer_.async_wait([weak_self = weak_from_this(),
                             connection = connection_](const boost::system::error_code &ec) {
        auto self = weak_self.lock();
        if (ec || !self || connection != self->connection_ || !self->socket_->is_stuck()) {
            return;
        }
        INFO_PRINT("The new network drops the old connection. Connecting to the SFU server again.");
        self->StartOver();
    });
}

void SfuService::StartOver() {
    // The failures on the old network do not count.
    retry_count_ = 0;
    connection_++;
    reconnect_timer_.cancel();
    DropSocket(kCloseReconnecting, "reconnecting");
    StartConnection();
}

std::string SfuService::CurrentRoute() const {
    std::string route;
    for (const auto &remote :
         {server_ip_, std::string(kBeyondRouterIpv4), std::string(kBeyondRouterIpv6)}) {
        auto local = LocalAddressTo(remote);
        if (IsAddressUp(local)) {
            route += local + " ";
        }
    }
    return route;
}

void SfuService::ScheduleReconnect(const std::string &reason, bool unreachable) {
    if (stopped_ || reconnect_pending_) {
        return;
    }
    reconnect_pending_ = true;
    connection_++;
    // The session stays, so the stream goes on while reconnecting.
    DropSocket(kCloseReconnecting, "reconnecting");

    int delay = kMinReconnectDelaySec;
    // Longer waits spare a busy server. During an outage they only delay the way back.
    if (!unreachable) {
        delay = std::min(delay << std::min(retry_count_, 5), kMaxReconnectDelaySec);
        retry_count_++;
    }

    // So devices do not all return at once.
    int jitter_ms = std::random_device{}() % 500;
    if (!unreachable || unreachable_count_++ % kLogInterval == 0) {
        ERROR_PRINT("SFU server connection failed (%s), reconnecting in %d.%03ds", reason.c_str(),
                    delay, jitter_ms);
    }

    reconnect_timer_.expires_after(std::chrono::milliseconds(delay * 1000 + jitter_ms));
    reconnect_timer_.async_wait(
        [weak_self = weak_from_this()](const boost::system::error_code &ec) {
            auto self = weak_self.lock();
            if (ec || !self) {
                return;
            }
            self->StartConnection();
        });
}

void SfuService::DropSocket(int code, const std::string &reason) {
    if (!socket_) {
        return;
    }
    // Its callbacks belong to an older connection now and are ignored.
    auto socket = std::move(socket_);
    socket_ = nullptr;
    socket->Close(code, reason);
}

// -----------------------------------------------------------------------------
// SfuLink
// -----------------------------------------------------------------------------

bool SfuService::Send(const std::string &data) {
    if (!socket_ || !socket_->is_open()) {
        DEBUG_PRINT("Not connected to the SFU server, a request is not sent.");
        return false;
    }
    socket_->Send(data);
    return true;
}

void SfuService::StartPing(const std::string &frame, bool text, int interval_sec, int timeout_sec) {
    if (socket_) {
        socket_->StartPing(frame, text, interval_sec, timeout_sec);
    }
}

void SfuService::OnJoined() {
    retry_count_ = 0;
    unreachable_count_ = 0;
    joined_connection_ = connection_;
}

void SfuService::OnMediaLost(const std::string &reason) {
    if (joined_connection_ == connection_) {
        ScheduleReconnect(reason);
    }
}

bool SfuService::CheckServer() {
    if (joined_connection_ != connection_) {
        return false;
    }
    if (socket_->is_stuck()) {
        INFO_PRINT("The SFU server does not answer. Connecting again.");
        StartOver();
        return false;
    }
    socket_->Ping();
    return true;
}

void SfuService::OnMediaBack() {
    if (joined_connection_ == connection_) {
        return;
    }
    // One that just began gets through too.
    if (std::chrono::steady_clock::now() - tried_at_ > std::chrono::seconds(1)) {
        StartOver();
    }
}

void SfuService::OnIdInUse() {
    ERROR_PRINT("Another connection to the SFU server uses --uid=%s. Give every device its own "
                "--uid. This device tries again in a while.",
                config_.uid.c_str());
    retry_count_ = std::max(retry_count_, kSlowRetryCount);
}

void SfuService::SetController(const std::string &controller) {
    // The server repeats it on reconnect, so only a change counts.
    if (controller == controller_) {
        return;
    }
    auto previous = std::exchange(controller_, controller);
    if (controller.empty()) {
        INFO_PRINT("No viewer controls this device.");
    } else {
        INFO_PRINT("Viewer %s controls this device.", controller.c_str());
    }
    // Only the controller may ask, so losing control is leaving.
    auto *sink = peer_factory_ ? peer_factory_->GetRequestSink() : nullptr;
    if (sink && !previous.empty()) {
        sink->OnAskerGone(previous);
    }
}
