#ifndef SFU_SERVICE_H_
#define SFU_SERVICE_H_

#include <chrono>
#include <memory>
#include <string>

#include <boost/asio.hpp>

#include "common/network_monitor.h"
#include "rtc/peer_factory.h"
#include "signaling/sfu_session.h"
#include "signaling/signaling_config.h"
#include "signaling/signaling_service.h"
#include "signaling/websocket_client.h"

// Connects to an SFU through the server at --sfu-url. The session does the rest.
class SfuService : public SignalingService,
                   public SfuLink,
                   public std::enable_shared_from_this<SfuService> {
  public:
    static std::shared_ptr<SfuService> Create(SfuConfig config,
                                              std::shared_ptr<PeerFactory> peer_factory,
                                              boost::asio::io_context &ioc);
    SfuService(SfuConfig config, std::shared_ptr<PeerFactory> peer_factory,
               boost::asio::io_context &ioc);
    ~SfuService() override;

    void Connect() override;
    void Disconnect() override;

    // SfuLink implementation.
    bool Send(const std::string &data) override;
    void StartPing(const std::string &frame, bool text, int interval_sec, int timeout_sec) override;
    void OnJoined() override;
    void Reconnect(const std::string &reason) override { ScheduleReconnect(reason); }
    void OnMediaLost(const std::string &reason) override;
    bool CheckServer() override;
    void OnMediaBack() override;
    void OnIdInUse() override;
    void SetController(const std::string &controller) override;
    const std::string &controller() const override { return controller_; }

  private:
    std::shared_ptr<PeerFactory> peer_factory_;
    SfuConfig config_;
    boost::asio::io_context &ioc_;
    boost::asio::steady_timer reconnect_timer_, check_timer_;
    std::shared_ptr<WebSocketClient> socket_;
    std::unique_ptr<NetworkMonitor> network_monitor_;
    std::shared_ptr<SfuSession> session_;
    // Which SFU the server uses, as its token says. Empty is a cf-sfu-worker.
    std::string kind_;

    std::string token_url_;
    // Sent with each token request. Another process with this --uid has another one.
    const std::string secret_;
    int retry_count_ = 0;
    // Tries in a row that did not reach the server.
    int unreachable_count_ = 0;
    bool stopped_ = false;
    bool reconnect_pending_ = false;
    std::chrono::steady_clock::time_point tried_at_;
    // Callbacks of an older connection compare this and return.
    uint64_t connection_ = 0;
    // The last one that the server let in.
    uint64_t joined_connection_ = 0;
    // Where the server was last reached, and the local addresses that led there and out.
    std::string server_ip_;
    std::string route_;
    std::string controller_;

    void StartConnection();
    void RequestToken(uint64_t connection);
    void OnToken(uint64_t connection, const std::string &body);
    std::shared_ptr<SfuSession> CreateSession(const std::string &kind);
    void OpenSocket(uint64_t connection, const std::string &url, const std::string &token);
    void OnSocketClosed(int code, const std::string &reason);
    void OnNetworkChange();
    void CheckSocket();
    void StartOver();
    std::string CurrentRoute() const;
    void ScheduleReconnect(const std::string &reason, bool unreachable = false);
    void DropSocket(int code, const std::string &reason);
};

#endif // SFU_SERVICE_H_
