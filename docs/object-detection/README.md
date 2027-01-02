# Object Detection

Run your own model on a Jetson camera. pi-webrtc draws a box around each object on the live video, and saves the results with the recordings.

No model is included.

- [Your own model](your-own-model.md): convert your model and write its config.
- [Tracking](tracking.md): give each object a number.

## What you need

- A Jetson Orin with JetPack 6.
- TensorRT:

    ```bash
    sudo apt install tensorrt
    ```

## Start

1. Make the `.engine` file. See [Your own model](your-own-model.md).

2. Write the class names in `labels.txt`, one on each line, in the order of the training:

    ```
    person
    life jacket
    boat
    ```

3. Write `detector.yml` in the same folder:

    ```yaml
    model: best.engine
    labels: labels.txt
    confidence: 0.5
    ```

4. Start pi-webrtc with it:

    ```bash
    ./pi-webrtc --camera=libargus:0 --width=1920 --height=1080 --fps=30 --sub-width=960 --sub-height=540 \
        --detector-config=/home/nx/detector.yml --uid=my-jetson --no-audio --use-whep --hw-accel
    ```

5. [Watch in your browser](../getting-started/jetson.md#5-watch-in-your-browser).

## Good to know

- The video never waits for the model. A slow model skips pictures.
- The model reads the [sub-stream](../reference/configuration.md#sub-stream) if there is one. A bigger sub-stream finds smaller objects.
- Recordings have no boxes in the picture.
- With [several cameras](../deployment/multi-camera.md), each camera can have its own `detector-config`. `detect: false` leaves a camera out.
- A client can [turn the model or the boxes on and off](https://github.com/mazupo/client-sdk-js/blob/main/docs/guides/object-detection.md) while pi-webrtc runs.

> [!WARNING]
> A model can miss objects, or see things that are not there. Do not use it as the only way to find people or keep them safe.

## Results in the recordings

Each MP4 file has a subtitle track with the results, as JSON:

```json
{"time":1798740475598,"running":true,"objects":[{"classId":0,"label":"person","confidence":0.74,"x":0.2773,"y":0.4888,"width":0.068,"height":0.1905,"trackId":4}]}
```

- `time`: Unix time in milliseconds.
- `running`: `false` if the model was off or failed.
- `x`, `y`, `width`, `height`: from 0 to 1. `x` and `y` are the top left corner.
- `trackId`: only with [tracking](tracking.md).

Read them with FFmpeg:

```bash
ffmpeg -i 20260730_090000.mp4 -map 0:s:0 -f srt objects.srt
```

## Troubleshooting

| Problem | What to do |
| --- | --- |
| `Object detection needs TensorRT` | Install TensorRT. |
| `Cannot load ... Convert the model again` | Convert the ONNX file again on this Jetson. |
| `detector.yml, line 3: ...` | Fix that line. |
| `This build has no object detection` | Use the Jetson release, or [build](../development/build.md#object-detection) with TensorRT. |
| No boxes | Lower `confidence`, for example to `0.2`. |
| Boxes in wrong places | Check `output` in `detector.yml`. |
| Wrong names | Check the order in `labels.txt`. |
