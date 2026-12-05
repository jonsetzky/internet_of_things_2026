# Pico JBL tone

A Raspberry Pi Pico W or Pico 2 W plays Korobeiniki (the Tetris theme) on a JBL Charge 2+ and reads the JBL microphone simultaneously using the Bluetooth Hands-Free Profile (HFP). Hands-free audio is 8 kHz mono. The Pico prints one RMS level per second in dBFS, which measures the digital signal, not calibrated sound pressure. Mic samples are used only for the level calculation. A plain Pico or Pico 2 cannot run this sketch.

## ESP32 push-to-talk voice agent

Open [`JblTone_ESP32/JblTone_ESP32.ino`](JblTone_ESP32/JblTone_ESP32.ino) in Arduino IDE with Espressif's `esp32` core **4.0.0** and the **ESP_SSLClient 3.1.4** library. Select **ESP32 Dev Module** on an original ESP32 with Bluetooth Classic and at least 4 MB flash. Select **Huge APP** as the partition scheme. The ESP32 uses the microphone and speaker of the connected hands-free device over Bluetooth HFP.

Create `JblTone_ESP32/AgentSecrets.h` with your tester's Worker key. The file is ignored by Git.

```cpp
#define VOICE_AGENT_DEVICE_KEY "your-device-key"
```

The sketch joins Wi-Fi once Bluetooth hands-free audio connects. The default is the open `panoulu` network. To use a password-protected network, define both `VOICE_AGENT_WIFI_SSID` and `VOICE_AGENT_WIFI_PASSWORD` in `AgentSecrets.h`. You can also override `VOICE_AGENT_URL` and `VOICE_AGENT_BUTTON_PIN` there. The defaults use the tester's Worker URL and GPIO 0 (the **BOOT** button). The sketch waits for network time and validates the Worker certificate using the public CA roots in `AgentTrust.h`.

From `pico-jbl-tone`, build with Arduino CLI using:

```sh
arduino-cli lib install ESP_SSLClient@3.1.4
arduino-cli compile --fqbn esp32:esp32:esp32:PartitionScheme=huge_app --build-path build/esp32 JblTone_ESP32
```

In VS Code, open the `pico-jbl-tone` folder and run **Tasks: Run Task → ESP32: Serial monitor**. With Arduino CLI on PATH, the equivalent terminal command is `arduino-cli monitor --port COM4 --config baudrate=115200`, substituting your board's port. Close the monitor before uploading.

1. Power on the ESP32 and switch the **Arctis Nova 5** to Bluetooth mode. The ESP32 defaults to the Nova 5 after two seconds. If `VOICE_AGENT_HEADSET_ADDRESS` is set in `AgentSecrets.h`, it first tries that previously paired headset directly. Otherwise it scans by name, and it repeats the search if the headset is unavailable. Use pairing mode the first time. To override the startup choice, use the 115200-baud serial monitor and send `p` for the configured JBL, `s` to start scanning immediately, or `p AA:BB:CC:DD:EE:FF` to connect by address.
2. Wait for `Hands-free audio ready` and `TLS clock synchronized`. While the board is running, hold **BOOT** and speak. Release **BOOT** to send EOF and fetch the reply. The board logs the session UUID and any HTTP failure. Hold BOOT only after startup because GPIO 0 also selects the bootloader at reset.
3. If uploads fall more than 5 frames (0.5 seconds of audio) behind, the recording stops and the serial monitor reports the overflow. This queue absorbs slow uploads while you are speaking.

The sketch prefers the 8 kHz CVSD hands-free codec. A rejected audio setup is retried up to three attempts total. You can send `a` to retry audio on the current headset connection. Set `VOICE_AGENT_PREFER_WIDEBAND` to `1` in `AgentSecrets.h` if you want to test the 16 kHz mSBC preference with a compatible headset. The sketch converts between 16 kHz Bluetooth audio and the Worker's 8 kHz audio when mSBC is used.

Audio sent to the Worker is raw 8 kHz mono s16le PCM in 100 ms / 1,600-byte frames. The last upload can be shorter. The sketch reuses HTTPS connections, sends `X-Device-Key`, and polls frame 0 every five seconds until the reply is ready. It requests up to two frames at a time and refills a two-frame reply buffer as space opens.

## Edit and build in VS Code

Open this folder (`code pico-jbl-tone` from the parent), then edit [`JblTone/JblTone.ino`](JblTone/JblTone.ino) or [`JblTone/Tone.h`](JblTone/Tone.h). The recommended C/C++ extension provides C++ editing support.

Install [Arduino CLI](https://arduino.github.io/arduino-cli/latest/installation/) on PATH and the pinned Arduino-Pico core if they are not already installed:

```sh
arduino-cli core install rp2040:rp2040@6.4.0 --additional-urls https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json
```

Press **Ctrl+Shift+B** in VS Code or choose **Tasks: Run Task → Pico: Build tone**. Pick `rpipicow` (Pico W) or `rpipico2w` (Pico 2 W). Both build locally with the `IPv4 + Bluetooth` option. If using a Pico 2 W, change the C/C++ compilation database path in `.vscode/settings.json` to `build/rpipico2w/compile_commands.json`.

```sh
arduino-cli compile --fqbn rp2040:rp2040:rpipicow:ipbtstack=ipv4btcble --build-path build/rpipicow JblTone
```

## Flash and play

1. Back up any existing Pico project before replacing its firmware.
2. Unplug the Pico. Hold **BOOTSEL** while reconnecting USB, then release it. Copy `build/rpipicow/JblTone.ino.uf2` to the `RPI-RP2` drive (for a Pico 2 W use the matching build and `RP2350` drive). The drive disappears as the Pico reboots.
3. Open `arduino-cli monitor --port COM4 --config baudrate=115200` (replace `COM4` if the port changed). Disconnect the JBL from any phone or PC, set it to low volume, and press its **Bluetooth** button. Briefly press **BOOTSEL** on the running Pico or send `p`. The sketch looks for `JBL Charge 2+` or `JBL Charge 2 Plus` by name.
4. Look for `Hands-free audio active: Tetris + JBL mic.` followed by `JBL mic: … dBFS RMS` once per second. The melody loops, and `t` restarts it. Speak near the JBL and watch for a change in the reported level. If pairing fails, put the JBL back in pairing mode and retry.

For subsequent USB-serial uploads, use **Pico: Upload built tone** in VS Code. Run `arduino-cli board list` to check the port before uploading.

## Opt-in test for a legacy JBL link

The tested JBL negotiated a 7-byte encryption key in stereo mode. If using that speaker, build the current hands-free sketch with the same compatibility option:

```powershell
arduino-cli compile --fqbn "rp2040:rp2040:rpipicow:ipbtstack=ipv4btcble" --build-property "compiler.cpp.extra_flags=-DJBL_TONE_ALLOW_LEGACY_KEY" --build-path build/rpipicow-hfp-legacy JblTone
arduino-cli upload --port COM4 --fqbn "rp2040:rp2040:rpipicow:ipbtstack=ipv4btcble" --input-dir build/rpipicow-hfp-legacy JblTone
```

Close the serial monitor before uploading. Alternatively, copy `build/rpipicow-hfp-legacy/JblTone.ino.uf2` onto the `RPI-RP2` drive in BOOTSEL mode. The compatibility option still requires encryption, but accepts shorter keys for all Bluetooth connections while it runs. The default VS Code build keeps the 16-byte minimum.

## Verify the waveform without a speaker

On a machine with a C++ compiler:

```sh
mkdir -p build
g++ -std=c++11 -Wall -Wextra -Werror tests/tone_test.cpp -o build/tone-test
./build/tone-test
g++ -std=c++11 -Wall -Wextra -Werror tests/stream_test.cpp -o build/stream-test
./build/stream-test
g++ -std=c++11 -Wall -Wextra -Werror tests/melody_test.cpp -o build/melody-test
./build/melody-test
g++ -std=c++11 -Wall -Wextra -Werror tests/mic_test.cpp -o build/mic-test
./build/mic-test
```

The host tests cover melody pitch and timing and the microphone RMS calculation, plus the original tone and stream helpers. They do not test Bluetooth pairing or speaker sound.
