"""
Payload ingest Worker (Python).

Wire contract
-------------
All audio is raw PCM, no container: 8 kHz, mono, signed 16-bit little-endian
(s16le), 2 bytes per sample, 16,000 bytes per second. Bodies are binary
(`application/octet-stream`), never JSON and never base64.

A frame is 100 ms: 800 samples, 1,600 bytes. Frames are numbered from 0 in both
directions; every frame is exactly 1,600 bytes except the last frame of a
stream, which may be shorter.

Auth
----
Every route requires a device key, sent either as `X-Device-Key: <key>` or as
`Authorization: Bearer <key>`. The key comes from the `DEVICE_KEY` secret.

Routes
------
POST /init                      Create the D1 tables (run once after first deploy).
POST /ingest/<session>?frame=n  Upload microphone audio, one frame per request.
GET  /fetch/<session>?frame=n   Poll for reply audio. `count` (1-50, default 1).
GET  /status                    JSON debug summary (not part of the device contract).
"""

import base64
import binascii
import hmac
import struct
import uuid
from urllib.parse import parse_qs, urlparse

from workers import Response, WorkerEntrypoint

SAMPLE_RATE = 8000
CHANNELS = 1
BITS_PER_SAMPLE = 16
BYTES_PER_SAMPLE = BITS_PER_SAMPLE // 8

FRAME_MS = 100
FRAME_BYTES = SAMPLE_RATE * FRAME_MS // 1000 * BYTES_PER_SAMPLE

CLAIM_TIMEOUT_SECONDS = 60
MAX_FETCH_COUNT = 50

DEFAULT_STT_MODEL = "@cf/openai/whisper-large-v3-turbo"
DEFAULT_LLM_MODEL = "@cf/meta/llama-3.3-70b-instruct-fp8-fast"
DEFAULT_TTS_MODEL = "@cf/deepgram/aura-2-en"
DEFAULT_TTS_SPEAKER = "asteria"
DEFAULT_SYSTEM_PROMPT = (
    "You are a helpful voice assistant. The user spoke the message below and it "
    "was transcribed by speech-to-text, so it may contain recognition errors. "
    "Reply with a short, direct answer in plain text."
)

SCHEMA = [
    """CREATE TABLE IF NOT EXISTS frames (
         session_id  TEXT NOT NULL,
         frame       INTEGER NOT NULL,
         data        TEXT NOT NULL,
         byte_length INTEGER NOT NULL,
         received_at TEXT NOT NULL DEFAULT (datetime('now')),
         PRIMARY KEY (session_id, frame)
       )""",
    """CREATE TABLE IF NOT EXISTS responses (
         session_id TEXT PRIMARY KEY,
         status     TEXT NOT NULL DEFAULT 'processing',
         transcript TEXT,
         answer     TEXT,
         error      TEXT,
         created_at TEXT NOT NULL DEFAULT (datetime('now')),
         updated_at TEXT NOT NULL DEFAULT (datetime('now'))
       )""",
    """CREATE TABLE IF NOT EXISTS tts_frames (
         session_id  TEXT NOT NULL,
         frame       INTEGER NOT NULL,
         data        TEXT NOT NULL,
         byte_length INTEGER NOT NULL,
         PRIMARY KEY (session_id, frame)
       )""",
]


def _to_py(value):
    if value is None:
        return None
    if hasattr(value, "to_py"):
        return value.to_py()
    return value


def _is_null(value):
    """True for Python None and for JS null/undefined surfaced by Pyodide."""
    if value is None:
        return True
    if type(value).__name__ in ("JsNull", "JsUndefined"):
        return True
    try:
        from pyodide.ffi import JsProxy

        if isinstance(value, JsProxy):
            try:
                return bool(value.isNone())
            except Exception:
                return False
    except Exception:
        pass
    return False


def _as_int(value, default=None):
    """Coerce a possibly-JS-null value to int, falling back to the default."""
    if _is_null(value):
        return default
    try:
        return int(value)
    except (TypeError, ValueError):
        return default


def _decode_audio(data):
    if not isinstance(data, str):
        return None
    text = data.strip()
    if not text:
        return b""
    try:
        return base64.b64decode(text, validate=True)
    except (binascii.Error, ValueError):
        pass
    try:
        return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))
    except (binascii.Error, ValueError):
        return None


def _wav(pcm):
    block_align = CHANNELS * BYTES_PER_SAMPLE
    byte_rate = SAMPLE_RATE * block_align
    header = b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVE"
    header += b"fmt " + struct.pack(
        "<IHHIIHH", 16, 1, CHANNELS, SAMPLE_RATE, byte_rate, block_align, BITS_PER_SAMPLE
    )
    header += b"data" + struct.pack("<I", len(pcm))
    return header + pcm


async def _body_bytes(request):
    raw = None
    try:
        raw = await request.arrayBuffer()
    except Exception:
        raw = None
    if raw is None:
        try:
            raw = await request.bytes()
        except Exception:
            return b""
    if hasattr(raw, "to_py"):
        raw = raw.to_py()
    if isinstance(raw, memoryview):
        raw = raw.tobytes()
    if isinstance(raw, (bytes, bytearray)):
        return bytes(raw)
    return b""


async def _read_binary(result):
    if result is None:
        return b""
    if isinstance(result, (bytes, bytearray)):
        return bytes(result)
    if isinstance(result, memoryview):
        return result.tobytes()
    try:
        converted = result.to_py()
    except Exception:
        converted = None
    if isinstance(converted, (bytes, bytearray)):
        return bytes(converted)
    if isinstance(converted, memoryview):
        return converted.tobytes()
    if isinstance(converted, dict):
        for key in ("audio", "data", "body"):
            value = converted.get(key)
            if isinstance(value, (bytes, bytearray)):
                return bytes(value)
    try:
        from js import Response as JsResponse

        buffer = await JsResponse.new(result).arrayBuffer()
        return bytes(buffer.to_py())
    except Exception:
        return b""


def _pcm_response(pcm, headers):
    """Return raw PCM with the contract headers.

    The JS Response is built explicitly: the body is a real Uint8Array and the
    headers go through a Headers object, with every value coerced to a string
    and stripped of CR/LF, which the Headers constructor rejects.
    """
    from js import Headers, Object as JsObject, Response as JsResponse
    from pyodide.ffi import to_js

    hdrs = {"content-type": "application/octet-stream", "cache-control": "no-store"}
    hdrs.update(headers)

    js_headers = Headers.new()
    for key, value in hdrs.items():
        clean = str(value).replace("\r", " ").replace("\n", " ")
        js_headers.set(str(key), clean)

    init = JsObject.new()
    init.headers = js_headers

    return JsResponse.new(to_js(pcm), init)


def _provided_key(request):
    headers = request.headers
    value = None
    try:
        value = headers.get("X-Device-Key")
    except Exception:
        value = None
    if not value:
        try:
            auth = headers.get("Authorization") or ""
        except Exception:
            auth = ""
        if auth.lower().startswith("bearer "):
            value = auth[7:].strip()
    return (value or "").strip()


def _authorised(env, request):
    configured = (getattr(env, "DEVICE_KEY", None) or "").strip()
    if not configured:
        return False
    provided = _provided_key(request)
    if not provided:
        return False
    for candidate in configured.split(","):
        candidate = candidate.strip()
        if candidate and hmac.compare_digest(provided, candidate):
            return True
    return False


def _not_ready(extra=None):
    headers = {"X-Ready": "false"}
    if extra:
        headers.update(extra)
    return _pcm_response(b"", headers)


def _frame_response(pcm, frame, last_frame, count):
    return _pcm_response(
        pcm,
        {
            "X-Ready": "true",
            "X-Frame": str(frame),
            "X-Last-Frame": str(last_frame),
            "X-Count": str(count),
        },
    )


class Default(WorkerEntrypoint):
    async def fetch(self, request):
        try:
            return await self.route(request)
        except Exception as exc:  # noqa: BLE001 - never surface an opaque 1101
            detail = f"{type(exc).__name__}: {exc}"
            print(f"[unhandled] {detail}")
            return Response.json(
                {"error": "unhandled", "detail": detail[:400]}, status=500
            )

    async def route(self, request):
        parsed = urlparse(request.url)
        path = parsed.path.rstrip("/") or "/"
        method = request.method
        query = parse_qs(parsed.query)

        if not _authorised(self.env, request):
            return Response.json(
                {"error": "unauthorized", "hint": "send X-Device-Key"}, status=401
            )

        if path == "/init" and method == "POST":
            return await self.init_db()
        if path.startswith("/ingest/") and method == "POST":
            return await self.ingest(request, path[len("/ingest/"):], query)
        if path.startswith("/fetch/") and method in ("GET", "POST"):
            return await self.fetch_frame(path[len("/fetch/"):], query)
        if path == "/status" and method == "GET":
            return await self.status(query)

        return Response.json({"error": "not found"}, status=404)

    async def init_db(self):
        await self.env.DB.batch([self.env.DB.prepare(sql) for sql in SCHEMA])
        return Response.json({"initialised": True})

    async def ingest(self, request, session_id, query):
        session_id = session_id.strip()
        if not session_id or "/" in session_id or len(session_id) > 128:
            return Response.json({"error": "path must be /ingest/<session>"}, status=400)

        raw_frame = (query.get("frame") or [None])[0]
        if raw_frame is None:
            return Response.json({"error": "query parameter 'frame' is required"}, status=400)
        try:
            frame = int(raw_frame)
        except (TypeError, ValueError):
            return Response.json({"error": "query parameter 'frame' must be a number"}, status=400)
        if frame < -1:
            return Response.json({"error": "'frame' must be -1 or greater"}, status=400)

        pcm = b"" if frame == -1 else await _body_bytes(request)

        await self.env.DB.prepare(
            "INSERT OR REPLACE INTO frames "
            "(session_id, frame, data, byte_length) VALUES (?, ?, ?, ?)"
        ).bind(session_id, frame, base64.b64encode(pcm).decode(), len(pcm)).run()

        return Response.json(
            {"stored": True, "session": session_id, "frame": frame, "bytes": len(pcm), "eof": frame == -1},
            status=201,
        )

    async def fetch_frame(self, session_id, query):
        session_id = session_id.strip()
        if not session_id or "/" in session_id or len(session_id) > 128:
            return Response.json({"error": "path must be /fetch/<session>"}, status=400)

        raw_frame = (query.get("frame") or [None])[0]
        if raw_frame is None:
            return Response.json({"error": "query parameter 'frame' is required"}, status=400)
        try:
            frame = int(raw_frame)
        except (TypeError, ValueError):
            return Response.json({"error": "query parameter 'frame' must be a number"}, status=400)
        if frame < 0:
            return Response.json({"error": "'frame' must be 0 or greater"}, status=400)

        try:
            count = int((query.get("count") or ["1"])[0])
        except (TypeError, ValueError):
            count = 1
        count = max(1, min(count, MAX_FETCH_COUNT))

        row = _to_py(
            await self.env.DB.prepare(
                "SELECT r.status, r.transcript, r.answer, r.error, "
                "       (SELECT MAX(frame) FROM tts_frames "
                "         WHERE session_id = r.session_id) AS last_frame "
                "FROM responses r WHERE r.session_id = ?"
            ).bind(session_id).first()
        )

        if row and row.get("status") == "error":
            if (query.get("retry") or ["0"])[0] not in ("1", "true"):
                return _not_ready({"X-Error": str(row.get("error") or "")[:200]})

        if row and row.get("status") == "ready":
            return await self.serve_frames(session_id, frame, count, row.get("last_frame"))

        ended = _to_py(
            await self.env.DB.prepare(
                "SELECT COUNT(*) AS n FROM frames WHERE session_id = ? AND frame = -1"
            ).bind(session_id).first()
        )
        if not (ended or {}).get("n"):
            return _not_ready({"X-Debug": "no-eof"})

        if not await self.claim(session_id):
            return _not_ready({"X-Debug": "processing"})

        try:
            transcript, answer = await self.run_pipeline(session_id)
        except Exception as exc:
            message = f"{type(exc).__name__}: {exc}"[:500]
            print(f"[pipeline] {message}")
            await self.env.DB.prepare(
                "UPDATE responses SET status = 'error', error = ?, "
                "updated_at = datetime('now') WHERE session_id = ?"
            ).bind(message, session_id).run()
            return _not_ready({"X-Error": message[:200]})

        await self.env.DB.prepare(
            "UPDATE responses SET status = 'ready', transcript = ?, answer = ?, "
            "error = NULL, updated_at = datetime('now') WHERE session_id = ?"
        ).bind(transcript, answer, session_id).run()

        last = _to_py(
            await self.env.DB.prepare(
                "SELECT MAX(frame) AS last FROM tts_frames WHERE session_id = ?"
            ).bind(session_id).first()
        )
        return await self.serve_frames(session_id, frame, count, (last or {}).get("last"))

    async def claim(self, session_id):
        token = "processing:" + uuid.uuid4().hex

        await self.env.DB.prepare(
            "INSERT OR IGNORE INTO responses (session_id, status, updated_at) "
            "VALUES (?, ?, datetime('now'))"
        ).bind(session_id, token).run()

        row = _to_py(
            await self.env.DB.prepare(
                "SELECT status FROM responses WHERE session_id = ?"
            ).bind(session_id).first()
        ) or {}
        if row.get("status") == token:
            return True

        current = row.get("status") or ""
        if not current.startswith("processing"):
            return False

        await self.env.DB.prepare(
            "UPDATE responses SET status = ?, updated_at = datetime('now') "
            "WHERE session_id = ? AND status = ? "
            "AND updated_at < datetime('now', ?)"
        ).bind(token, session_id, current, f"-{CLAIM_TIMEOUT_SECONDS} seconds").run()

        check = _to_py(
            await self.env.DB.prepare(
                "SELECT status FROM responses WHERE session_id = ?"
            ).bind(session_id).first()
        ) or {}
        return check.get("status") == token

    async def serve_frames(self, session_id, frame, count, last_frame):
        last_frame = _as_int(last_frame, None)
        if last_frame is None:
            return _frame_response(b"", frame, -1, 0)
        if frame > last_frame:
            return _frame_response(b"", frame, last_frame, 0)

        end = min(frame + count - 1, last_frame)
        rows = _to_py(
            await self.env.DB.prepare(
                "SELECT data FROM tts_frames WHERE session_id = ? "
                "AND frame >= ? AND frame <= ? ORDER BY frame ASC"
            ).bind(session_id, frame, end).all()
        )
        results = (rows or {}).get("results", [])

        pcm = bytearray()
        for item in results:
            chunk = _decode_audio(item.get("data") or "")
            if chunk:
                pcm.extend(chunk)

        return _frame_response(bytes(pcm), frame, last_frame, len(results))

    async def run_pipeline(self, session_id):
        rows = _to_py(
            await self.env.DB.prepare(
                "SELECT frame, data FROM frames WHERE session_id = ? AND frame >= 0 ORDER BY frame ASC"
            ).bind(session_id).all()
        )
        frames = (rows or {}).get("results", [])
        pcm = bytearray()
        for row in frames:
            chunk = _decode_audio(row.get("data") or "")
            if chunk:
                pcm.extend(chunk)
        if not pcm:
            raise ValueError("session contains no audio frames")

        audio_b64 = base64.b64encode(_wav(bytes(pcm))).decode()
        stt = _to_py(
            await self.env.AI.run(
                getattr(self.env, "STT_MODEL", None) or DEFAULT_STT_MODEL,
                {"audio": audio_b64, "task": "transcribe", "vad_filter": True},
            )
        )
        transcript = ((stt or {}).get("text") or "").strip()
        if not transcript:
            return "", ""

        answer = await self.ask_llm(transcript)
        if not answer:
            return transcript, ""

        await self.synthesise(session_id, answer)
        return transcript, answer

    async def ask_llm(self, transcript):
        model = getattr(self.env, "LLM_MODEL", None) or DEFAULT_LLM_MODEL
        system_prompt = getattr(self.env, "SYSTEM_PROMPT", None) or DEFAULT_SYSTEM_PROMPT

        messages = [
            {"role": "system", "content": system_prompt},
            {"role": "user", "content": transcript},
        ]

        attempts = [
            {"messages": messages, "max_tokens": 512, "reasoning_effort": "low"},
            {"messages": messages, "max_tokens": 512},
            {
                "prompt": f"{system_prompt}\n\nTranscript:\n{transcript}\n\nAnswer:",
                "max_tokens": 512,
            },
        ]

        last_error = None
        for payload in attempts:
            try:
                out = _to_py(await self.env.AI.run(model, payload))
            except Exception as exc:  # noqa: BLE001
                last_error = exc
                continue
            answer = ((out or {}).get("response") or "").strip()
            if answer:
                return answer

        if last_error is not None:
            raise last_error
        return ""

    async def synthesise(self, session_id, text):
        spoken = await self.env.AI.run(
            getattr(self.env, "TTS_MODEL", None) or DEFAULT_TTS_MODEL,
            {
                "text": text,
                "speaker": getattr(self.env, "TTS_SPEAKER", None) or DEFAULT_TTS_SPEAKER,
                "encoding": "linear16",
                "container": "none",
                "sample_rate": SAMPLE_RATE,
            },
        )
        pcm = await _read_binary(spoken)
        if not pcm:
            raise ValueError("text-to-speech returned no audio")
        if pcm[:4] == b"RIFF" and pcm[8:12] == b"WAVE":
            offset = pcm.find(b"data")
            if offset != -1:
                pcm = pcm[offset + 8:]

        await self.env.DB.prepare("DELETE FROM tts_frames WHERE session_id = ?").bind(session_id).run()
        chunks = [pcm[i:i + FRAME_BYTES] for i in range(0, len(pcm), FRAME_BYTES)]
        statements = [
            self.env.DB.prepare(
                "INSERT OR REPLACE INTO tts_frames (session_id, frame, data, byte_length) VALUES (?, ?, ?, ?)"
            ).bind(session_id, index, base64.b64encode(chunk).decode(), len(chunk))
            for index, chunk in enumerate(chunks)
        ]
        for start in range(0, len(statements), 50):
            await self.env.DB.batch(statements[start:start + 50])
        return len(chunks)

    async def status(self, query):
        session_id = (query.get("session") or query.get("session_id") or [None])[0]
        if session_id:
            inbound = _to_py(
                await self.env.DB.prepare(
                    "SELECT COUNT(*) AS frames, COALESCE(SUM(byte_length), 0) AS bytes, "
                    "MAX(received_at) AS last_received_at, "
                    "SUM(CASE WHEN frame = -1 THEN 1 ELSE 0 END) AS eof "
                    "FROM frames WHERE session_id = ?"
                ).bind(session_id).first()
            ) or {}
            answer = _to_py(
                await self.env.DB.prepare(
                    "SELECT status, transcript, answer, error FROM responses WHERE session_id = ?"
                ).bind(session_id).first()
            ) or {}
            outbound = _to_py(
                await self.env.DB.prepare(
                    "SELECT COUNT(*) AS frames, COALESCE(MAX(frame), -1) AS last FROM tts_frames WHERE session_id = ?"
                ).bind(session_id).first()
            ) or {}
            state = answer.get("status")
            if state and state.startswith("processing"):
                state = "processing"
            return Response.json({
                "session": session_id,
                "inbound_frames": inbound.get("frames", 0),
                "inbound_bytes": inbound.get("bytes", 0),
                "last_received_at": inbound.get("last_received_at"),
                "eof": bool(inbound.get("eof")),
                "status": state,
                "transcript": answer.get("transcript"),
                "answer": answer.get("answer"),
                "error": answer.get("error"),
                "reply_frames": outbound.get("frames", 0),
                "last_frame": _as_int(outbound.get("last"), -1),
            })

        rows = _to_py(
            await self.env.DB.prepare(
                "SELECT session_id, COUNT(*) AS frames, COALESCE(SUM(byte_length), 0) AS bytes, "
                "MAX(received_at) AS last_received_at, "
                "SUM(CASE WHEN frame = -1 THEN 1 ELSE 0 END) AS eof "
                "FROM frames GROUP BY session_id ORDER BY last_received_at DESC"
            ).all()
        )
        sessions = [
            {
                "session": r["session_id"],
                "frames": r["frames"],
                "bytes": r["bytes"],
                "last_received_at": r["last_received_at"],
                "eof": bool(r["eof"]),
            }
            for r in (rows or {}).get("results", [])
        ]
        return Response.json({"count": len(sessions), "sessions": sessions})
