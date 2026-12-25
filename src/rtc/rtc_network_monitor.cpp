#include "rtc/rtc_network_monitor.h"

#include <string>

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>

#include <rtc_base/thread.h>

RtcNetworkMonitor::~RtcNetworkMonitor() { Stop(); }

// On the network thread, as Stop() is.
void RtcNetworkMonitor::Start() {
    if (monitor_) {
        return;
    }
    safety_ = webrtc::PendingTaskSafetyFlag::Create();
    monitor_ = std::make_unique<NetworkMonitor>(
        [this, thread = webrtc::Thread::Current(), safety = safety_]() {
            thread->PostTask(webrtc::SafeTask(safety, [this]() {
                InvokeNetworksChangedCallback();
            }));
        });
}

// Keeps a socket on the interface of the default route, also after another one gets that route.
// The others stay free: a VPN may take their packets, and Docker's interface leads nowhere.
webrtc::NetworkBindingResult
RtcNetworkMonitor::BindSocketToNetwork(int socket_fd, const webrtc::IPAddress &address,
                                       absl::string_view interface_name) {
    const bool is_ipv4 = address.family() == AF_INET;
    // Not by address: with IPv6, the system may prefer another one of the same interface.
    if (InterfaceOf(LocalAddressTo(is_ipv4 ? kBeyondRouterIpv4 : kBeyondRouterIpv6)) !=
        interface_name) {
        return webrtc::NetworkBindingResult::NOT_IMPLEMENTED;
    }
    uint32_t index = htonl(::if_nametoindex(std::string(interface_name).c_str()));
    if (is_ipv4) {
        ::setsockopt(socket_fd, IPPROTO_IP, IP_UNICAST_IF, &index, sizeof(index));
    } else {
        ::setsockopt(socket_fd, IPPROTO_IPV6, IPV6_UNICAST_IF, &index, sizeof(index));
    }
    // WebRTC still has to bind the address.
    return webrtc::NetworkBindingResult::NOT_IMPLEMENTED;
}

void RtcNetworkMonitor::Stop() {
    if (safety_) {
        safety_->SetNotAlive();
    }
    monitor_ = nullptr;
}
