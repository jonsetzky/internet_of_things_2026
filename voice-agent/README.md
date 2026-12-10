# ESP32 push-to-talk voice agent

An original ESP32 connects to a Bluetooth hands-free headset or speaker, records speech while a button is held, streams it to the voice agent Worker, and plays the reply through the same device.

## Build

You need an original ESP32 with Bluetooth Classic and at least 4 MB flash (**ESP32 Dev Module**), Espressif's `esp32` core **4.0.0** and the **ESP_SSLClient 3.1.4** library. In Arduino IDE, open [`firmware/firmware.ino`](firmware/firmware.ino) and set the partition scheme to **Huge APP**. With Arduino CLI on PATH, from `voice-agent`:

```powershell
arduino-cli lib install ESP_SSLClient@3.1.4  # Once
.\scripts\build.ps1
.\scripts\upload.ps1 COM4    # Use your board's port from arduino-cli board list
.\scripts\monitor.ps1 COM4
```

The scripts also read the port from `$env:PORT`. In VS Code, the **ESP32: Build**, **ESP32: Upload** and **ESP32: Serial monitor** tasks run the same scripts. Close the serial monitor before uploading.

## Configure

Create `firmware/AgentSecrets.h` (ignored by Git) with the Worker's device key and your Wi-Fi network:

```cpp
#define VOICE_AGENT_DEVICE_KEY "your-device-key"
#define VOICE_AGENT_WIFI_SSID "your-network"
#define VOICE_AGENT_WIFI_PASSWORD "your-password"  // Leave out for an open network
```

The same file can override the other defaults in [`AgentConfig.h`](firmware/AgentConfig.h):

| Setting | Default |
| --- | --- |
| `VOICE_AGENT_WIFI_SSID`, `VOICE_AGENT_WIFI_PASSWORD` | The open `panoulu` network |
| `VOICE_AGENT_URL` | The tester's Worker |
| `VOICE_AGENT_BUTTON_PIN` | GPIO 0, the **BOOT** button |
| `VOICE_AGENT_HEADSET_NAME` | `Arctis Nova 5`, matched when scanning |
| `VOICE_AGENT_HEADSET_ADDRESS` | None. Set it to reconnect to a paired headset without scanning |
| `VOICE_AGENT_JBL_ADDRESS` | The speaker selected with the serial command `p` |
| `VOICE_AGENT_PREFER_WIDEBAND` | `0` for 8 kHz CVSD. `1` prefers 16 kHz mSBC |

## Use

1. Power on the ESP32 and switch the headset to Bluetooth mode (pairing mode the first time). After two seconds the ESP32 connects to the configured headset, scanning by name and retrying until it is found. To choose another device, open the serial monitor at 115200 baud and send `p` for the JBL, `s` to scan now, or `p AA:BB:CC:DD:EE:FF` to connect by address.
2. Wait for `Hands-free audio ready` and `TLS clock synchronized`. Hold **BOOT** while you speak and release it to send the recording and hear the reply. Don't hold BOOT while resetting, because GPIO 0 also selects the bootloader.
3. If audio setup fails three times, send `a` to retry. If uploads fall more than 0.5 seconds behind, the recording stops and the serial monitor reports the overflow.

## Host tests

From `voice-agent`, run `.\tests\run.ps1`, or the **Host tests** task in VS Code. It needs only a C++ compiler (set `$env:CXX` to use one other than `g++`) and does not cover Bluetooth, Wi-Fi or audio hardware.
