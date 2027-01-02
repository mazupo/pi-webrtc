#include <csignal>

#include <boost/asio/signal_set.hpp>

#include "common/latency_tracer.h"
#include "common/logging.h"
#include "conductor.h"
#include "config.h"
#include "parser.h"
#include "recorder/recorder_manager.h"
#include "signaling/mqtt_service.h"
#include "signaling/sfu_service.h"
#include "signaling/whep_service.h"

namespace {

void Run(const AppConfig &args) {
    std::shared_ptr<Conductor> conductor = Conductor::Create(args);
    std::vector<std::unique_ptr<RecorderManager>> bg_recorder_mgrs;
    std::shared_ptr<RecorderManager> ondemand_recorder_mgr;

    // All cameras make space together, also from recordings made without the list.
    std::vector<std::string> record_paths{args.recorder.path};
    std::vector<std::string> ondemand_paths{args.record_ondemand_path};
    for (const auto &camera : args.cameras) {
        record_paths.push_back(camera.recorder.path);
        ondemand_paths.push_back(camera.record_ondemand_path);
    }

    const bool background = args.record_mode != RecordMode::OnDemand;
    const bool ondemand = args.record_mode != RecordMode::Background;
    for (const auto &camera : conductor->CameraInstances()) {
        if (!camera.args.enable_record) {
            continue;
        }

        auto config = camera.args.recorder;
        config.rotated_paths = record_paths;
        if (background) {
            if (auto recorder = RecorderManager::Create(camera.capturer, conductor->AudioSource(),
                                                        camera.detection, config)) {
                bg_recorder_mgrs.push_back(std::move(recorder));
            }
        }

        // On demand, only the first recording camera records.
        if (ondemand && !ondemand_recorder_mgr) {
            config.path = camera.args.record_ondemand_path;
            config.rotated_paths = ondemand_paths;
            ondemand_recorder_mgr = RecorderManager::Create(
                camera.capturer, conductor->AudioSource(), camera.detection, config, false);
            conductor->SetOnDemandRecorder(ondemand_recorder_mgr);
        }
    }

    boost::asio::io_context ioc;
    auto work_guard = boost::asio::make_work_guard(ioc);

    std::vector<std::shared_ptr<SignalingService>> services;

    if (args.use_whep) {
        services.push_back(WhepService::Create(args.whep, conductor, ioc));
    }

    if (args.use_sfu) {
        services.push_back(SfuService::Create(args.sfu, conductor, ioc));
    }

    if (args.use_mqtt) {
        services.push_back(MqttService::Create(args.mqtt, conductor));
    }

    if (services.empty()) {
        ERROR_PRINT("No signaling service is running.");
        return;
    }

    for (auto &service : services) {
        service->Connect();
    }

    // Stopping on these lets the recorders finish their files.
    boost::asio::signal_set signals(ioc, SIGINT, SIGTERM);
    signals.async_wait([&ioc](const boost::system::error_code &error, int signal_number) {
        if (!error) {
            INFO_PRINT("Stopping on signal %d.", signal_number);
            ioc.stop();
        }
    });

    ioc.run();

    // Before the rest, which may take longer to stop.
    bg_recorder_mgrs.clear();
    if (ondemand_recorder_mgr) {
        ondemand_recorder_mgr->Stop();
    }
}

} // namespace

int main(int argc, char *argv[]) {
#if defined(JETSON_PLATFORM)
    // Jetson buffers need the EGL of the device, not of a desktop or ssh -X.
    unsetenv("DISPLAY");
#endif
    // OpenSSL raises it on a reset connection; libmosquitto stopped ignoring it in 2.0.15.
    std::signal(SIGPIPE, SIG_IGN);

    AppConfig args;
    try {
        Parser::ParseArgs(argc, argv, args);
    } catch (const std::exception &e) {
        ERROR_PRINT("%s", e.what());
        return 1;
    }

    if (args.latency_trace) {
        latency::Start(args.latency_trace_interval);
    }

    try {
        Run(args);
    } catch (const std::exception &e) {
        ERROR_PRINT("%s", e.what());
        return 1;
    }

    return 0;
}
