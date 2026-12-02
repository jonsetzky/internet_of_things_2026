"""Push-to-talk desktop tester for the voice agent."""

import tkinter as tk
from concurrent.futures import FIRST_COMPLETED, wait
from queue import Empty, Queue
from threading import Event, Thread
from tkinter import ttk
from uuid import uuid4

from audio import Playback, audio_devices, record
from protocol import (
    DEFAULT_URL, FRAME_MILLISECONDS, PARALLEL_REQUESTS, AgentClient, AgentRequests, Cancelled,
    check_cancelled, configured_device_key,
)

CLIP_LENGTHS_MS = tuple(frame_count * FRAME_MILLISECONDS for frame_count in range(1, 6))
MIN_BUFFER_CLIPS = 2
DEFAULT_BUFFER_CLIPS = 3
MAX_BUFFER_CLIPS = 20


class Conversation:
    def __init__(
        self, base_url, microphone, speaker, buffer_clips=DEFAULT_BUFFER_CLIPS,
        clip_ms=FRAME_MILLISECONDS,
    ):
        if clip_ms not in CLIP_LENGTHS_MS:
            raise ValueError("Choose a clip length from 100 to 500 ms in 100 ms steps.")
        if not MIN_BUFFER_CLIPS <= buffer_clips <= MAX_BUFFER_CLIPS:
            raise ValueError("Choose a playback buffer from 2 to 20 clips.")
        self.id = str(uuid4())
        self.released = Event()
        self.cancel = Event()
        self.finished = Event()
        self.requests = AgentRequests(base_url, self.cancel, device_key=configured_device_key(base_url))
        self.microphone = microphone
        self.speaker = speaker
        self.clip_frames = clip_ms // FRAME_MILLISECONDS
        self.buffer_clips = buffer_clips
        self.buffer_frames = buffer_clips * self.clip_frames
        self.status = "Opening microphone…"
        self.sent = 0
        self.total = None
        self.playback = None

    def start(self):
        Thread(target=self._run, name="conversation", daemon=True).start()

    def _recording_started(self):
        self.status = "Recording and uploading…"

    def _run(self):
        try:
            with self.requests as requests:
                self._upload(requests)
                check_cancelled(self.cancel)
                if not self.sent:
                    self.status = "No audio captured. Hold the button while you speak."
                    return
                self.status = "Sending end of recording…"
                requests.request(AgentClient.upload, self.id, -1, b"")
                self._play_reply(requests)
        except Cancelled:
            self.status = "Session cancelled."
        except Exception as exc:
            self.status = f"Session error — {exc}"
        finally:
            self.finished.set()
            self.cancel.set()

    def _upload(self, requests):
        clips = Queue()
        Thread(target=record, name="microphone", daemon=True, args=(
            self.microphone, self.released, self.cancel, clips, self._recording_started,
            self.clip_frames,
        )).start()

        pending = set()
        index = 0
        recorded = False
        while pending or not recorded:
            check_cancelled(self.cancel)
            completed = {future for future in pending if future.done()}
            for future in completed:
                future.result()
                self.sent += 1
            pending.difference_update(completed)
            if recorded or len(pending) == PARALLEL_REQUESTS:
                if pending:
                    wait(pending, timeout=0.05, return_when=FIRST_COMPLETED)
                continue
            try:
                clip = clips.get(timeout=0.05)
            except Empty:
                continue
            if clip is None:
                recorded = True
                continue
            if isinstance(clip, Exception):
                raise clip
            pending.add(requests.submit(AgentClient.upload, self.id, index, clip))
            index += 1

    def _play_reply(self, requests):
        self.status = "Waiting for the Worker to generate a reply…"
        batch = requests.request(AgentClient.fetch, self.id, 0, count=self.buffer_frames)
        last = batch.last
        self.total = last + 1
        if not self.total:
            self.status = "The Worker returned an empty reply."
            return

        playback = self.playback = Playback(self.speaker, self.cancel, self.buffer_frames)
        self.status = "Buffering the reply…"
        next_frame = 0
        started = False
        prebuffer = min(self.buffer_frames, self.total)
        refill_threshold = max(1, min(5, self.buffer_clips // 2)) * self.clip_frames

        while True:
            playback.check()
            next_frame += len(batch.frames)
            remaining = self.total - next_frame
            playback.enqueue(batch.frames, final=not remaining)
            del batch
            if next_frame == prebuffer and not started:
                playback.start()
                self.status = "Playing the reply…"
                started = True
            if not remaining:
                break
            minimum = min(remaining, refill_threshold) if started else 1
            available = playback.wait_for_space(minimum)
            count = min(available, remaining)
            if started and count < remaining:
                count -= count % self.clip_frames
            batch = requests.request(
                AgentClient.fetch, self.id, next_frame,
                count=count, expected_last=last,
            )

        while not playback.finished.wait(0.05):
            playback.check()
        playback.check()
        self.status = "Reply finished."


class Tester:
    def __init__(self, root):
        self.root = root
        self.current = None
        self.held = None
        self.endpoint = tk.StringVar(value=DEFAULT_URL)
        self.session = tk.StringVar()
        self.status = tk.StringVar(value="Ready.")
        self.uploaded = tk.StringVar(value="0")
        self.played = tk.StringVar(value="—")
        self.buffered = tk.StringVar()

        root.title("Voice Agent Tester")
        root.minsize(630, 445)
        root.configure(background="#f2f5f9")
        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure("TFrame", background="#f2f5f9")
        style.configure("TLabel", background="#f2f5f9", foreground="#172335",
                        font=("Segoe UI", 10))
        style.configure("Title.TLabel", font=("Segoe UI Semibold", 21))
        style.configure("Status.TLabel", font=("Segoe UI Semibold", 11))
        style.configure("Hint.TLabel", foreground="#4b5c72", font=("Segoe UI", 9))
        style.configure("TButton", padding=(13, 8), font=("Segoe UI", 10))
        style.configure("TEntry", padding=5)
        style.configure("TCombobox", padding=5)

        content = ttk.Frame(root, padding=23)
        content.pack(fill="both", expand=True)
        content.columnconfigure((0, 1), weight=1, uniform="device")
        ttk.Label(content, text="Voice Agent Tester", style="Title.TLabel").grid(
            row=0, columnspan=2, sticky="w", pady=(0, 14),
        )
        ttk.Label(content, text="Worker URL").grid(row=1, columnspan=2, sticky="w")
        self.url_entry = ttk.Entry(content, textvariable=self.endpoint)
        self.url_entry.grid(row=2, columnspan=2, sticky="ew", pady=(3, 12))

        self.mics, self.mic_picker = self._device_picker(content, 0, "Microphone", "input")
        self.speakers, self.speaker_picker = self._device_picker(content, 1, "Speaker", "output")

        settings = ttk.Frame(content)
        settings.grid(row=5, columnspan=2, sticky="w", pady=(12, 0))
        ttk.Label(settings, text="Clip length (ms)").pack(side="left", padx=(0, 8))
        self.clip_picker = ttk.Combobox(settings, values=CLIP_LENGTHS_MS, state="readonly", width=5)
        self.clip_picker.set(FRAME_MILLISECONDS)
        self.clip_picker.pack(side="left", padx=(0, 18))

        ttk.Label(settings, text="Playback buffer (clips)").pack(side="left", padx=(0, 8))
        self.buffer_picker = ttk.Combobox(
            settings, values=tuple(range(MIN_BUFFER_CLIPS, MAX_BUFFER_CLIPS + 1)),
            state="readonly", width=4,
        )
        self.buffer_picker.set(DEFAULT_BUFFER_CLIPS)
        self.buffer_picker.pack(side="left")

        actions = ttk.Frame(content)
        actions.grid(row=6, columnspan=2, sticky="ew", pady=(14, 4))
        self.talk = tk.Button(
            actions, text="Hold to talk", font=("Segoe UI Semibold", 11), width=18,
            background="#174a83", foreground="white", activebackground="#123a67",
            activeforeground="white", disabledforeground="#c9d6e5", cursor="hand2",
            relief="flat", pady=8, highlightthickness=2, highlightbackground="#f2f5f9",
            highlightcolor="#2869af",
        )
        self.talk.pack(side="left", padx=(0, 8))
        self.cancel_button = ttk.Button(actions, text="Cancel", command=self._cancel)
        self.cancel_button.pack(side="left")
        ttk.Label(actions, text="Hold Space to use the keyboard.", style="Hint.TLabel").pack(
            side="left", padx=12,
        )

        ttk.Label(content, textvariable=self.status, style="Status.TLabel", wraplength=565).grid(
            row=7, columnspan=2, sticky="w", pady=(10, 8),
        )
        stats = ttk.Frame(content)
        stats.grid(row=8, columnspan=2, sticky="ew")
        stats.columnconfigure((0, 1, 2), weight=1, uniform="stat")
        for column, (label, value) in enumerate((
            ("Clips uploaded", self.uploaded), ("Reply frames played", self.played),
            ("Reply buffer (100 ms frames)", self.buffered),
        )):
            ttk.Label(stats, text=label, style="Hint.TLabel").grid(row=0, column=column, sticky="w")
            ttk.Label(stats, textvariable=value).grid(row=1, column=column, sticky="w")
        ttk.Label(content, text="Session ID").grid(row=9, columnspan=2, sticky="w", pady=(9, 0))
        self.session_entry = ttk.Entry(content, textvariable=self.session, state="readonly")
        self.session_entry.grid(row=10, columnspan=2, sticky="ew", pady=(3, 0))

        self.talk.bind("<ButtonPress-1>", self._mouse_down)
        self.talk.bind("<ButtonRelease-1>", lambda _event: self._release("mouse"))
        root.bind("<KeyPress-space>", self._space_down)
        root.bind("<KeyRelease-space>", self._space_up)
        root.bind("<Escape>", lambda _event: self._cancel())
        root.bind("<FocusOut>", lambda _event: root.after_idle(self._release_on_blur))
        root.protocol("WM_DELETE_WINDOW", self._close)

        if not self.mics or not self.speakers:
            self.status.set("Connect a microphone and speaker, then reopen the tester.")
        self._refresh()

    def _device_picker(self, parent, column, label, direction):
        devices, selected = audio_devices(direction)
        padx = (0, 8) if column == 0 else (8, 0)
        ttk.Label(parent, text=label).grid(row=3, column=column, sticky="w", padx=padx)
        picker = ttk.Combobox(parent, values=tuple(devices), state="readonly", width=34)
        picker.set(selected)
        picker.grid(row=4, column=column, sticky="ew", padx=padx, pady=(3, 0))
        return devices, picker

    def _active(self):
        return self.current and not (self.current.finished.is_set() or self.current.cancel.is_set())

    def _start(self, source):
        if self.held or self._active() or not (self.mics and self.speakers):
            return
        try:
            new = Conversation(
                self.endpoint.get(), self.mics[self.mic_picker.get()],
                self.speakers[self.speaker_picker.get()], int(self.buffer_picker.get()),
                int(self.clip_picker.get()),
            )
        except (OSError, ValueError) as exc:
            self.status.set(str(exc))
            self.current = None
            return
        self.current = new
        self.held = source
        self.session.set(new.id)
        new.start()

    def _mouse_down(self, _event):
        self.talk.focus_set()
        self._start("mouse")
        return "break"

    def _space_down(self, event):
        if event.widget not in (self.url_entry, self.session_entry, self.mic_picker,
                                self.speaker_picker, self.clip_picker, self.buffer_picker,
                                self.cancel_button):
            self._start("space")
            return "break"

    def _space_up(self, _event):
        if self.held == "space":
            return self._release("space")

    def _release(self, source):
        if self.held == source:
            self.held = None
            self.current.released.set()
        return "break"

    def _release_on_blur(self):
        if self.held and self.root.focus_displayof() is None:
            self._release(self.held)

    def _cancel(self):
        if self._active():
            self.current.cancel.set()
            self.current.released.set()
            self.held = None

    def _close(self):
        self._cancel()
        self.root.destroy()

    def _refresh(self):
        current = self.current
        active = self._active()
        holding = bool(active and self.held)
        can_talk = bool(self.mics and self.speakers and (holding or not active))
        self.talk.configure(state="normal" if can_talk else "disabled",
                            text="Release to send" if holding else "Hold to talk",
                            background="#943538" if holding else "#174a83")
        self.cancel_button.configure(state="normal" if active else "disabled")
        self.url_entry.configure(state="disabled" if active else "normal")
        self.mic_picker.configure(state="disabled" if active or not self.mics else "readonly")
        self.speaker_picker.configure(state="disabled" if active or not self.speakers else "readonly")
        self.clip_picker.configure(state="disabled" if active else "readonly")
        self.buffer_picker.configure(state="disabled" if active else "readonly")
        playback = current.playback if current else None
        if current:
            status = current.status
            if current.cancel.is_set() and not current.finished.is_set():
                status = "Session cancelled."
            elif active and not holding and status in ("Opening microphone…", "Recording and uploading…"):
                status = "Finishing microphone uploads…"
            elif active and playback and playback.refilling:
                status = "Refilling the reply buffer…"
            self.status.set(status)
            self.uploaded.set(str(current.sent))
            self.played.set("—" if current.total is None else
                            f"{playback.played if playback else 0} / {current.total}")
        clip_frames = int(self.clip_picker.get()) // FRAME_MILLISECONDS
        capacity = current.buffer_frames if active else int(self.buffer_picker.get()) * clip_frames
        buffered = max(0, min(capacity, playback.buffered)) if playback and active else 0
        self.buffered.set(f"{buffered} / {capacity}")
        self.root.after(50, self._refresh)


def main():
    root = tk.Tk()
    Tester(root)
    root.mainloop()
