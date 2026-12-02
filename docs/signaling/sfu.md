# SFU

An SFU (Selective Forwarding Unit) lets many people watch one device. The device sends one stream to the SFU, and the SFU forwards it to every viewer.

![SFU signaling](https://github.com/user-attachments/assets/2329c736-8d98-4148-af01-1966bce9af41)

With MQTT or WHEP, each viewer connects to the device directly. More viewers means more connections, more upload bandwidth and more encoding work on the device. With an SFU, the device does the same work for one viewer or for many.

pi-webrtc supports two SFUs:

- [Cloudflare Realtime](#cloudflare-realtime): rooms on [Mazupo Cloud](https://cloud.mazupo.com). Start with the Free plan.
- [LiveKit](#livekit): host it yourself, or use LiveKit Cloud.

![SFU cloud service](https://github.com/user-attachments/assets/e41bcd7b-7c84-4837-88c2-820b20c094d4)

## Video quality

The SFU forwards the stream as it is, so every viewer gets the same quality. Set the highest bitrate on the device with [`--max-bitrate`](../reference/configuration.md#webrtc). When the upload is slow, pi-webrtc lowers the resolution and keeps the frame rate.

## Cloudflare Realtime

[Mazupo Cloud](https://cloud.mazupo.com) runs the rooms on Cloudflare. Each device has its own key. You watch, share and manage the rooms in the browser.

The device streams only while someone watches:

- It connects and waits.
- When a viewer joins one of its rooms, it starts streaming. The first picture takes 2 to 3 seconds.
- About 30 seconds after the last viewer leaves, it stops.

The camera stays on, so recording is not affected.

From the camera to the viewer's screen takes about 80 ms. See [Latency](../deployment/latency.md).

### 1. Add the device

1. Sign in to [Mazupo Cloud](https://cloud.mazupo.com).
2. On **Devices**, select **Add device**. Name the device, and pick its board and camera.
3. Save the config.yml in pi-webrtc's folder on the device. Its key is shown only once.
4. Run:

    ```bash
    ./pi-webrtc --config=config.yml
    ```

These lines of the config.yml connect the device:

```yaml
uid: my-pi
use-cloudflare: true
api-url: https://api.mazupo.com/sfu
api-key: mzd_...
cloudflare-room: [my-pi]
```

- `uid`: the device ID. Each device needs its own.
- `api-key`: the device's key. Keep it private. If it leaks, rotate it on **Devices**.
- `cloudflare-room`: the rooms the device joins, up to 4.

### 2. Watch

- On **Rooms**, select **Open** next to a room.
- To show a room to someone without an account, select **Share** and turn on its link.
- For your own page, create a viewer key on **Connect**, and use the [JS SDK](https://mazupo.com/docs/client-sdk-js/guides/cloudflare).

### Rooms

A viewer joins one room and sees every device in it. To let someone watch only one device, give that device a room of its own:

```yaml
cloudflare-room: [front-yard, cam-1-only]
```

You can also add a room on **Rooms**, with **Add room**, and pick its devices there. A device joins the rooms in its config.yml first.

### IPC messages

Add [`--enable-ipc`](../reference/configuration.md#ipc) to send messages between the browser and a program on the device. See [IPC messages](../integrations/ipc.md).

- Messages from the device go to every viewer that turned on IPC.
- Only the viewer that controls the device can send to it. Other viewers wait in line.
- When a viewer takes control, the log says `Cloudflare viewer <room>/<viewer> controls this device`. The program on the Unix socket is not told.

### Viewers' voices

Viewers in a room can talk to each other, and the device plays their voices on its speaker:

- Viewers join muted. The device plays only the viewers who unmute.
- A device in several rooms plays the viewers of every room.
- With `--no-audio`, the device plays nothing.
- Keep the speaker away from the microphone. Otherwise the viewers hear themselves.

## LiveKit

### Free test server

| URL | API key |
| --- | --- |
| `wss://api.mazupo.com` | `APIWnQTs4tmUZvA` |

> [!WARNING]
> This shared test server will be turned off. For your own rooms, run your own LiveKit server, or use [Mazupo Cloud](#cloudflare-realtime).

### 1. Run on the device

```bash
./pi-webrtc --camera=libcamera:0 \
    --fps=30 \
    --width=1920 \
    --height=1080 \
    --uid=your-display-name \
    --use-livekit \
    --livekit-url=wss://api.mazupo.com \
    --livekit-key=APIWnQTs4tmUZvA \
    --livekit-room=the-room-name
```

- `--livekit-url`: the SFU address. Use `wss://` for TLS, or `ws://` without TLS.
- `--livekit-key`: the LiveKit API key.
- `--livekit-room`: the room to publish to.
- `--uid`: the name of the device in the room.
- [`--livekit-secret`](../pro.md#pro-features) (pi-webrtc Pro): creates the LiveKit access token on the device, so you do not need a token server.

Anyone who joins the same room can watch the stream. With `--enable-ipc`, DataChannel messages also go to everyone in the room.

Viewers in the room can talk. The device plays their voices only with `--enable-ipc`, and then it also gets the other devices' video and audio. See [Two-way audio](../media/audio.md#what-works-where).

### 2. Join the room

- Code example: [Play through the LiveKit SFU](https://mazupo.com/docs/client-sdk-js/guides/livekit)
- Web app: [app.mazupo.com/room](https://app.mazupo.com/room)

## Keep device control with MQTT

SFU viewers do not get the built-in `command` and `stream` DataChannels. So snapshots, recording control, camera control and file transfer only work over MQTT. You can turn on `--use-mqtt` together with an SFU: the SFU carries the viewers, and MQTT keeps those commands. See [DataChannels](../reference/datachannels.md).
