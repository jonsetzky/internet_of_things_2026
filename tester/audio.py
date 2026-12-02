"""Windows audio capture and buffered playback."""

import ctypes
from collections import Counter
from contextlib import closing, contextmanager
from dataclasses import dataclass
from queue import Empty, Queue
from threading import Event, Thread

import sounddevice as sd

from protocol import FRAME_BYTES, SAMPLE_RATE, check_cancelled

RPC_E_CHANGED_MODE = 0x80010106
OUTPUT_LATENCY_SECONDS = 0.06


@dataclass(frozen=True)
class Device:
    index: int
    name: str
    wasapi: bool

    @contextmanager
    def open(self, stream_type, *, latency="low", **kwargs):
        # WASAPI needs COM on the thread that opens and starts the stream.
        ole32 = ctypes.windll.ole32 if self.wasapi else None
        com_result = ole32.CoInitializeEx(None, 0) if ole32 else None
        if com_result is not None and com_result < 0:
            code = com_result & 0xFFFFFFFF
            if code != RPC_E_CHANGED_MODE:
                raise RuntimeError(f"Windows audio initialization failed (0x{code:08X}).")
        try:
            with closing(stream_type(
                device=self.index, samplerate=SAMPLE_RATE, channels=1, dtype="int16",
                latency=latency, blocksize=0,
                extra_settings=sd.WasapiSettings(auto_convert=True) if self.wasapi else None,
                **kwargs,
            )) as stream:
                stream.start()
                yield stream
        finally:
            if ole32 and com_result in (0, 1):
                ole32.CoUninitialize()


def audio_devices(direction):
    hosts = sd.query_hostapis()
    devices = [
        Device(index, item["name"], hosts[item["hostapi"]]["name"] == "Windows WASAPI")
        for index, item in enumerate(sd.query_devices())
        if item[f"max_{direction}_channels"] > 0
    ]
    wasapi = [device for device in devices if device.wasapi]
    if wasapi:
        devices = wasapi
        default = next(host[f"default_{direction}_device"] for host in hosts
                       if host["name"] == "Windows WASAPI")
    else:
        default = sd.default.device[0 if direction == "input" else 1]

    counts = Counter(device.name for device in devices)
    choices = {
        device.name if counts[device.name] == 1 else f"{device.name} ({device.index})": device
        for device in devices
    }
    selection = next((name for name, device in choices.items() if device.index == default),
                     next(iter(choices), ""))
    return choices, selection


def record(device, released, cancel, clips, on_started, clip_frames=1):
    clip_bytes = clip_frames * FRAME_BYTES
    partial = bytearray()
    overflow = Event()

    def capture(indata, _samples, _time, status):
        if status.input_overflow:
            overflow.set()
        if released.is_set() or cancel.is_set():
            return
        partial.extend(indata[:])
        while len(partial) >= clip_bytes:
            clips.put(bytes(partial[:clip_bytes]))
            del partial[:clip_bytes]

    try:
        if released.is_set() or cancel.is_set():
            return
        with device.open(sd.RawInputStream, callback=capture) as stream:
            on_started()
            while not released.wait(0.025):
                if cancel.is_set() or overflow.is_set() or not stream.active:
                    break
            if not released.is_set():
                check_cancelled(cancel)
                if not overflow.is_set():
                    raise RuntimeError("The microphone stopped during recording.")
        if overflow.is_set():
            raise RuntimeError("The microphone dropped samples. Try recording again.")
        if partial and not cancel.is_set():
            clips.put(bytes(partial))
    except Exception as exc:
        clips.put(exc)
    finally:
        clips.put(None)


class Playback:
    def __init__(self, device, cancel, buffer_frames):
        self.device = device
        self.cancel = cancel
        self.frames = Queue(maxsize=buffer_frames)
        self.changed = Event()
        self.finished = Event()
        self.error = None
        self._enqueued = 0
        self.played = 0
        self.refilling = False
        self._all_frames_queued = False
        self._pcm = b""
        self._final = False

    def wait_for_space(self, minimum):
        while True:
            self.changed.clear()
            self.check()
            available = self.frames.maxsize - self.buffered
            if available >= minimum:
                return available
            self.changed.wait(0.05)

    def check(self):
        check_cancelled(self.cancel)
        if self.error is not None:
            raise self.error

    @property
    def buffered(self):
        # A partially submitted frame still occupies a slot until the callback finishes it.
        return self._enqueued - self.played

    def enqueue(self, frames, *, final):
        self._enqueued += len(frames)
        last_index = len(frames) - 1
        for index, pcm in enumerate(frames):
            self.frames.put_nowait((pcm, final and index == last_index))
        if final:
            self._all_frames_queued = True

    def start(self):
        Thread(target=self._play, name="speaker", daemon=True).start()

    def _render(self, output, _samples, _time, _status):
        if self.cancel.is_set():
            raise sd.CallbackAbort
        output[:] = bytes(len(output))
        if self.refilling:
            if not self._all_frames_queued and not self.frames.full():
                return
            self.refilling = False
        offset = 0
        while offset < len(output):
            if not self._pcm:
                try:
                    self._pcm, self._final = self.frames.get_nowait()
                except Empty:
                    self.refilling = True
                    return
            size = min(len(self._pcm), len(output) - offset)
            output[offset:offset + size] = self._pcm[:size]
            self._pcm = self._pcm[size:]
            offset += size
            if not self._pcm:
                self.played += 1
                self.changed.set()
                if self._final:
                    raise sd.CallbackStop

    def _play(self):
        drained = Event()
        try:
            with self.device.open(sd.RawOutputStream, callback=self._render,
                                  finished_callback=drained.set, latency=OUTPUT_LATENCY_SECONDS,
                                  prime_output_buffers_using_stream_callback=True) as stream:
                while not drained.wait(0.05):
                    if self.cancel.is_set():
                        stream.abort()
                        return
                    if not stream.active:
                        break
                if not self.cancel.is_set() and (not self._final or self._pcm):
                    raise RuntimeError("The output device stopped during playback.")
        except Exception as exc:
            self.error = exc
        finally:
            self.finished.set()
            self.changed.set()
