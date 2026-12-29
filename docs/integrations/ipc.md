# IPC Messages

Send data both ways between the browser and a program on the device: AI events, sensor values, or remote-control commands. pi-webrtc passes the messages between a WebRTC DataChannel and a Unix socket on the device.

This works with `--use-mqtt` and `--use-sfu`.

## Two channels

With [`--enable-ipc`](../reference/configuration.md#ipc), pi-webrtc passes IPC messages on its two channels:

| Channel | Use it for |
|:--:|---|
| Lossy | Messages where old data can be dropped, such as live sensor values or steering |
| Reliable | Messages that must arrive |

> [!TIP]
> Do not send steady input, such as steering, on the reliable channel. After a network drop, it can stop for seconds.

> [!NOTE]
> With `--use-sfu`, messages from the device go to every viewer with IPC. Only the one viewer that controls the device can send to it. See [SFU](../signaling/sfu.md#ipc-messages).

## Try it

1. Start pi-webrtc with `--enable-ipc`:

    ```bash
    ./pi-webrtc --camera=libcamera:0 ... --use-mqtt ... --enable-ipc
    ```

2. On the device, run the [unix_socket_client.py](../../examples/unix_socket_client.py) example. It prints every message that goes through pi-webrtc:

    ```bash
    python3 examples/unix_socket_client.py
    ```

3. In the browser, use `onMessage()` to receive messages, and `sendText()` or `sendData()` to send them.

- Code example: [Send and receive IPC messages](https://mazupo.com/docs/client-sdk-js/guides/ipc-messages)

The Unix socket is `/tmp/pi-webrtc-ipc.sock` by default. Change it with `--socket-path`.
