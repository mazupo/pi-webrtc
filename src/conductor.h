#ifndef CONDUCTOR_H_
#define CONDUCTOR_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <api/peer_connection_interface.h>
#include <rtc_base/thread.h>

#include "capturer/audio_capturer.h"
#include "capturer/video_capturer.h"
#include "config.h"
#include "ipc/endpoint_registry.h"
#include "request_handler.h"
#include "rtc/audio_device_bridge.h"
#include "rtc/peer_factory.h"
#include "rtc/rtc_peer.h"
#include "track/scale_track_source.h"
#include "tracker/object_detection.h"

struct CameraInstance {
    CameraConfig args;
    std::shared_ptr<VideoCapturer> capturer;
    std::shared_ptr<ObjectDetection> detection; // may be null
    webrtc::scoped_refptr<webrtc::VideoTrackInterface> video_track;
};

class Conductor : public PeerFactory {
  public:
    static std::shared_ptr<Conductor> Create(AppConfig args);

    Conductor(AppConfig args);
    ~Conductor() override;

    webrtc::scoped_refptr<RtcPeer> CreatePeerConnection(PeerConfig peer_config) override;
    std::optional<std::string> ResolveWebrtcAlias(const std::string &requested) const override;
    std::shared_ptr<AudioCapturer> AudioSource() const;
    const std::vector<CameraInstance> &CameraInstances() const;
    void EnsureTracksAdded(webrtc::scoped_refptr<RtcPeer> peer) override;
    RequestSink *GetRequestSink() const override;
    void SetOnDemandRecorder(std::shared_ptr<RecorderManager> recorder);

  private:
    AppConfig args;

    void InitializePeerConnectionFactory();
    void InitializeTracks();
    void InitializeDetection(CameraInstance &camera);
    void InitializeEndpointRegistry();
    void InitializeRequestHandler();
    void InitializeDataChannels(webrtc::scoped_refptr<RtcPeer> peer);

    void
    ApplyBitrateSettings(webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer_connection,
                         int min_kbps, int start_kbps, int max_kbps);
    void AddTracks(webrtc::scoped_refptr<RtcPeer> peer,
                   const std::optional<std::string> &camera_alias = std::nullopt);

    std::unique_ptr<webrtc::Thread> network_thread_;
    std::unique_ptr<webrtc::Thread> worker_thread_;
    std::unique_ptr<webrtc::Thread> signaling_thread_;

    bool use_alsa_audio_capture_ = false;
    std::shared_ptr<AudioCapturer> audio_capture_source_;
    webrtc::scoped_refptr<AudioDeviceBridge> adm_;
    webrtc::scoped_refptr<webrtc::PeerConnectionFactoryInterface> peer_connection_factory_;
    SctpFactory *sctp_factory_ = nullptr;
    webrtc::scoped_refptr<webrtc::AudioTrackInterface> audio_track_;
    std::vector<CameraInstance> camera_instances_;

    std::shared_ptr<EndpointRegistry> endpoint_registry_;
    std::unique_ptr<RequestHandler> request_handler_;
    DeliveryInbox delivery_inbox_;
};

#endif // CONDUCTOR_H_
