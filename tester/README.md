# Voice Agent Tester

On Windows, double-click `run.cmd` or run `.\tester\run.cmd` from the repository root. The launcher uses Python on `PATH` and installs `sounddevice` into the repository's ignored `.local` directory if needed. Python includes the Tkinter desktop UI in its standard Windows installation.

The Worker URL defaults to `https://payload-ingest.jkarna23.workers.dev`. Select a **Microphone** and **Speaker**, then hold **Hold to talk** or hold **Space** with the window focused. Release to send the end of the recording and play the reply when it is ready. **Cancel** or **Esc** stops the current session on the PC. Reopen the app after plugging in a device if it is missing from the list.

The tester sends the configured key in the `X-Device-Key` HTTP header on both uploads and fetches. For the default Worker, it reads the key from `.local/voice-tester-device-key` in the repository root. Set `VOICE_TESTER_DEVICE_KEY` before starting the app to override the local key or authenticate with a different Worker.

Each recording gets a new UUID. Capture and playback use 8 kHz mono signed 16-bit PCM. Set **Clip length (ms)** to 100, 200, 300, 400, or 500 before recording. The tester sends one numbered upload per clip, with any shorter final clip sent before EOF. Immediately after EOF it requests a full reply buffer starting at frame 0 with `count` and waits five seconds between attempts until the Worker first reports `X-Ready: true`. The first reply request allows up to 120 seconds for the pipeline.

Set **Playback buffer (clips)** from 2 to 20. Each slot is the same duration as the selected upload clip. With a 500 ms clip and a buffer of 3 clips, the app queues at most 15 of the Worker's 100 ms reply frames. The defaults are 100 ms and 3 clips. Playback starts when the buffer is full or the whole reply has arrived. The tester primes the speaker stream with audio from this buffer and reuses HTTP connections to request more frames only when there is room. Each frame occupies its slot until it has been handed off to the speaker stream. If the buffer drains, playback waits for it to refill or for the remaining frames to arrive before resuming.

For debugging, copy the session ID into `/status?session=…` and send the same `X-Device-Key` header from your HTTP client. The status shows whether EOF arrived and how many reply frames the Worker produced.
