#ifndef SIGNALING_CONFIG_H_
#define SIGNALING_CONFIG_H_

#include <cstdint>
#include <string>
#include <vector>

struct MqttConfig {
    std::string host = "localhost";
    int port = 1883;
    bool tls = false;
    std::string username = "";
    std::string password = "";
    std::string uid = "";
};

struct WhepConfig {
    uint16_t port = 8080;
};

struct SfuConfig {
    std::string api_url = "";
    std::string api_key = "";
    std::vector<std::string> rooms;
    std::string uid = "";
    bool no_audio = false;
};

#endif // SIGNALING_CONFIG_H_
