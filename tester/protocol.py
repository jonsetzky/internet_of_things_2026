"""HTTP client for the voice agent's numbered PCM frames."""

import http.client
import os
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path
from queue import Empty, LifoQueue
from threading import Event
from urllib.parse import urlsplit

DEFAULT_URL = "https://payload-ingest.jkarna23.workers.dev"
SAMPLE_RATE = 8_000
SAMPLE_BYTES = 2
FRAME_MILLISECONDS = 100
FRAME_BYTES = SAMPLE_RATE * FRAME_MILLISECONDS // 1000 * SAMPLE_BYTES
READINESS_INTERVAL = 5.0
POLL_INTERVAL = 0.5
PARALLEL_REQUESTS = 4
ENV_FILE = Path(__file__).resolve().parents[1] / "worker" / ".env"


class AgentError(Exception):
    pass


class Cancelled(Exception):
    pass


def check_cancelled(cancel: Event):
    if cancel.is_set():
        raise Cancelled


def configured_device_key(base_url: str):
    key = os.environ.get("VOICE_TESTER_DEVICE_KEY", "").strip()
    if key or base_url.strip().rstrip("/").lower() != DEFAULT_URL:
        return key
    try:
        lines = ENV_FILE.read_text(encoding="utf-8-sig").splitlines()
    except FileNotFoundError:
        return ""
    for line in lines:
        name, _, value = line.partition("=")
        if name.strip() == "DEVICE_KEY":
            return value.strip().strip("\"'")
    return ""


@dataclass(frozen=True)
class ReplyBatch:
    frames: tuple[bytes, ...]
    last: int


class AgentClient:
    def __init__(self, base_url: str, cancel: Event, *, device_key: str = ""):
        url = urlsplit(base_url.strip())
        if (
            url.scheme not in ("http", "https")
            or not url.hostname
            or url.username is not None
            or url.query
            or url.fragment
        ):
            raise ValueError("Enter an HTTP or HTTPS base URL for the Worker.")
        connection = (
            http.client.HTTPSConnection if url.scheme == "https"
            else http.client.HTTPConnection
        )
        self.connection = connection(url.hostname, port=url.port)
        self.path = url.path.rstrip("/")
        self.cancel = cancel
        self.headers = {"Content-Type": "application/octet-stream"}
        if device_key:
            if not device_key.isascii() or not device_key.isprintable():
                raise ValueError("The configured device key must contain printable ASCII characters.")
            self.headers["X-Device-Key"] = device_key

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.connection.close()

    def _request(self, method, path, *, timeout, expected, body=None, retry_interval=None):
        connection = self.connection
        for attempt in range(3):
            check_cancelled(self.cancel)
            reused_socket = connection.sock is not None
            delay = 0.25 * (2 ** attempt) if retry_interval is None else retry_interval
            try:
                connection.timeout = timeout
                if reused_socket:
                    connection.sock.settimeout(timeout)
                connection.request(
                    method, self.path + path, body=body, headers=self.headers,
                )
                with connection.getresponse() as response:
                    status = response.status
                    headers = response.headers
                    data = response.read()
            except (OSError, http.client.HTTPException) as exc:
                connection.close()
                error = AgentError(f"{method} {path}: {exc}")
                if reused_socket and retry_interval is None and isinstance(exc, ConnectionError):
                    # The peer may have closed an idle keep-alive connection.
                    delay = 0
            else:
                check_cancelled(self.cancel)
                if headers.get("X-Error"):
                    raise AgentError(headers["X-Error"])
                if status == expected:
                    return headers, data
                detail = data.decode("utf-8", errors="replace").strip()[:180]
                error = AgentError(f"{method} {path}: HTTP {status} {detail}".rstrip())
                if status not in (408, 429) and not 500 <= status <= 599:
                    raise error
            if attempt < 2 and self.cancel.wait(delay):
                raise Cancelled
        raise error

    def upload(self, session, frame, pcm):
        self._request(
            "POST", f"/ingest/{session}?frame={frame}",
            timeout=15, expected=201, body=pcm,
        )

    def fetch(self, session, frame, *, count=1, expected_last=None):
        checking_readiness = frame == 0 and expected_last is None
        path = f"/fetch/{session}?frame={frame}"
        if count > 1:
            path += f"&count={count}"
        while True:
            headers, pcm = self._request(
                "GET", path,
                timeout=120 if checking_readiness else 15, expected=200,
                retry_interval=READINESS_INTERVAL if checking_readiness else None,
            )
            ready = headers.get("X-Ready", "").strip().lower()
            if ready == "true":
                break
            if ready != "false":
                raise AgentError("Fetch response is missing a valid X-Ready header.")
            if self.cancel.wait(READINESS_INTERVAL if checking_readiness else POLL_INTERVAL):
                raise Cancelled

        try:
            index = int(headers.get("X-Frame", ""))
            last = int(headers.get("X-Last-Frame", ""))
            # Older Workers return one frame and omit X-Count.
            received = int(headers.get("X-Count", "1" if index <= last else "0"))
        except ValueError as exc:
            raise AgentError("Fetch response has invalid frame headers.") from exc
        if index != frame or last < -1 or (expected_last is not None and last != expected_last):
            raise AgentError(f"Unexpected reply frame {index} of {last} (requested {frame}).")
        available = max(0, last - frame + 1)
        if not min(1, available) <= received <= min(count, available):
            raise AgentError(f"Fetch returned an invalid X-Count ({received}) at frame {frame}.")

        size = len(pcm)
        if frame > last:
            valid = size == 0
        elif received == available:
            # Only the last frame in the reply may contain fewer than 800 samples.
            valid = (received - 1) * FRAME_BYTES < size <= received * FRAME_BYTES
            valid = valid and size % SAMPLE_BYTES == 0
        else:
            valid = size == received * FRAME_BYTES
        if not valid:
            raise AgentError(f"Reply batch at frame {frame} has an invalid PCM length ({size} bytes).")
        frames = tuple(pcm[offset:offset + FRAME_BYTES] for offset in range(0, size, FRAME_BYTES))
        return ReplyBatch(frames, last)


class AgentRequests:
    """Run independent frame requests on reusable HTTP connections."""

    def __init__(self, base_url, cancel, *, device_key=""):
        self.base_url = base_url
        self.cancel = cancel
        self.device_key = device_key
        # Prefer the last-used connection, including across EOF and the first reply fetches.
        self.idle = LifoQueue()
        self.idle.put(AgentClient(base_url, cancel, device_key=device_key))
        self.executor = ThreadPoolExecutor(max_workers=PARALLEL_REQUESTS, thread_name_prefix="frame")

    def __enter__(self):
        return self

    def __exit__(self, exc_type, *_):
        if exc_type is not None:
            self.cancel.set()
        self.executor.shutdown(cancel_futures=True)
        while not self.idle.empty():
            self.idle.get_nowait().connection.close()

    def submit(self, method, *args, **kwargs):
        return self.executor.submit(self.request, method, *args, **kwargs)

    def request(self, method, *args, **kwargs):
        check_cancelled(self.cancel)
        try:
            client = self.idle.get_nowait()
        except Empty:
            client = AgentClient(self.base_url, self.cancel, device_key=self.device_key)
        try:
            return method(client, *args, **kwargs)
        finally:
            self.idle.put(client)
