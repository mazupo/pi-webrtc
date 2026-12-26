#ifndef MQTT_SERVICE_H_
#define MQTT_SERVICE_H_

#include "signaling/signaling_config.h"
#include "signaling/signaling_service.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mosquitto.h>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rtc/peer_factory.h"
#include "signaling/peer_registry.h"

class MqttService : public SignalingService {
  public:
    static std::shared_ptr<MqttService> Create(MqttConfig config,
                                               std::shared_ptr<PeerFactory> peer_factory);

    MqttService(MqttConfig config, std::shared_ptr<PeerFactory> peer_factory);
    ~MqttService() override;

    enum class TopicType {
        Offer,
        Answer,
        Ice,
        Unknown
    };

    void Connect() override;
    void Disconnect() override;

  private:
    std::shared_ptr<PeerFactory> peer_factory_;
    int port_;
    std::string uid_;
    std::string hostname_;
    std::string username_;
    std::string password_;
    std::shared_ptr<struct mosquitto> connection_;

    std::thread thread_;
    std::mutex stop_mutex_;
    std::condition_variable stop_cv_;
    std::atomic<bool> stopping_;
    // Used only by thread_.
    bool connected_;
    std::chrono::seconds reconnect_delay_;

    std::mutex publish_mutex_;
    bool holding_messages_;
    std::vector<std::pair<std::string, std::string>> held_messages_;

    std::mutex client_mutex_;
    std::unordered_map<std::string, std::string> client_id_to_peer_id_;
    std::unordered_map<std::string, std::string> peer_id_to_client_id_;

    PeerRegistry peer_registry_;

    webrtc::scoped_refptr<RtcPeer> CreatePeer(PeerConfig config);
    void OnPeerExpired(const std::string &peer_id);

    void OnRemoteSdp(const std::string &peer_id, const nlohmann::json &message);
    void OnRemoteIce(const std::string &peer_id, const nlohmann::json &message);
    void OnLocalSdp(const std::string &peer_id, const std::string &sdp, const std::string &type);
    void OnLocalIce(const std::string &peer_id, const std::string &sdp_mid,
                    const int sdp_mline_index, const std::string &candidate);

    void Run();
    std::string RunConnection();
    std::string ConnectClient();
    void Subscribe(const std::string &topic);
    void Unsubscribe(const std::string &topic);
    void Publish(const std::string &topic, const std::string &msg);
    void Send(const std::string &topic, const std::string &msg);
    void HoldMessages();
    void SendHeldMessages();
    void OnConnect(struct mosquitto *mosq, void *obj, int rc);
    void OnMessage(struct mosquitto *mosq, void *obj, const struct mosquitto_message *message);
    std::string FindClientId(const std::string &topic) const;
    std::string GetTopic(TopicType type, const std::string &client_id = "") const;
    std::string TopicTypeToString(TopicType type) const;
    TopicType FindTopicType(const std::string &topic) const;
};

#endif
