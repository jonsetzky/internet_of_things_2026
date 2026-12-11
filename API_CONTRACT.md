# ESP ↔ cloud API contract

The ESP32 voice agent (`voice-agent/firmware/`) and the desktop tester (`tester/`) talk to the `payload-ingest` Cloudflare Worker (`worker/src/entry.py`). This document describes what the deployed Worker does and what both clients rely on.

Base URL: `https://payload-ingest.jkarna23.workers.dev`

## Audio format

All audio in both directions is raw PCM with no container or header:

- 8 kHz sample rate
- mono
- signed 16-bit, little-endian (s16le)

That is 2 bytes per sample, 16,000 bytes per second (128 kbps). Bodies are binary (`Content-Type: application/octet-stream`). No JSON, no base64.

The firmware always sends and expects 8 kHz. When the headset negotiates wideband HFP (mSBC, 16 kHz), `voice-agent/firmware/HfpAudio.cpp` converts between 16 kHz and 8 kHz on the device, so the wire format does not change.

## Frames

- One frame is 100 ms of audio: 800 samples, 1,600 bytes.
- Frames are numbered from 0 in both directions.
- Every frame is exactly 1,600 bytes except the last frame of a stream, which may be shorter. Its length is always a whole number of samples.

## Authentication

Every route requires a device key, sent as either:

- `X-Device-Key: <key>` (what the firmware and tester send), or
- `Authorization: Bearer <key>`

The Worker compares it against the `DEVICE_KEY` secret, which may hold several comma-separated keys so devices can be rotated one at a time. A missing or wrong key returns `401` with `{"error": "unauthorized", ...}`. If the secret is not set, every request is rejected.

## Sessions

`<session>` identifies one recording and its reply.

- The **client** generates it. The firmware and tester use a random UUIDv4 for each recording.
- The Worker accepts any non-empty string of at most 128 characters that contains no `/`. It does not check that the value is a UUID.
- A session does not expire. Its frames and reply stay in the D1 database until someone deletes them.
- Don't reuse a session ID. Once a session has a reply, `/fetch` keeps serving that reply, even if new frames are uploaded under the same ID.

## Flow

1. The ESP uploads frames `0, 1, 2, …` with `POST /ingest`, then `frame=-1` (EOF).
2. The ESP polls `GET /fetch?frame=0` until `X-Ready: true`.
3. It keeps fetching the next frames until it has frame `X-Last-Frame`.

The reply is generated when a client first fetches after EOF. That request runs speech-to-text, the LLM and text-to-speech before it returns, so it can take tens of seconds.

## `POST /ingest/<session>?frame=<n>`

Uploads microphone audio, one frame per request.

- Query `frame` (required): frame number. `-1` marks EOF (the recording is finished).
- Body: s16le PCM for frame `n`. Ignored when `frame=-1` (send an empty body with `Content-Length: 0`).

Success: `201 Created` with a JSON body for debugging:

```json
{"stored": true, "session": "<session>", "frame": 3, "bytes": 1600, "eof": false}
```

Ingest rules:

- Re-uploading a frame number replaces the stored frame, so retries are safe.
- Frames may arrive in any order. When the reply is generated, the Worker joins the frames that are stored at that moment, in frame order.
- A missing frame number is skipped silently; the gap is not filled with silence.
- Frames uploaded after the reply has been generated are stored but never used.
- The body length is not checked.

Errors (JSON body):

| Status | Cause |
|---|---|
| `400` | Bad session in the path; `frame` missing, not a number or less than `-1` |
| `401` | Missing or wrong device key |

## `GET /fetch/<session>?frame=<n>&count=<c>`

Polls for the reply audio. `POST` is accepted too and behaves the same.

- Query `frame` (required): number of the first requested frame, `0` or greater.
- Query `count` (optional): how many consecutive frames to return, `1` to `50`. Default `1`. Values outside that range are clamped, and a non-number counts as `1`.

The ESP starts at `frame=0`, then asks for the frame after the last one it received, and stops after frame `X-Last-Frame`. A repeated request returns the same data, so retries are safe.

All of these responses are `200 OK`, with `Cache-Control: no-store`.

### Response headers

| Header | Type | Present | Meaning |
|---|---|---|---|
| `X-Ready` | `true` / `false` | always | `true`: the reply is ready and this body is reply audio. `false`: no reply yet, and the body is empty. |
| `X-Frame` | number | when ready | First frame in this body. Equals the requested `frame`. |
| `X-Last-Frame` | number | when ready | Index of the last frame of the reply. The reply has `X-Last-Frame + 1` frames. `-1` means the reply has no audio. |
| `X-Count` | number | when ready | Number of frames in this body: at most `count`, and fewer near the end of the reply. |
| `X-Error` | text | on failure | Reply generation failed. Comes with `X-Ready: false`. Clients treat it as fatal for the session. |
| `X-Debug` | text | sometimes, when not ready | Why the reply isn't ready: `no-eof` (EOF not uploaded yet) or `processing` (another request is generating it). For logs only. |

Body: when `X-Ready: true`, the `X-Count` frames starting at `X-Frame`, one after another. Every frame is 1,600 bytes except the reply's last frame. When `X-Ready: false`, the body is empty.

### Cases

| State | Response |
|---|---|
| EOF not uploaded | `X-Ready: false`, `X-Debug: no-eof` |
| Another request is generating the reply | `X-Ready: false`, `X-Debug: processing` |
| Generation failed | `X-Ready: false`, `X-Error: <message>` |
| Ready, `frame` ≤ `X-Last-Frame` | `X-Ready: true`, `X-Count` ≥ 1, PCM body |
| Ready, `frame` > `X-Last-Frame` | `X-Ready: true`, `X-Count: 0`, empty body |
| Ready, nothing was heard or no answer | `X-Ready: true`, `X-Last-Frame: -1`, `X-Count: 0`, empty body |

If a request that is generating the reply stops for more than 60 seconds, the next fetch takes over generation.

Errors (JSON body):

| Status | Cause |
|---|---|
| `400` | Bad session in the path; `frame` missing, not a number or negative |
| `401` | Missing or wrong device key |

## Other responses

| Status | Cause |
|---|---|
| `404` | Unknown route or method: `{"error": "not found"}` |
| `500` | Unhandled exception in the Worker: `{"error": "unhandled", "detail": "..."}` |

## Maintenance routes

These are not used by the device.

- `POST /init`: creates the D1 tables. Run it once after deploying to a new database.
- `GET /status`: JSON summary of all sessions. `GET /status?session=<session>` returns one session's upload count, EOF flag, status, transcript, answer, error and reply frame count.

## Client behaviour

The firmware (`voice-agent/firmware/VoiceAgent.cpp`) and the tester (`tester/protocol.py`) both do this:

- **Polling:** while waiting for frame 0 they poll every 5 s. If a later fetch returns `X-Ready: false`, they poll again after 500 ms.
- **Timeouts:** the first fetch waits up to 60 s on the firmware and 120 s on the tester, because it may be generating the reply. Other requests wait 15 s.
- **Retries:** up to 3 attempts on network errors and on `408`, `429` and `5xx`, with backoff of 250 ms, 500 ms and so on (5 s while waiting for frame 0). Any other status, or any `X-Error`, ends the session.
- **Validation:** the response is rejected if `X-Frame` differs from the requested frame, `X-Last-Frame` changes during playback, or the body length does not match `X-Count`.
- **Batching:** the firmware asks for at most 2 frames per fetch (the size of its reply buffer). The tester asks for larger batches and runs up to 4 requests at the same time.
- A missing `X-Count` is read as `1` (or `0` past the end), for compatibility with older Workers.

## Open issues

1. **Failed sessions can't be retried.** `?retry=1` skips the `X-Error` response, but the Worker then never generates the reply again, so it keeps returning `X-Ready: false, X-Debug: processing`. The client has to record under a new session.
2. **Error status codes are inconsistent.** A generation failure returns `200` with `X-Error`, while request errors return `4xx`/`5xx` with JSON.
3. **No cleanup.** Sessions are never deleted, so D1 storage keeps growing.
4. **No size limits.** Ingest doesn't check the frame length, and there is no cap on frame count or recording length.
5. **Gaps are not detected.** A missing upload frame is not reported; the audio is joined without it.
6. **The device key is shared.** All devices use keys from the same list, there is no per-session ownership, and anyone with a valid key can read any session.
