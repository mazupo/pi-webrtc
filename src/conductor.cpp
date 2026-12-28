#include "conductor.h"

#include <api/audio/builtin_audio_processing_builder.h>
#include <api/audio_codecs/builtin_audio_decoder_factory.h>
#include <api/audio_codecs/builtin_audio_encoder_factory.h>
#include <api/create_modular_peer_connection_factory.h>
#include <api/enable_media.h>
#include <api/environment/environment_factory.h>
#include <api/transport/bitrate_settings.h>
#include <api/video_codecs/video_decoder_factory_template.h>
#include <api/video_codecs/video_decoder_factory_template_dav1d_adapter.h>
#include <api/video_codecs/video_decoder_factory_template_libvpx_vp8_adapter.h>
#include <api/video_codecs/video_decoder_factory_template_libvpx_vp9_adapter.h>
#include <api/video_codecs/video_decoder_factory_template_open_h264_adapter.h>
#include <rtc_base/ssl_adapter.h>

#if defined(USE_LIBCAMERA_CAPTURE)
#include "capturer/libcamera_capturer.h"
#elif defined(USE_LIBARGUS_CAPTURE)
#include "capturer/libargus_capturer.h"
#endif
#include "capturer/alsa_capturer.h"
#include "capturer/pa_capturer.h"
#include "capturer/rtsp_capturer.h"
#include "capturer/v4l2_capturer.h"
#include "codecs/encoder_factory.h"
#include "common/logging.h"
#include "ipc/gamepad_endpoint.h"
#include "ipc/ipc_endpoint.h"
#include "rtc/drop_recovery.h"
#include "rtc/rtc_network_monitor.h"
#include "track/hw_scale_track_source.h"

std::shared_ptr<Conductor> Conductor::Create(AppConfig args) {
    auto ptr = std::make_shared<Conductor>(args);
    ptr->InitializePeerConnectionFactory();
    ptr->InitializeTracks();
    ptr->InitializeEndpointRegistry();
    ptr->InitializeRequestHandler();
    return ptr;
}

Conductor::Conductor(AppConfig args)
    : args(args) {}

Conductor::~Conductor() {
    // First, so no request runs while the rest shuts down.
    request_handler_ = nullptr;
    if (endpoint_registry_) {
        endpoint_registry_->StopAll();
    }
    audio_track_ = nullptr;
    video_track_ = nullptr;
    video_capture_source_ = nullptr;
    peer_connection_factory_ = nullptr;

    worker_thread_->BlockingCall([this]() {
        if (adm_) {
            adm_->Terminate();
        }
        adm_ = nullptr;
    });

    network_thread_->Stop();
    worker_thread_->Stop();
    signaling_thread_->Stop();
    webrtc::CleanupSSL();
}

std::shared_ptr<AudioCapturer> Conductor::AudioSource() const { return audio_capture_source_; }

std::shared_ptr<VideoCapturer> Conductor::VideoSource() const { return video_capture_source_; }

void Conductor::InitializeTracks() {
    if (!audio_track_ && !args.no_audio) {
        audio_capture_source_ = ([this]() -> std::shared_ptr<AudioCapturer> {
            if (args.no_audio) {
                INFO_PRINT("Audio capture is disabled.");
                return nullptr;
            } else if (use_alsa_audio_capture_) {
                INFO_PRINT("Use ALSA capturer.");
                return AlsaCapturer::Create(args.audio);
            } else {
                INFO_PRINT("Use PulseAudio capturer.");
                return PaCapturer::Create(args.audio);
            }
        })();

        if (!audio_capture_source_) {
            ERROR_PRINT("Audio capturer failed to initialize; skipping audio track creation.");
        } else if (!adm_) {
            ERROR_PRINT("Audio device module is not initialized; cannot set audio capturer.");
        } else {
            adm_->SetCapturer(audio_capture_source_);
        }

        auto options = peer_connection_factory_->CreateAudioSource(webrtc::AudioOptions());
        audio_track_ = peer_connection_factory_->CreateAudioTrack("audio_track", options.get());
    }

    if (!video_track_ && !args.camera.empty()) {
        video_capture_source_ = ([this]() -> std::shared_ptr<VideoCapturer> {
            if (args.camera_source == CameraSource::V4L2) {
                INFO_PRINT("Camera: Use v4l2 capturer.");
                return V4L2Capturer::Create(args.video);
            } else if (args.camera_source == CameraSource::Rtsp) {
                INFO_PRINT("Camera: Use RTSP capturer.");
                return RtspCapturer::Create(args.video);
            }
#if defined(USE_LIBCAMERA_CAPTURE)
            else if (args.camera_source == CameraSource::LibCamera) {
                INFO_PRINT("Camera: Use libcamera capturer.");
                return LibcameraCapturer::Create(args.video);
            }
#elif defined(USE_LIBARGUS_CAPTURE)
            else if (args.camera_source == CameraSource::LibArgus) {
                INFO_PRINT("Camera: Use libargus capturer.");
                return LibargusCapturer::Create(args.video);
            }
#endif
            ERROR_PRINT("Capturer is undefined.");
            return nullptr;
        })();

        video_track_source_ = ([this]() -> webrtc::scoped_refptr<ScaleTrackSource> {
            if (args.hw_accel) {
                if (auto source = HwScaleTrackSource::Create(
                        video_capture_source_, args.live_stream_idx, args.encoder.no_adaptive)) {
                    return source;
                }
            }
            return ScaleTrackSource::Create(video_capture_source_, args.live_stream_idx,
                                            args.encoder.no_adaptive);
        })();

        video_track_ =
            peer_connection_factory_->CreateVideoTrack(video_track_source_, "video_track");
    }
}

void Conductor::ApplyBitrateSettings(
    webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer_connection) {
    if (args.min_bitrate <= 0 && args.start_bitrate <= 0 && args.encoder.max_bitrate <= 0) {
        return;
    }

    webrtc::BitrateSettings settings;
    if (args.min_bitrate > 0) {
        settings.min_bitrate_bps = args.min_bitrate * 1000;
    }
    if (args.start_bitrate > 0) {
        settings.start_bitrate_bps = args.start_bitrate * 1000;
    }
    if (args.encoder.max_bitrate > 0) {
        settings.max_bitrate_bps = args.encoder.max_bitrate * 1000;
    }

    auto result = peer_connection->SetBitrate(settings);
    if (!result.ok()) {
        ERROR_PRINT("Failed to set the bitrate range, %s", result.message());
    }
}

void Conductor::AddTracks(webrtc::scoped_refptr<RtcPeer> peer) {
    auto peer_connection = peer->GetPeer();
    if (!peer_connection->GetSenders().empty()) {
        DEBUG_PRINT("Already add tracks.");
        return;
    }

    if (audio_track_) {
        auto audio_res = peer_connection->AddTrack(audio_track_, {args.uid});
        if (!audio_res.ok()) {
            ERROR_PRINT("Failed to add audio track, %s", audio_res.error().message());
        }
    }

    if (video_track_) {
        auto video_res = peer_connection->AddTrack(video_track_, {args.uid});
        if (!video_res.ok()) {
            ERROR_PRINT("Failed to add video track, %s", video_res.error().message());
            return;
        }

        auto video_sender_ = video_res.value();
        webrtc::RtpParameters parameters = video_sender_->GetParameters();
        parameters.degradation_preference = webrtc::DegradationPreference::MAINTAIN_FRAMERATE;

        if (!parameters.encodings.empty()) {
            if (args.min_bitrate > 0) {
                parameters.encodings[0].min_bitrate_bps = args.min_bitrate * 1000;
            }
            if (args.encoder.max_bitrate > 0) {
                parameters.encodings[0].max_bitrate_bps = args.encoder.max_bitrate * 1000;
            }
            parameters.encodings[0].max_framerate = video_capture_source_->fps();
            if (!args.encoder.scalability_mode.empty()) {
                parameters.encodings[0].scalability_mode = args.encoder.scalability_mode;
            }
        }
        auto set_res = video_sender_->SetParameters(parameters);
        if (!set_res.ok()) {
            ERROR_PRINT("Failed to set video sender parameters, %s", set_res.message());
        }
    }

    const bool audio_is_two_way = !peer->is_sfu_peer();
    for (auto &transceiver : peer_connection->GetTransceivers()) {
        if (!transceiver->sender() || !transceiver->sender()->track()) {
            continue;
        }

        auto direction = webrtc::RtpTransceiverDirection::kSendOnly;
        if (transceiver->media_type() == webrtc::MediaType::AUDIO && audio_is_two_way) {
            direction = webrtc::RtpTransceiverDirection::kSendRecv;
        }
        transceiver->SetDirectionWithError(direction);
    }
}

webrtc::scoped_refptr<RtcPeer> Conductor::CreatePeerConnection(PeerConfig config) {
    config.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;
    webrtc::PeerConnectionInterface::IceServer server;
    server.uri = args.stun_url;
    config.servers.push_back(server);

    if (!args.turn_url.empty()) {
        webrtc::PeerConnectionInterface::IceServer turn_server;
        turn_server.uri = args.turn_url;
        turn_server.username = args.turn_username;
        turn_server.password = args.turn_password;
        config.servers.push_back(turn_server);
    }

    config.timeout = args.peer_timeout;
    config.continual_gathering_policy = config.has_candidates_in_sdp
                                            ? webrtc::PeerConnectionInterface::GATHER_ONCE
                                            : webrtc::PeerConnectionInterface::GATHER_CONTINUALLY;
    auto peer = RtcPeer::Create(config);
    // When two offers cross, the viewer's can replace ours.
    config.enable_implicit_rollback = peer->can_renegotiate();
    webrtc::PeerConnectionDependencies deps(peer.get());
    // Terminate() releases the peer held here.
    deps.trials = DropRecoveryTrials([thread = signaling_thread_.get(), peer]() {
        thread->PostTask([peer]() {
            peer->OnDropOver();
        });
    });
    auto result = peer_connection_factory_->CreatePeerConnectionOrError(config, std::move(deps));

    if (!result.ok()) {
        DEBUG_PRINT("Peer connection is failed to create!");
        return nullptr;
    }

    peer->SetPeer(result.MoveValue());
    peer->SetSctpFactory(sctp_factory_);
    peer->SetEndpointRegistry(endpoint_registry_); // null unless --enable-ipc
    peer->SetRequestSink(request_handler_.get());
    ApplyBitrateSettings(peer->GetPeer());

    if (!config.no_data_channels) {
        InitializeDataChannels(peer);
    }

    if (!config.data_channel_only) {
        AddTracks(peer);
    }

    DEBUG_PRINT("Peer connection(%s) is created! ", peer->id().c_str());
    return peer;
}

void Conductor::EnsureTracksAdded(webrtc::scoped_refptr<RtcPeer> peer) { AddTracks(peer); }

std::optional<std::string> Conductor::ResolveWebrtcAlias(const std::string &requested) const {
    if (requested.empty() && video_track_) {
        return std::string();
    }
    return std::nullopt;
}

RequestSink *Conductor::GetRequestSink() const { return request_handler_.get(); }

void Conductor::SetOnDemandRecorder(std::shared_ptr<RecorderManager> recorder) {
    request_handler_->SetOnDemandRecorder(std::move(recorder));
}

void Conductor::InitializeDataChannels(webrtc::scoped_refptr<RtcPeer> peer) {
    if (peer->is_sfu_peer() && !peer->is_publisher()) {
        // A LiveKit subscriber peer opens via onDataChannel.
        return;
    }

    // Requests use _reliable, so it opens even without IPC.
    peer->CreateDataChannel(ChannelRole::Lossy);
    peer->CreateDataChannel(ChannelRole::Reliable);
}

void Conductor::InitializeRequestHandler() {
    request_handler_ = RequestHandler::Create(video_capture_source_, args.live_stream_idx,
                                              args.recorder.path, args.record_ondemand_path);
}

void Conductor::InitializePeerConnectionFactory() {
    webrtc::InitializeSSL();

    network_thread_ = webrtc::Thread::CreateWithSocketServer();
    worker_thread_ = webrtc::Thread::Create();
    signaling_thread_ = webrtc::Thread::Create();

    for (auto *thread : {network_thread_.get(), worker_thread_.get(), signaling_thread_.get()}) {
        if (!thread->Start()) {
            ERROR_PRINT("Thread start failed!");
            std::exit(EXIT_FAILURE);
        }
    }

    webrtc::Environment env = webrtc::CreateEnvironment(DropRecoveryTrials());

    worker_thread_->BlockingCall([&]() {
        use_alsa_audio_capture_ =
            !args.no_audio && (args.force_alsa || !PaCapturer::ServerRunning(args.audio));

        if (args.no_audio) {
            INFO_PRINT("Audio mode: dummy (no-audio)");
        } else if (use_alsa_audio_capture_) {
            INFO_PRINT("Audio mode: ALSA");
        } else {
            INFO_PRINT("Audio mode: PulseAudio");
        }

        const auto audio_layer = args.no_audio ? webrtc::AudioDeviceModule::kDummyAudio
                                 : use_alsa_audio_capture_
                                     ? webrtc::AudioDeviceModule::kLinuxAlsaAudio
                                     : webrtc::AudioDeviceModule::kLinuxPulseAudio;
        adm_ = AudioDeviceBridge::Create(audio_layer);
        if (!adm_ || adm_->Init() != 0) {
            ERROR_PRINT("Failed to initialize audio device.");
            std::exit(EXIT_FAILURE);
        }
    });

    webrtc::PeerConnectionFactoryDependencies deps;
    deps.env = env;
    deps.network_thread = network_thread_.get();
    deps.worker_thread = worker_thread_.get();
    deps.signaling_thread = signaling_thread_.get();
    deps.adm = adm_;
    deps.audio_encoder_factory = webrtc::CreateBuiltinAudioEncoderFactory();
    deps.audio_decoder_factory = webrtc::CreateBuiltinAudioDecoderFactory();
    deps.video_encoder_factory = CreateRtcEncoderFactory(args.encoder);
    deps.video_decoder_factory = std::make_unique<webrtc::VideoDecoderFactoryTemplate<
        webrtc::OpenH264DecoderTemplateAdapter, webrtc::LibvpxVp8DecoderTemplateAdapter,
        webrtc::LibvpxVp9DecoderTemplateAdapter, webrtc::Dav1dDecoderTemplateAdapter>>();
    deps.audio_processing_builder = std::make_unique<webrtc::BuiltinAudioProcessingBuilder>();
    deps.network_monitor_factory = std::make_unique<RtcNetworkMonitorFactory>();
    deps.network_controller_factory = std::make_unique<DropRecoveryFactory>();
    auto sctp_factory = std::make_unique<SctpFactory>(network_thread_.get());
    sctp_factory_ = sctp_factory.get();
    deps.sctp_factory = std::move(sctp_factory);

    webrtc::EnableMedia(deps);

    peer_connection_factory_ = webrtc::CreateModularPeerConnectionFactory(std::move(deps));
}

void Conductor::InitializeEndpointRegistry() {
    if (!args.enable_ipc) {
        return;
    }

    endpoint_registry_ = std::make_shared<EndpointRegistry>();
    endpoint_registry_->Add(IpcEndpoint::Create(args.socket_path));
    if (args.enable_gamepad) {
        endpoint_registry_->Add(GamepadEndpoint::Create(args.gamepad_socket_path));
    }

    endpoint_registry_->StartAll();
}
