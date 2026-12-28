#ifndef SCTP_FACTORY_H_
#define SCTP_FACTORY_H_

#include <memory>
#include <set>
#include <vector>

#include <api/transport/sctp_transport_factory_interface.h>
#include <rtc_base/thread.h>

class SackRepeater;

// Data channels that recover soon after a drop.
class SctpFactory : public webrtc::SctpTransportFactoryInterface {
  public:
    explicit SctpFactory(webrtc::Thread *network_thread);

    void OnDropOver();

    // SctpTransportFactoryInterface implementation.
    std::unique_ptr<webrtc::SctpTransportInternal>
    CreateSctpTransport(const webrtc::Environment &env,
                        webrtc::DtlsTransportInternal *transport) override;
    std::vector<uint8_t> GenerateConnectionToken(const webrtc::Environment &env) override;

  private:
    webrtc::Thread *const network_thread_;
    // Network thread only.
    std::set<SackRepeater *> repeaters_;
};

#endif // SCTP_FACTORY_H_
