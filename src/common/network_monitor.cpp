#include "common/network_monitor.h"

#include <cerrno>
#include <cstring>
#include <utility>

#include <ifaddrs.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netdb.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include "common/logging.h"

namespace {

// One change comes as several messages.
constexpr int kSettleMs = 50;

int OpenNetlink() {
    int fd = ::socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    sockaddr_nl addr{};
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_IFADDR |
                     RTMGRP_IPV6_ROUTE;
    if (fd < 0 || ::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ERROR_PRINT("Cannot watch the network for changes: %s", strerror(errno));
    }
    return fd;
}

std::string ToString(const sockaddr *address) {
    char host[NI_MAXHOST] = "";
    socklen_t size =
        address->sa_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
    ::getnameinfo(address, size, host, sizeof(host), nullptr, 0, NI_NUMERICHOST);
    return host;
}

} // namespace

std::string LocalAddressTo(const std::string &remote) {
    addrinfo hints{};
    hints.ai_flags = AI_NUMERICHOST;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo *target = nullptr;
    if (remote.empty() || ::getaddrinfo(remote.c_str(), "9", &hints, &target) != 0) {
        return "";
    }
    // Connecting a UDP socket only picks the route.
    std::string address;
    int fd = ::socket(target->ai_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_storage local{};
    socklen_t size = sizeof(local);
    if (fd >= 0 && ::connect(fd, target->ai_addr, target->ai_addrlen) == 0 &&
        ::getsockname(fd, reinterpret_cast<sockaddr *>(&local), &size) == 0) {
        address = ToString(reinterpret_cast<sockaddr *>(&local));
    }
    if (fd >= 0) {
        ::close(fd);
    }
    ::freeaddrinfo(target);
    return address;
}

std::string InterfaceOf(const std::string &address) {
    ifaddrs *list = nullptr;
    if (::getifaddrs(&list) != 0) {
        return "";
    }
    std::string name;
    for (auto *item = list; item && name.empty(); item = item->ifa_next) {
        auto *found = item->ifa_addr;
        if (found && (found->sa_family == AF_INET || found->sa_family == AF_INET6) &&
            (item->ifa_flags & IFF_RUNNING) && ToString(found) == address) {
            name = item->ifa_name;
        }
    }
    ::freeifaddrs(list);
    return name;
}

bool IsAddressUp(const std::string &address) { return !InterfaceOf(address).empty(); }

NetworkMonitor::NetworkMonitor(std::function<void()> on_change)
    : on_change_(std::move(on_change)),
      netlink_fd_(OpenNetlink()),
      stop_fd_(::eventfd(0, EFD_CLOEXEC)),
      worker_(std::make_unique<Worker>("NetworkMonitor", [this]() {
          Wait();
      })) {
    worker_->Run();
}

NetworkMonitor::~NetworkMonitor() {
    ::eventfd_write(stop_fd_, 1);
    worker_.reset();
    ::close(stop_fd_);
    ::close(netlink_fd_);
}

void NetworkMonitor::Wait() {
    pollfd fds[] = {{netlink_fd_, POLLIN, 0}, {stop_fd_, POLLIN, 0}};
    bool is_changed = false;
    while (::poll(fds, 2, is_changed ? kSettleMs : -1) > 0) {
        if (fds[1].revents) {
            return;
        }
        char buffer[8192];
        while (::recv(netlink_fd_, buffer, sizeof(buffer), 0) > 0) {
        }
        is_changed = true;
    }
    if (is_changed) {
        on_change_();
    }
}
