# Architecture

`pi-webrtc` is one process that pulls frames from a camera once and fans them out to two
consumers: the WebRTC encoder and the recorder. Everything else is arranged
around avoiding a second copy of that frame.

```mermaid
graph LR
    subgraph Capture
        CAM[Camera<br/>libcamera / libargus / V4L2 / RTSP]
        MIC[Microphone<br/>PulseAudio / ALSA]
    end

    subgraph Streams
        MAIN[Main stream]
        SUB[Sub stream<br/>optional]
    end

    subgraph WebRTC
        TRACK[Track source<br/>scale / DMA]
        ENC[Encoder<br/>V4L2 M2M / NVENC / OpenH264]
        PEER[Peer connections]
    end

    subgraph Recorder
        REC[RecorderManager<br/>background + on-demand]
        RENC[Encoder<br/>V4L2 M2M / NVENC / OpenH264]
        MP4[(MP4 + JPEG)]
    end

    subgraph Detection [Object detection, Jetson]
        DET[Model<br/>and tracker]
    end

    subgraph Signaling
        SIG[MQTT / WHEP / SFU]
    end

    CAM --> MAIN
    CAM -.-> SUB
    MAIN --> TRACK
    SUB -.-> TRACK
    MAIN --> REC
    SUB -.-> REC
    MIC --> PEER
    MIC --> REC
    TRACK --> ENC --> PEER
    MAIN -.-> DET
    SUB -.-> DET
    DET -.->|boxes| TRACK
    DET -.->|results| REC
    REC --> RENC --> MP4
    SIG <--> PEER
    PEER <--> CLIENT[Clients]
    SIG <--> CLIENT
```

## Capture

One capturer runs per camera, chosen by the `--camera` backend prefix — `LibcameraCapturer`,
`LibargusCapturer`, or `V4l2Capturer` — or by an `rtsp://` URL, which gets an `RtspCapturer`.
The RTSP capturer reads the stream with libavformat and decodes it with the hardware decoder
when `--hw-accel` finds one, or with libavcodec. Audio comes from `PaCapturer` (PulseAudio) or
`AlsaCapturer` (no PulseAudio, or `--force-alsa`).

When `--sub-width` and `--sub-height` are set, the camera produces a second, smaller stream
alongside the main one. `LibcameraCapturer` and `LibargusCapturer` can produce one. `--webrtc-source` and `--record-source` then decide which consumer gets
which, so you can record at full resolution while streaming a downscaled copy, or vice versa.
See [Sub-stream](../reference/configuration.md#sub-stream).

## WebRTC

`Conductor` owns the peer connection factory and the track sources. Which encoder is used
depends on `--hw-accel` and on the codecs the client offers — see
[Encoding](../media/encoding.md). With hardware acceleration, frames
move between decoder, scaler, and encoder as DMA buffers and never round-trip through the
CPU.

Each peer gets an `RtcChannel` DataChannel alongside its media, carrying snapshots, recording
control, file queries and transfers, camera controls, and — with `--enable-ipc` — arbitrary
application messages bridged to a local Unix socket.

## Recording

`RecorderManager` consumes the same frames the encoder does, so recording resolution is
unaffected by WebRTC's adaptive scaling. Up to two managers run at once: a background one
writing continuously to `--record-path`, and an on-demand one that clients start and stop over
the DataChannel. `VideoRecorder` encodes the frames the capturer delivers with the encoder the
codecs factory picks for the platform — the hardware one with `--hw-accel` where the device has
it, OpenH264 otherwise. Audio is encoded to AAC by `AudioRecorder` and muxed into the same MP4.

See [Recording](../recording/README.md).

## Object detection

On a Jetson, `ObjectDetection` runs one model per camera on its own thread: `JetsonDetector` with
TensorRT, then `NvMotTracker` with DeepStream. Both libraries are opened at run time. `BoxPainter`
draws on a copy of the live frame, and `DetectionRecorder` writes the subtitle track.

See [Object Detection](../object-detection/README.md).

## Signaling

`MqttService`, `WhepService` and `SfuService` all implement the same `SignalingService` interface — `Connect()` and `Disconnect()` — and any
combination can run at once on a shared `boost::asio::io_context`. They only carry the SDP and
ICE exchange — once a peer connects, media and DataChannel traffic flow directly.

Peer bookkeeping belongs to each service rather than the interface. `MqttService` and
`WhepService` serve many independent clients, so they each hold a `PeerRegistry` that keys peers by id and drops each one as soon as it expires. `SfuService` has no registry.
Every service reconnects on its own, so there is no lifecycle beyond connecting and tearing
down on destruction.

`SfuService` asks the server (`--sfu-url`) for an access token over `HttpClient` before each
connection, and connects again when the network changes. The token says which SFU the server
uses. `CloudflareSession` or `LiveKitSession` then does the handshake over the WebSocket and
publishes. A LiveKit token comes only from a server that runs its own LiveKit.

See [Signaling](../signaling/README.md).

## Platform

CMake detects the platform from `/etc/nv_tegra_release` or `/usr/bin/raspi-config` and
compiles in the matching capture and codec backends:

| | Raspberry Pi | Jetson |
|---|---|---|
| CSI capture | libcamera | libargus (EGL) |
| USB and RTSP capture | V4L2, RTSP | V4L2, RTSP |
| Hardware codec | V4L2 M2M (`/dev/video10-12`), H264 | NVENC, H264 + AV1 |
| Software codec | OpenH264 + libyuv | OpenH264 + libyuv |
