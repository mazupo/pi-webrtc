#include <csignal>

#include <boost/asio/signal_set.hpp>

#include "common/latency_tracer.h"
#include "common/logging.h"
#include "common/utils.h"
#include "conductor.h"
#include "config.h"
#include "parser.h"
#include "recorder/recorder_manager.h"
#include "signaling/cloudflare_service.h"
#include "signaling/livekit_service.h"
#include "signaling/mqtt_service.h"
#include "signaling/whep_service.h"

namespace {

void Run(const AppConfig &args) {
    std::shared_ptr<Conductor> conductor = Conductor::Create(args);
    std::unique_ptr<RecorderManager> bg_recorder_mgr;
    std::shared_ptr<RecorderManager> ondemand_recorder_mgr;

    // Background recorder
    if ((args.record_mode == RecordMode::Background || args.record_mode == -1) &&
        utils::CreateFolder(args.recorder.path)) {
        bg_recorder_mgr = RecorderManager::Create(conductor->VideoSource(),
                                                  conductor->AudioSource(), args.recorder);
        DEBUG_PRINT("Background recorder is running!");
    }

    // On-demand recorder
    if (args.record_mode == RecordMode::OnDemand || args.record_mode == -1) {
        auto ondemand_config = args.recorder;
        ondemand_config.path = args.record_ondemand_path;
        if (utils::CreateFolder(ondemand_config.path)) {
            ondemand_recorder_mgr = RecorderManager::Create(
                conductor->VideoSource(), conductor->AudioSource(), ondemand_config, false);
            conductor->SetOnDemandRecorder(ondemand_recorder_mgr);
            DEBUG_PRINT("On-demand recorder is ready.");
        }
    }

    boost::asio::io_context ioc;
    auto work_guard = boost::asio::make_work_guard(ioc);

    std::vector<std::shared_ptr<SignalingService>> services;

    if (args.use_whep) {
        services.push_back(WhepService::Create(args.whep, conductor, ioc));
    }

    if (args.use_livekit) {
        services.push_back(LiveKitService::Create(args.livekit, conductor, ioc));
    }

    if (args.use_cloudflare) {
        services.push_back(CloudflareService::Create(args.cloudflare, conductor, ioc));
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
    bg_recorder_mgr.reset();
    if (ondemand_recorder_mgr) {
        ondemand_recorder_mgr->Stop();
    }
}

} // namespace

int main(int argc, char *argv[]) {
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
