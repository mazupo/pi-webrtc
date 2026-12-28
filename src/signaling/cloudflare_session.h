#ifndef CLOUDFLARE_SESSION_H_
#define CLOUDFLARE_SESSION_H_

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <boost/asio.hpp>

#include "proto/cloudflare.pb.h"
#include "rtc/peer_factory.h"
#include "signaling/sfu_session.h"
#include "signaling/signaling_config.h"

// Publishes to Cloudflare Realtime through a cf-sfu-worker
// (https://github.com/mazupo/cf-sfu-worker). The worker sends `wake` when someone watches one of
// the device's rooms and `sleep` when nobody does; only then is there a PeerConnection.
class CloudflareSession : public SfuSession,
                          public std::enable_shared_from_this<CloudflareSession> {
  public:
    static std::shared_ptr<CloudflareSession> Create(SfuConfig config,
                                                     std::shared_ptr<PeerFactory> peer_factory,
                                                     boost::asio::io_context &ioc, SfuLink *link);
    CloudflareSession(SfuConfig config, std::shared_ptr<PeerFactory> peer_factory,
                      boost::asio::io_context &ioc, SfuLink *link);

    std::string SocketUrl(const std::string &url, const std::string &token) const override;
    void OnOpen() override;
    void OnMessage(const std::string &data) override;
    void OnSocketClosed(int code) override;
    void Stop() override;
    uint32_t generation() const override { return publishing_ ? generation_ : 0; }

  private:
    SfuLink *const link_;
    std::shared_ptr<PeerFactory> peer_factory_;
    SfuConfig config_;
    boost::asio::io_context &ioc_;
    boost::asio::steady_timer health_timer_, retry_timer_;
    webrtc::scoped_refptr<RtcPeer> peer_;
    std::vector<webrtc::PeerConnectionInterface::IceServer> ice_servers_;

    // From wake until sleep: the worker wants this device to publish.
    bool publishing_ = false;
    // The generation of the answer the PeerConnection uses, or 0 before the answer.
    uint32_t generation_ = 0;
    // Offers sent on this connection with no reply yet. Only the reply to the last offer counts.
    int unanswered_ = 0;
    bool offer_sent_ = false;
    bool ready_sent_ = false;
    bool peer_was_connected_ = false;
    // Not connected now, and since when.
    std::optional<std::chrono::steady_clock::time_point> peer_down_since_;
    // Callbacks of an older PeerConnection compare this and return.
    uint64_t publication_ = 0;

    bool Send(const protocol::DeviceRequest &request);
    void SendReady();

    // worker messages
    void OnJoined(const protocol::DeviceJoined &joined);
    void OnWake();
    void OnAnswer(const protocol::PublishAnswer &answer);
    void OnSleep();
    void OnError(const protocol::SignalError &error);
    void OnChannels(const protocol::DeviceChannels &channels);
    void OnControl(const protocol::ControlChanged &control);
    void OnVoicesOffer(const protocol::SubscribeOffer &offer);

    // publishing
    void StartPublishing();
    void StopPublishing();
    void RetryPublishing(const std::string &reason, int delay_sec);
    void OnPeerState(webrtc::PeerConnectionInterface::PeerConnectionState state);
    void MonitorPeer(uint64_t publication);
};

#endif // CLOUDFLARE_SESSION_H_
