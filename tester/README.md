# Voice Agent Tester

A Windows desktop app that talks to the voice agent Worker through the PC's microphone and speaker.

## Run

Double-click `run.cmd`, or run `.\tester\run.cmd` from the repository root. It needs Python on `PATH` and installs `sounddevice` into the ignored `.local` folder on first run.

The Worker expects a device key in the `X-Device-Key` header. For the default Worker, `https://payload-ingest.jkarna23.workers.dev`, the tester reads it from the `DEVICE_KEY=` line in `worker/.env` (see the [Worker README](../worker/README.md#device-key)). Set `VOICE_TESTER_DEVICE_KEY` to override it or to use another Worker.

## Use

Pick a **Microphone** and **Speaker**, then hold **Hold to talk** or **Space** while you speak. Releasing sends the recording, and the reply plays once the Worker has it ready, which can take up to two minutes. **Cancel** or **Esc** stops the session. Reopen the app to see devices plugged in after it started.

- **Clip length (ms)**: audio per upload, 100–500 ms. Default 100.
- **Playback buffer (clips)**: reply audio buffered before and during playback, 2–20 clips of the chosen length. Default 3. Playback pauses to refill if the buffer runs dry.

To debug a session, request `/status?session=<session ID>` from the Worker with the same `X-Device-Key` header. It shows whether the recording finished uploading and how many reply frames the Worker produced.
