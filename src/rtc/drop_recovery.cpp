#include "rtc/drop_recovery.h"

#include <string>
#include <utility>
#include <vector>

#include <modules/congestion_controller/goog_cc/goog_cc_network_control.h>

#include "common/logging.h"

namespace {

// A drop loses every packet for this long, and at least this many.
constexpr auto kDropTime = webrtc::TimeDelta::Millis(250);
constexpr int kDropPackets = 10;

class Trials : public webrtc::FieldTrialsView {
  public:
    explicit Trials(OnDropOverFunc on_drop_over)
        : on_drop_over_(std::move(on_drop_over)) {}

    std::string Lookup(absl::string_view key) const override {
        bool enabled = key == "WebRTC-Bwe-InjectedCongestionController" ||
                       // Key frames skip the queue.
                       key == "WebRTC-Pacer-KeyframeFlushing";
        return enabled ? "Enabled" : "";
    }
    std::unique_ptr<webrtc::FieldTrialsView> CreateCopy() const override {
        return std::make_unique<Trials>(on_drop_over_);
    }

    const OnDropOverFunc on_drop_over_;
};

class DropRecoveryController : public webrtc::GoogCcNetworkController {
  public:
    explicit DropRecoveryController(const webrtc::NetworkControllerConfig &config)
        : GoogCcNetworkController(config, webrtc::GoogCcConfig()),
          on_drop_over_(static_cast<const Trials &>(config.env.field_trials()).on_drop_over_) {}

    webrtc::NetworkControlUpdate
    OnTransportPacketsFeedback(webrtc::TransportPacketsFeedback report) override {
        for (const auto &packet : report.packet_feedbacks) {
            auto sent = packet.sent_packet.send_time;
            bool in_drop = lost_ >= kDropPackets && sent - last_arrived_ > kDropTime;
            if (in_drop) {
                drop_end_ = sent;
            }
            if (!packet.IsReceived()) {
                lost_++;
                continue;
            }
            if (in_drop) {
                DEBUG_PRINT("Packets arrive again after %d ms.",
                            static_cast<int>((sent - last_arrived_).ms()));
                if (on_drop_over_) {
                    on_drop_over_();
                }
            }
            last_arrived_ = sent;
            lost_ = 0;
        }
        std::erase_if(report.packet_feedbacks, [this](const webrtc::PacketResult &packet) {
            return !packet.IsReceived() && packet.sent_packet.send_time <= drop_end_;
        });
        return GoogCcNetworkController::OnTransportPacketsFeedback(std::move(report));
    }

  private:
    const OnDropOverFunc on_drop_over_;
    int lost_ = 0; // since last_arrived_
    webrtc::Timestamp last_arrived_ = webrtc::Timestamp::PlusInfinity();
    webrtc::Timestamp drop_end_ = webrtc::Timestamp::MinusInfinity();
};

} // namespace

std::unique_ptr<webrtc::FieldTrialsView> DropRecoveryTrials(OnDropOverFunc on_drop_over) {
    return std::make_unique<Trials>(std::move(on_drop_over));
}

std::unique_ptr<webrtc::NetworkControllerInterface>
DropRecoveryFactory::Create(webrtc::NetworkControllerConfig config) {
    return std::make_unique<DropRecoveryController>(config);
}
