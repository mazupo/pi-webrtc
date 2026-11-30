# Two-way Audio

pi-webrtc can send audio from a microphone on the device, and play audio from the viewer on a speaker.

## Turn audio on

Audio is on when you do not pass `--no-audio`. pi-webrtc uses PulseAudio if it runs, or ALSA if not:

```bash
./pi-webrtc --camera=libcamera:0 --uid=my-pi --use-whep ...
```

With ALSA, the `default` device must be your microphone and speaker. To use ALSA even when PulseAudio runs, add `--force-alsa`.

As a service, pi-webrtc can use PulseAudio only when PulseAudio runs as a system service. See [Run as a service](../deployment/run-as-service.md#1-run-pulseaudio-as-a-system-service).

## What works where

- **Peer-to-peer (MQTT, WHEP):** audio goes both ways. The viewer's audio plays on the default output device.
- **Cloudflare:** the viewers hear the device, and the device plays the viewers who unmute.
- **LiveKit:** the viewers hear the device. The device plays the viewers only with `--enable-ipc`. It then also gets the other devices' audio.

## Hardware

The device needs a microphone and a speaker. USB audio devices are the easiest choice. For devices on the GPIO pins (I2S), see:

- **Microphone:** [wiring and testing an I2S MEMS microphone](https://learn.adafruit.com/adafruit-i2s-mems-microphone-breakout/raspberry-pi-wiring-test)
- **Speaker:** [wiring a MAX98357 I2S amplifier](https://learn.adafruit.com/adafruit-max98357-i2s-class-d-mono-amp/raspberry-pi-wiring)
