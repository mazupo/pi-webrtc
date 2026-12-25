#ifndef RTC_NETWORK_MONITOR_H_
#define RTC_NETWORK_MONITOR_H_

#include <memory>

#include <api/scoped_refptr.h>
#include <api/task_queue/pending_task_safety_flag.h>
#include <rtc_base/network.h>
#include <rtc_base/network_monitor.h>
#include <rtc_base/network_monitor_factory.h>

#include "common/network_monitor.h"

// Tells WebRTC about a network change at once. By itself it looks every 2 s.
class RtcNetworkMonitor : public webrtc::NetworkMonitorInterface {
  public:
    ~RtcNetworkMonitor() override;

    void Start() override;
    void Stop() override;
    // As WebRTC does without a monitor. It prefers Ethernet to Wi-Fi, and both to a VPN.
    InterfaceInfo GetInterfaceInfo(absl::string_view interface_name) override {
        return {webrtc::GetAdapterTypeFromName(interface_name)};
    }
    bool SupportsBindSocketToNetwork() const override { return true; }
    webrtc::NetworkBindingResult BindSocketToNetwork(int socket_fd,
                                                     const webrtc::IPAddress &address,
                                                     absl::string_view interface_name) override;

  private:
    webrtc::scoped_refptr<webrtc::PendingTaskSafetyFlag> safety_;
    std::unique_ptr<NetworkMonitor> monitor_;
};

class RtcNetworkMonitorFactory : public webrtc::NetworkMonitorFactory {
  public:
    webrtc::NetworkMonitorInterface *
    CreateNetworkMonitor(const webrtc::FieldTrialsView &field_trials) override {
        return new RtcNetworkMonitor();
    }
};

#endif // RTC_NETWORK_MONITOR_H_
