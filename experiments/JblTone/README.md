# Pico JBL tone (experiment)

An early experiment, since replaced by the [voice agent firmware](../../voice-agent/firmware). A Raspberry Pi Pico W or Pico 2 W plays Korobeiniki (the Tetris theme) on a JBL Charge 2+ over Bluetooth HFP, and prints the JBL microphone's RMS level in dBFS once per second.

## Build

Install [Arduino CLI](https://arduino.github.io/arduino-cli/latest/installation/) and the pinned Arduino-Pico core:

```sh
arduino-cli core install rp2040:rp2040@6.4.0 --additional-urls https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json
```

From `experiments`, build for the Pico W (use `rpipico2w` for a Pico 2 W):

```sh
arduino-cli compile --fqbn rp2040:rp2040:rpipicow:ipbtstack=ipv4btcble --build-path build/rpipicow JblTone
```

## Flash and play

1. Hold **BOOTSEL** while plugging in the Pico, then copy `build/rpipicow/JblTone.ino.uf2` to the `RPI-RP2` drive (`RP2350` for a Pico 2 W). This replaces whatever was on the Pico.
2. Open `arduino-cli monitor --port COM4 --config baudrate=115200`. Disconnect the JBL from other devices, turn it down and press its **Bluetooth** button. Then press **BOOTSEL** on the running Pico or send `p` to pair.
3. After `Hands-free audio active: Tetris + JBL mic.`, the level prints once per second while the melody loops. Send `t` to restart the melody. If pairing fails, put the JBL back in pairing mode and retry.

For later uploads over USB serial (check the port with `arduino-cli board list`):

```sh
arduino-cli upload --port COM4 --fqbn rp2040:rp2040:rpipicow:ipbtstack=ipv4btcble --input-dir build/rpipicow JblTone
```

## Legacy JBL encryption keys

The default build requires a 16-byte Bluetooth encryption key, but the tested JBL negotiated only 7 bytes. To accept shorter keys for all connections, build with `JBL_TONE_ALLOW_LEGACY_KEY`:

```powershell
arduino-cli compile --fqbn "rp2040:rp2040:rpipicow:ipbtstack=ipv4btcble" --build-property "compiler.cpp.extra_flags=-DJBL_TONE_ALLOW_LEGACY_KEY" --build-path build/rpipicow-hfp-legacy JblTone
arduino-cli upload --port COM4 --fqbn "rp2040:rp2040:rpipicow:ipbtstack=ipv4btcble" --input-dir build/rpipicow-hfp-legacy JblTone
```

## Host tests

From `experiments`, run `.\tests\run.ps1`. The tests cover the melody timing, the microphone RMS calculation, the tone helper and the `VoiceReplay` buffer, but not Bluetooth or sound output.
