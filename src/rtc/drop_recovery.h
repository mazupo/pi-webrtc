#ifndef DROP_RECOVERY_H_
#define DROP_RECOVERY_H_

#include <functional>
#include <memory>

#include <api/field_trials_view.h>
#include <api/transport/goog_cc_factory.h>

// Runs on the worker thread when packets arrive again after a drop.
using OnDropOverFunc = std::function<void()>;

// Turns on the factory below and carries its callback.
std::unique_ptr<webrtc::FieldTrialsView> DropRecoveryTrials(OnDropOverFunc on_drop_over = nullptr);

// WebRTC's bandwidth estimate, which does not take a drop for a slow network.
class DropRecoveryFactory : public webrtc::GoogCcNetworkControllerFactory {
  public:
    std::unique_ptr<webrtc::NetworkControllerInterface>
    Create(webrtc::NetworkControllerConfig config) override;
};

#endif // DROP_RECOVERY_H_
