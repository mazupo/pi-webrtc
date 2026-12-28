# IPC Messages

Send data both ways between the browser and a program on the device: AI events, sensor values, or remote-control commands. pi-webrtc passes the messages between a WebRTC DataChannel and a Unix socket on the device.

This works with `--use-mqtt` and `--use-sfu`.

## Two channels

With [`--enable-ipc`](../reference/configuration.md#ipc), pi-webrtc passes IPC messages on its two channels:

| Channel | Use it for |
|:--:|---|
| Lossy | Messages where old data can be dropped, such as live sensor values or steering |
| Reliable | Messages that must arrive, such as a command to take off or to land |

The client chooses the channel for each message. [client-sdk-js](https://github.com/mazupo/client-sdk-js) uses the reliable channel by default.

> [!TIP]
> Send steady input, such as steering, on the lossy channel. After a short network drop, it works again at once. Steady reliable messages wait for the lost ones first, which can take seconds over an SFU.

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
