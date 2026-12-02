# pi-webrtc Pro

`pi-webrtc` is open source under [Apache-2.0](../LICENSE). pi-webrtc Pro is a build with more features. It comes with every paid plan of [Mazupo Cloud](https://cloud.mazupo.com). Options marked <sup>[\*](#pro-features)</sup> in the docs need pi-webrtc Pro.

pi-webrtc Pro is licensed under the EULA in each package, not Apache-2.0. You can use it for any purpose, including in products you sell. The versions you download stay licensed after your plan ends.

## Pro features

| Feature | Platform | Description |
|---|---|---|
| Object detection | Jetson | YOLO on TensorRT, drawn onto the stream. See [flags](reference/configuration.md#object-detection-and-tracking). |
| Object tracking | Jetson (DeepStream) | NvDCF or DeepSORT via NvMOT, toggled at runtime. |
| Single-process multi-camera | All | All cameras in one process and one [YAML config](deployment/multi-camera.md#one-process-for-all-cameras), sharing one `uid` and WHEP port. To run one process per camera instead, see [Multiple cameras](deployment/multi-camera.md). |
| Direct LiveKit | All | Signs LiveKit tokens on-device, no token server needed. |

## Get pi-webrtc Pro

1. Sign in to [Mazupo Cloud](https://cloud.mazupo.com) and pick a paid plan. Plans and prices are on [mazupo.com/pricing](https://mazupo.com/pricing).
2. On the Overview page, Quick start shows the commands that download pi-webrtc Pro for your board.

Each pi-webrtc Pro release has the same version number as the open-source release.

A paid plan also pays for the work that keeps the open-source pi-webrtc going: new libwebrtc releases, new Raspberry Pi and Jetson OS versions, and fixes from real deployments.
