#ifndef NAME_LOOKUP_H_
#define NAME_LOOKUP_H_

#include <functional>
#include <string>

#include <boost/asio.hpp>

// TCP tries after 0, 1 and 3 s. During an outage, a new connection then gets through sooner than
// the next try.
inline constexpr int kConnectTimeoutSec = 4;

using OnAddressesFunc = std::function<void(const boost::system::error_code &ec,
                                           const boost::asio::ip::tcp::resolver::results_type &)>;

// Finds the addresses of a host. From the second time on it gives the last ones at once, and looks
// them up again meanwhile: during an outage that takes 10 s or more. Call it on the ioc thread.
void LookUp(boost::asio::io_context &ioc, const std::string &host, uint16_t port,
            OnAddressesFunc on_addresses);

#endif // NAME_LOOKUP_H_
