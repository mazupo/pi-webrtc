# SFU

An SFU (Selective Forwarding Unit) lets many people watch one device. The device sends one stream to the SFU, and the SFU forwards it to every viewer.

![SFU signaling](https://github.com/user-attachments/assets/2329c736-8d98-4148-af01-1966bce9af41)

With MQTT or WHEP, each viewer connects to the device directly. More viewers means more connections, more upload bandwidth and more encoding work on the device. With an SFU, the device does the same work for one viewer or for many.

## Video quality

The SFU forwards the stream as it is, so every viewer gets the same quality. Set the highest bitrate on the device with [`--max-bitrate`](../reference/configuration.md#webrtc). When the upload is slow, pi-webrtc lowers the resolution and keeps the frame rate.

## Mazupo Cloud

[Mazupo Cloud](https://cloud.mazupo.com) runs the rooms. Start with the Free plan. Each device has its own key. You watch, share and manage the rooms in the browser.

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
use-sfu: true
sfu-url: https://api.mazupo.com/sfu
sfu-key: mzd_...
sfu-room: [my-pi]
```

- `uid`: the device ID. Each device needs its own.
- `sfu-key`: the device's key. Keep it private. If it leaks, rotate it on **Devices**.
- `sfu-room`: the rooms the device joins, up to 4.

### 2. Watch

- On **Rooms**, select **Open** next to a room.
- To show a room to someone without an account, select **Share** and turn on its link.
- For your own page, create a viewer key on **Connect**, and use the [JS SDK](https://mazupo.com/docs/client-sdk-js/guides/rooms).

### Rooms

A viewer joins one room and sees every device in it. To let someone watch only one device, give that device a room of its own:

```yaml
sfu-room: [front-yard, cam-1-only]
```

You can also add a room on **Rooms**, with **Add room**, and pick its devices there. A device joins the rooms in its config.yml first.

### IPC messages

Add [`--enable-ipc`](../reference/configuration.md#ipc) to send messages between the browser and a program on the device. See [IPC messages](../integrations/ipc.md).

- Messages from the device go to every viewer that turned on IPC.
- Only the viewer that controls the device can send to it. Other viewers wait in line.
- When a viewer takes control, the log says `Viewer <room>/<viewer> controls this device`. The program on the Unix socket is not told.

### Viewers' voices

Viewers in a room can talk to each other, and the device plays their voices on its speaker:

- Viewers join muted. The device plays only the viewers who unmute.
- A device in several rooms plays the viewers of every room.
- With `--no-audio`, the device plays nothing.
- Keep the speaker away from the microphone. Otherwise the viewers hear themselves.

## Change networks

When the device changes networks, for example from Wi-Fi to Ethernet, it connects again by itself. The video and control are usually back in about 1 second.

## Commands

The viewer that controls the device can take snapshots, control recording and the camera, and download files, as over MQTT. Only that viewer gets the answers. See [DataChannels](../reference/datachannels.md).
