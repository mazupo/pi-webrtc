# Your Own Model

## 1. Export to ONNX

On any computer, export with a fixed input size and a batch of 1:

| Model | Export |
| --- | --- |
| YOLOv8, YOLO11, YOLO26 | `yolo export model=best.pt format=onnx` |
| RF-DETR | `RFDETRNano(pretrain_weights="best.pth").export()` in Python |
| YOLOX | `python tools/export_onnx.py -n yolox-tiny -c best.pth --output-name best.onnx --decode_in_inference --no-onnxsim` |

Check the licence of your model. Ultralytics YOLO is AGPL-3.0 or paid. YOLOX and most RF-DETR sizes are Apache-2.0.

## 2. Convert on the Jetson

Convert it on the Jetson that uses it, and again after a JetPack update:

```bash
/usr/src/tensorrt/bin/trtexec --onnx=best.onnx --saveEngine=best.engine --fp16 --skipInference
```

This takes about 7 minutes for a small model. If the scores are too low, convert it without `--fp16`.

## 3. Write the config

Paths are relative to this file:

```yaml
model: best.engine
labels: labels.txt
```

This is enough for YOLOv8 and YOLO11. Add these lines for the others:

```yaml
# YOLO26
output: { format: boxes }
```

```yaml
# YOLOX
input: { color: bgr, std: [1, 1, 1] }
output: { format: yolo-objectness }
```

```yaml
# RF-DETR
input: { resize: stretch, mean: [123.675, 116.28, 103.53], std: [58.395, 57.12, 57.375] }
output: { format: detr }
```

## All settings

| Setting | Default | Description |
| --- | --- | --- |
| `model` | | The `.engine` file. **Required.** |
| `labels` | | One class name on each line. An empty line ignores that class. **Required.** |
| `confidence` | `0.5` | Ignore objects with a lower score. |
| `running` | `true` | Run the model from the start. |
| `overlay` | `true` | Draw boxes from the start. |
| `input.color` | `rgb` | `rgb` or `bgr`. |
| `input.resize` | `letterbox` | `letterbox` keeps the shape. `stretch` fills the input. |
| `input.mean` | `[0, 0, 0]` | Subtracted from each color, from 0 to 255. |
| `input.std` | `[255, 255, 255]` | Then divides each color. |
| `output.format` | `yolo` | See below. |
| `output.nms` | `0.45` | For `yolo` and `yolo-objectness`: how much two boxes of a class may overlap. `0` = off. |

The live video can only draw names in English letters and digits. Others show as `class 3`.

### Output formats

[Netron](https://netron.app) shows the output shape of your model. `N` is the number of boxes.

| Format | Shape | Each box |
| --- | --- | --- |
| `yolo` | `[1, 4 + classes, N]` or `[1, N, 4 + classes]` | center x, center y, width, height, class scores |
| `yolo-objectness` | `[1, N, 5 + classes]` | center x, center y, width, height, objectness, class scores |
| `boxes` | `[1, N, 6]` | left, top, right, bottom, score, class |
| `detr` | `[1, N, 4]` and `[1, N, classes]` | the box from 0 to 1, and scores before the sigmoid |

The input is `[1, 3, height, width]`. Masks, poses and turned boxes are not supported.

With RF-DETR weights from COCO, leave the first line of `labels.txt` empty.

## Tips

- To find small objects, train and export with a larger input, such as `imgsz=1280`, and use a larger sub-stream.
- On an Orin NX, YOLO11 at 640×640 takes about 5 ms (n), 7 ms (s) or 14 ms (m).
- Train with pictures from your own camera.
