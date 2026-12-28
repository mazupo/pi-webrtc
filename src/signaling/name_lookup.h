#ifndef NAME_LOOKUP_H_
#define NAME_LOOKUP_H_

#include <functional>
#include <string>

#include <boost/asio.hpp>

// Ends before TCP's next try at 7 s.
inline constexpr int kTcpConnectTimeoutSec = 4;

using OnAddressesFunc = std::function<void(const boost::system::error_code &ec,
                                           const boost::asio::ip::tcp::resolver::results_type &)>;

// Gives the last known addresses at once, and refreshes them. Call on the ioc thread.
void LookUp(boost::asio::io_context &ioc, const std::string &host, uint16_t port,
            OnAddressesFunc on_addresses);

#endif // NAME_LOOKUP_H_
