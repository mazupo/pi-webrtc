#include "signaling/name_lookup.h"

#include <map>
#include <memory>
#include <utility>

namespace net = boost::asio;
using tcp = net::ip::tcp;

namespace {

struct Host {
    tcp::resolver::results_type addresses;
    bool looking_up = false;
};

} // namespace

void LookUp(net::io_context &ioc, const std::string &host, uint16_t port,
            OnAddressesFunc on_addresses) {
    static std::map<std::pair<std::string, uint16_t>, Host> hosts;
    auto &known = hosts[{host, port}];
    if (!known.addresses.empty()) {
        net::post(ioc, [on_addresses, addresses = known.addresses]() {
            on_addresses({}, addresses);
        });
        on_addresses = nullptr;
        if (known.looking_up) {
            return;
        }
    }

    known.looking_up = true;
    auto resolver = std::make_shared<tcp::resolver>(ioc);
    resolver->async_resolve(host, std::to_string(port),
                            [resolver, &known, on_addresses](const boost::system::error_code &ec,
                                                             tcp::resolver::results_type results) {
                                known.looking_up = false;
                                if (!ec) {
                                    known.addresses = results;
                                }
                                if (on_addresses) {
                                    on_addresses(ec, results);
                                }
                            });
}
