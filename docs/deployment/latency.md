# Latency

This page shows how long video takes from the camera to the viewer's screen ("glass to glass"), and how we measure it. We measure again for new versions and update this page.

## Results

Measured on 2026-12-03 (1080p on 2026-12-04) with pi-webrtc v4.1.0, through [Cloudflare Realtime](../signaling/sfu.md#cloudflare-realtime) (`--use-cloudflare`).

| Resolution | Frame rate | Average | Most frames |
|---|---|---|---|
| 640×480 | 120 fps | 74 ms | 67–84 ms |
| 1280×720 | 120 fps | 78 ms | 67–84 ms |
| 1280×720 | 100 fps | 80 ms | 67–100 ms |
| 1920×1080 | 50 fps | 110 ms | 99–133 ms |

We read 20 frames for each row, with two clocks in each frame. On Wi-Fi, a frame sometimes takes about 170 ms.

### Test setup

- **Device:** Raspberry Pi 5 with Camera Module 3 (IMX708), Raspberry Pi OS (Debian 13). The Pi 5 has no hardware encoder, so pi-webrtc encodes VP8 in software (the first codec it offers).
- **Network:** the device and the viewer are on the same 5 GHz Wi-Fi, so both use the same Cloudflare location. The round trip to Cloudflare is about 5 ms.
- **Viewer:** Chrome 158 on Windows 11, with a 60 Hz screen.

## How we measure

1. Open a clock with milliseconds on the viewer's screen. This small page is enough:

    ```html
    <div id="t" style="font: 600 92px monospace"></div>
    <script>
      const t = document.getElementById("t");
      const tick = () => {
        t.textContent = new Date().toISOString().slice(11, 23);
        requestAnimationFrame(tick);
      };
      tick();
    </script>
    ```

2. Point the device's camera at that screen.
3. Watch the device on the same screen, next to the clock.
4. Record the screen. Each frame now shows two times: the clock, and the clock as the camera saw it. The difference is the glass-to-glass delay. It includes the screen's own delay.

    On Windows, record with the `ddagrab` filter of FFmpeg. It saves the frames that the screen shows. Set `output_idx` to the screen with the clock:

    ```bash
    ffmpeg -f lavfi -i "ddagrab=output_idx=0:framerate=60,hwdownload,format=bgra" -t 10 -c:v libx264 -crf 14 screen.mp4
    ```

    Screenshots from the older Windows screen capture (GDI) read 15 to 25 ms too high.

5. Read 20 frames or more, and take the average.

## What changes the delay

- **Frame rate:** at a higher frame rate, each step waits less for the next frame.
- **Resolution:** a bigger frame takes longer to encode in software. 1080p at 50 fps is about 30 ms slower than 720p at 120 fps.
- **The screen:** a 60 Hz screen shows a new picture every 16.7 ms, so single readings move in steps of about 17 ms. A phone screen can add 40 to 50 ms.
- **Distance:** each end adds its own round trip to its nearest Cloudflare location.
- **Wi-Fi:** busy or weak Wi-Fi causes short spikes. Use 5 GHz, or a cable.
- **The device:** to see the time spent on the device, from the sensor to WebRTC, use `--latency-trace`. See [Performance](performance.md).
