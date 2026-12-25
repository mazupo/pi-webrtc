#ifndef NETWORK_MONITOR_H_
#define NETWORK_MONITOR_H_

#include <functional>
#include <memory>
#include <string>

#include "common/worker.h"

// Nobody has these addresses. They lead to the default routes.
inline constexpr char kBeyondRouterIpv4[] = "192.0.2.1";
inline constexpr char kBeyondRouterIpv6[] = "2001:db8::1";

// The local address that would reach `remote` now, or empty. It sends nothing.
std::string LocalAddressTo(const std::string &remote);

// The running interface that has this address, or empty.
std::string InterfaceOf(const std::string &address);

// Whether a running interface has this address.
bool IsAddressUp(const std::string &address);

// Calls back on its own thread when an address or a route of this device changes.
class NetworkMonitor {
  public:
    explicit NetworkMonitor(std::function<void()> on_change);
    ~NetworkMonitor();

    NetworkMonitor(const NetworkMonitor &) = delete;
    NetworkMonitor &operator=(const NetworkMonitor &) = delete;

  private:
    std::function<void()> on_change_;
    int netlink_fd_ = -1;
    int stop_fd_ = -1;
    std::unique_ptr<Worker> worker_;

    void Wait();
};

#endif // NETWORK_MONITOR_H_
