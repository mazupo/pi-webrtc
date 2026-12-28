#include "rtc/datachannel/sctp_factory.h"

#include <utility>

#include <api/task_queue/pending_task_safety_flag.h>
#include <api/units/time_delta.h>
#include <api/units/timestamp.h>
#include <media/sctp/dcsctp_transport.h>
#include <net/dcsctp/public/dcsctp_socket_factory.h>
#include <net/dcsctp/public/packet_observer.h>

namespace {

constexpr dcsctp::DurationMs kMaxResendWait(500);
constexpr auto kSilence = webrtc::TimeDelta::Millis(100);
constexpr auto kRepeatInterval = webrtc::TimeDelta::Millis(100);
constexpr int kRepeats = 10;
constexpr auto kSteadyInterval = webrtc::TimeDelta::Seconds(1);

// The SCTP packet format, RFC 9260.
constexpr size_t kHeaderSize = 12;
constexpr size_t kChunkHeaderSize = 4;
constexpr uint8_t kData = 0;
constexpr uint8_t kSack = 3;
constexpr uint8_t kUnordered = 0x04;

} // namespace

// Sends the last SACK again after a drop. An SFU then skips the lossy messages it still waits for,
// and sends the ones after them.
class SackRepeater : public dcsctp::PacketObserver {
  public:
    SackRepeater(dcsctp::DcSctpSocketCallbacks &callbacks, std::set<SackRepeater *> &repeaters)
        : callbacks_(callbacks),
          repeaters_(repeaters) {
        repeaters_.insert(this);
    }
    ~SackRepeater() override { repeaters_.erase(this); }

    void OnSentPacket(dcsctp::TimeMs, webrtc::ArrayView<const uint8_t> packet) override {
        if (packet.size() > kHeaderSize && packet[kHeaderSize] == kSack) {
            sack_.assign(packet.begin(), packet.end());
        }
    }

    void OnReceivedPacket(dcsctp::TimeMs, webrtc::ArrayView<const uint8_t> packet) override {
        size_t at = kHeaderSize;
        while (at + kChunkHeaderSize <= packet.size()) {
            size_t length = packet[at + 2] << 8 | packet[at + 3];
            if (length < kChunkHeaderSize) {
                return;
            }
            if (packet[at] == kData) {
                data_at_ = callbacks_.Now();
                if (!(packet[at + 1] & kUnordered)) {
                    steady_ = data_at_ - reliable_at_ < kSteadyInterval;
                    reliable_at_ = data_at_;
                }
            }
            at += (length + 3) / 4 * 4;
        }
    }

    // Repeats it until data arrives.
    void Start() {
        bool repeating = std::exchange(repeats_, kRepeats) > 0;
        if (!repeating) {
            Repeat();
        }
    }

  private:
    void Repeat() {
        auto silence = callbacks_.Now() - data_at_;
        // An SFU cannot skip lost reliable messages, and would send them even later.
        bool has_reliable = steady_ && data_at_ - reliable_at_ < kSteadyInterval;
        if (sack_.empty() || silence < kSilence || has_reliable) {
            repeats_ = 0;
        }
        if (repeats_ == 0) {
            return;
        }
        repeats_--;
        // Twice, as SCTP answers every second packet at once and a single one after 200 ms.
        callbacks_.SendPacketWithStatus(sack_);
        callbacks_.SendPacketWithStatus(sack_);
        webrtc::Thread::Current()->PostDelayedTask(webrtc::SafeTask(safety_.flag(),
                                                                    [this]() {
                                                                        Repeat();
                                                                    }),
                                                   kRepeatInterval);
    }

    dcsctp::DcSctpSocketCallbacks &callbacks_;
    std::set<SackRepeater *> &repeaters_;
    std::vector<uint8_t> sack_;
    webrtc::Timestamp data_at_ = webrtc::Timestamp::Zero();
    webrtc::Timestamp reliable_at_ = webrtc::Timestamp::Zero();
    // The last two reliable messages came close together.
    bool steady_ = false;
    int repeats_ = 0;
    webrtc::ScopedTaskSafety safety_;
};

namespace {

class SocketFactory : public dcsctp::DcSctpSocketFactory {
  public:
    explicit SocketFactory(std::set<SackRepeater *> &repeaters)
        : repeaters_(repeaters) {}

    std::unique_ptr<dcsctp::DcSctpSocketInterface>
    Create(absl::string_view log_prefix, dcsctp::DcSctpSocketCallbacks &callbacks,
           std::unique_ptr<dcsctp::PacketObserver>, const dcsctp::DcSctpOptions &options) override {
        auto quick = options;
        quick.max_timer_backoff_duration = kMaxResendWait;
        return DcSctpSocketFactory::Create(
            log_prefix, callbacks, std::make_unique<SackRepeater>(callbacks, repeaters_), quick);
    }

  private:
    std::set<SackRepeater *> &repeaters_;
};

} // namespace

SctpFactory::SctpFactory(webrtc::Thread *network_thread)
    : network_thread_(network_thread) {}

void SctpFactory::OnDropOver() {
    network_thread_->PostTask([this]() {
        for (auto *repeater : repeaters_) {
            repeater->Start();
        }
    });
}

std::unique_ptr<webrtc::SctpTransportInternal>
SctpFactory::CreateSctpTransport(const webrtc::Environment &env,
                                 webrtc::DtlsTransportInternal *transport) {
    return std::make_unique<webrtc::DcSctpTransport>(env, network_thread_, transport,
                                                     std::make_unique<SocketFactory>(repeaters_));
}

std::vector<uint8_t> SctpFactory::GenerateConnectionToken(const webrtc::Environment &env) {
    return webrtc::DcSctpTransport::GenerateConnectionToken(env);
}
