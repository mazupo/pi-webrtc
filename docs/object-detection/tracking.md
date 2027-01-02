# Tracking

Give each object a number that stays the same while it moves, such as `person #3`.

## Start

1. Install [DeepStream 7.1](https://docs.nvidia.com/metropolis/deepstream/7.1/text/DS_Installation.html). Other versions do not work. Check its licence before you use it where a failure could hurt people.

2. Download the tracker config:

    ```bash
    wget https://raw.githubusercontent.com/mazupo/pi-webrtc/main/config/tracker_NvDCF.yml
    ```

3. Add it to your command:

    ```bash
    ./pi-webrtc ... --detector-config=/home/nx/detector.yml --tracker-config=/home/nx/tracker_NvDCF.yml
    ```

## Pick a tracker

| Config | When to use it |
| --- | --- |
| [tracker_NvDCF.yml](../../config/tracker_NvDCF.yml) | Try this first. It needs no other model. |
| [tracker_NvDeepSORT.yml](../../config/tracker_NvDeepSORT.yml) | When people get a new number after they cross. It needs your own ReID model. |

For DeepSORT, write the full paths of your model in `onnxFile` and `modelEngineFile`. The first start takes a few minutes.

## Settings

| Setting | What it does |
| --- | --- |
| `maxTargetsPerStream` | The most objects to follow at once. |
| `probationAge` | How many pictures a new object needs before it counts. Higher hides false objects. |
| `maxShadowTrackingAge` | How many pictures it remembers an object that is out of sight. After that, the object gets a new number. |
| `tentativeDetectorConfidence` | Ignores objects with a lower score. Keep it below `confidence` in `detector.yml`. |

See the [NVIDIA tracker guide](https://docs.nvidia.com/metropolis/deepstream/7.1/text/DS_plugin_gst-nvtracker.html) for the others.
