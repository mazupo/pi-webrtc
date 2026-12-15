# DataChannels

pi-webrtc uses two WebRTC DataChannels for commands, file transfers and IPC messages. This page lists the channels and the commands that they carry.

## Channels

| Label | Ordered | Delivery | Carries |
| --- | --- | --- | --- |
| `_reliable` | yes | reliable | Commands, their answers, and IPC messages that must arrive |
| `_lossy` | no | may drop messages | IPC messages where old data can be dropped |

MQTT, LiveKit and Cloudflare open both channels. WHEP carries no DataChannel. Commands work without `--enable-ipc`. IPC messages need it: see [IPC messages](../integrations/ipc.md).

With Cloudflare, the device also opens `reply`. Only the viewer that controls the device gets it.

Use client-sdk-js 5 or later. Older versions send commands on the `command` channel, which pi-webrtc no longer opens.

## Who gets the answer

Only the client that sent a command gets the answer:

- **MQTT:** each viewer has its own connection.
- **LiveKit:** the device sends the answer to that viewer only. Every viewer in the room can send commands. If the room has more than one device, send each command to one device with `destination_identities`, or every device runs it.
- **Cloudflare:** only the viewer that controls the device can send commands. The answers come on `reply`.

## Which goes first

Commands go first. IPC messages keep their order. Snapshots and files go last, and several of them take turns. So a large file never blocks a command.

## Commands

The messages are Protocol Buffers, defined in [packet.proto](https://github.com/mazupo/protocol/blob/main/protos/packet.proto). [client-sdk-js](https://github.com/mazupo/client-sdk-js) wraps them in methods, so most apps never build them by hand.

| Request | What it does | Answer |
| --- | --- | --- |
| `take_snapshot` | Takes one JPEG at the given quality (0 to 100) | The JPEG |
| `control_camera` | Changes an image control, such as brightness | None |
| `start_recording` | Starts on-demand recording | `recording`, with `is_recording: true` and the file path |
| `stop_recording` | Stops on-demand recording | `recording`, with `is_recording: false` and the file path |
| `query_file` | Lists recordings | The file list |
| `transfer_file` | Sends part of a recording | Up to 1 MiB of the file |
| `toggle_tracking` | Turns the tracking overlay on or off. Jetson [pi-webrtc Pro](../pro.md#pro-features) only. | `toggle_tracking` |
| `disconnect` | Tells the device that the client is leaving. MQTT only. | None |

Every request has a `request_id`. The device puts the same id on its answer, so the client knows which request it answers.

An answer can get lost while the device reconnects. If no answer comes in a few seconds, send the request again.

A snapshot or file part fails with the reason `busy` while 4 MiB of snapshots and file parts already wait to go out. With LiveKit, all viewers share this limit. Wait a moment, then ask again.

### Download a file

1. Send `transfer_file` with the path, an `offset` and a `length` of up to 1 MiB.
2. The answer has that part of the file, and `file_size`: the size of the whole file.
3. Ask for the next part until you have `file_size` bytes.

The client sets the speed this way, and it can go on after a reconnect.

The device sends only files in its recording folders. For any other path, the answer ends with the reason `not found`.

See [Recording](../recording/README.md#browsing-recordings) for the details of `query_file`.
