# Multiple Cameras

Stream several cameras from one device. Run all of them in one pi-webrtc process, or run one process per camera.

## One process for all cameras

Add a `cameras:` list to the [config file](../reference/configuration.md#config-file). The cameras share one `uid` and one WHEP port. Each camera starts from the global options, and can set its own.

```yaml
uid: home-jetson-orin

cameras:
  - camera: libargus:0
    alias: front
    fps: 60
    width: 1920
    height: 1080
    sub-width: 720
    sub-height: 480
    webrtc-source: sub
  - camera: libargus:1
    alias: side
    fps: 60
    width: 1280
    height: 720
    webrtc: false

record-path: /home/nx/video
use-whep: true
whep-port: 8080
```

These keys only work in the list:

| Key | Default | Description |
|---|---|---|
| `alias` | `cam0`, `cam1`, ... | The camera name. Up to 32 letters, digits, `-` or `_`. It must be unique, and it cannot be `sessions`. |
| `webrtc` | `true` | Stream this camera over WebRTC. |
| `record` | `true` | Record this camera. |
| `detect` | `true` | Detect objects on this camera, if there is a [`--detector-config`](../reference/configuration.md#object-detection-and-tracking). |

A camera can also set `camera`, `fps`, `width`, `height`, `rotation`, `v4l2-format`, `sub-width`, `sub-height`, `record-source`, `webrtc-source`, `detector-config`, `tracker-config` and the [image controls](../reference/configuration.md#image-controls) except `tuning-file`.

In this example:

- The recordings are in `/home/nx/video/front/` and `/home/nx/video/side/`.
- `http://<device-ip>:8080/front` plays the front camera over WHEP. The side camera has no WHEP path, because it has `webrtc: false`.

Over MQTT and an SFU, a viewer gets every camera with `webrtc: true` at once, each as its own stream. [`--max-bitrate`](../reference/configuration.md#webrtc) limits each camera, so the connection can use the sum of them.

Snapshots and camera controls use the first camera in the list. On-demand recording uses the first camera with `record: true`.

If one camera fails, the others keep running, and pi-webrtc keeps trying to open it again. Only an [RTSP stream](../media/rtsp.md#what-pi-webrtc-does-with-the-stream) that changes its size or codec stops all of them.

## One process per camera

Give each process its own `--camera`, `--uid`, `--whep-port` and `--record-path`:

```bash
./pi-webrtc --camera=libcamera:0 --uid=home-front --use-whep --whep-port=8080 --record-path=/home/pi/video/front
./pi-webrtc --camera=libcamera:1 --uid=home-side --use-whep --whep-port=8081 --record-path=/home/pi/video/side
```

Every option works per process. With `--enable-ipc`, also give each process its own `--socket-path`.
