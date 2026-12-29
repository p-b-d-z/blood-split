#!/usr/bin/env python3
"""Benchmark Blood Split startup, first-click preview latency, and multi-open memory.

The tool drives the real binary through X11/XTest on the current display, samples
/proc for RSS/PSS/CPU, and reads the optional BENCH trace lines emitted when
BLOOD_SPLIT_BENCH is set. Multi-open runs use the binary's --bench-open probe so
memory is measured without UI noise.

Examples:
  python3 tools/bench/bench.py startup --video video.mp4
  python3 tools/bench/bench.py interact --video video.mp4
  python3 tools/bench/bench.py interact --video video.mp4 --early-delay-ms 350
  python3 tools/bench/bench.py multi-open --video video.mp4
  python3 tools/bench/bench.py all --video video.mp4 --json /tmp/bench.json
"""

from __future__ import annotations

import argparse
import ctypes
import json
import math
import os
import queue
import subprocess
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Optional

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BIN = ROOT / "blood-split"

# Default layout geometry for the 1180x760 window with a 16:9 clip. The timeline
# track stack is 56 pt tall, starting after the top bar and file header.
TRACK_Y = 176.0
ROOT_PAD_X = 22.0
CARD_PAD_X = 14.0
PREVIEW_W_16_9 = 78.0 * (16.0 / 9.0)  # clamped to [88, 176] in model.blood
TRACK_GAP_X = 10.0
TL_PAD = 3.0


# ---------------------------------------------------------------- X11/XTest driver
class X11Driver:
    """Minimal Xlib/XTest bridge used to move the pointer and click the timeline."""

    def __init__(self) -> None:
        try:
            self.x11 = ctypes.CDLL("libX11.so.6")
            self.xtst = ctypes.CDLL("libXtst.so.6")
        except OSError as exc:
            raise RuntimeError("X11/libXtst is required for UI benchmarks") from exc
        self._bind()
        self.dpy = self.x11.XOpenDisplay(None)
        if not self.dpy:
            raise RuntimeError("cannot open X11 display (set DISPLAY)")
        self.root = self.x11.XDefaultRootWindow(self.dpy)
        self.pid_atom = self.x11.XInternAtom(self.dpy, b"_NET_WM_PID", 0)

    def _bind(self) -> None:
        x11 = self.x11
        xtst = self.xtst
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
        x11.XDefaultRootWindow.restype = ctypes.c_ulong
        x11.XQueryTree.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong)),
            ctypes.POINTER(ctypes.c_uint),
        ]
        x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
        x11.XInternAtom.restype = ctypes.c_ulong
        x11.XGetWindowProperty.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.c_ulong,
            ctypes.c_long,
            ctypes.c_long,
            ctypes.c_int,
            ctypes.c_ulong,
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.POINTER(ctypes.c_ubyte)),
        ]
        x11.XFree.argtypes = [ctypes.c_void_p]
        x11.XTranslateCoordinates.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.c_ulong,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_ulong),
        ]
        x11.XGetGeometry.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_uint),
            ctypes.POINTER(ctypes.c_uint),
            ctypes.POINTER(ctypes.c_uint),
            ctypes.POINTER(ctypes.c_uint),
        ]
        x11.XRaiseWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        x11.XSetInputFocus.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
        x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
        xtst.XTestFakeMotionEvent.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_ulong,
        ]
        xtst.XTestFakeButtonEvent.argtypes = [
            ctypes.c_void_p,
            ctypes.c_uint,
            ctypes.c_int,
            ctypes.c_ulong,
        ]

    def _window_pid(self, win: int) -> Optional[int]:
        actual = ctypes.c_ulong()
        fmt = ctypes.c_int()
        nitems = ctypes.c_ulong()
        after = ctypes.c_ulong()
        data = ctypes.POINTER(ctypes.c_ubyte)()
        rc = self.x11.XGetWindowProperty(
            self.dpy,
            win,
            self.pid_atom,
            0,
            1,
            0,
            0,
            ctypes.byref(actual),
            ctypes.byref(fmt),
            ctypes.byref(nitems),
            ctypes.byref(after),
            ctypes.byref(data),
        )
        if rc != 0 or not data or nitems.value == 0:
            return None
        value = int(ctypes.cast(data, ctypes.POINTER(ctypes.c_ulong))[0])
        self.x11.XFree(data)
        return value

    def _walk(self, win: int) -> list[int]:
        root = ctypes.c_ulong()
        parent = ctypes.c_ulong()
        count = ctypes.c_uint()
        children = ctypes.POINTER(ctypes.c_ulong)()
        self.x11.XQueryTree(
            self.dpy,
            win,
            ctypes.byref(root),
            ctypes.byref(parent),
            ctypes.byref(children),
            ctypes.byref(count),
        )
        out: list[int] = []
        for i in range(count.value):
            child = int(children[i])
            out.append(child)
            out.extend(self._walk(child))
        if children:
            self.x11.XFree(children)
        return out

    def find_window(self, pid: int, timeout_s: float = 10.0) -> int:
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            for win in self._walk(self.root):
                if self._window_pid(win) == pid:
                    return win
            time.sleep(0.01)
        raise RuntimeError(f"no X11 window found for pid {pid}")

    def window_origin(self, win: int) -> tuple[int, int]:
        x = ctypes.c_int()
        y = ctypes.c_int()
        child = ctypes.c_ulong()
        self.x11.XTranslateCoordinates(
            self.dpy, win, self.root, 0, 0, ctypes.byref(x), ctypes.byref(y), ctypes.byref(child)
        )
        return x.value, y.value

    def window_size(self, win: int) -> tuple[int, int]:
        root = ctypes.c_ulong()
        x = ctypes.c_int()
        y = ctypes.c_int()
        w = ctypes.c_uint()
        h = ctypes.c_uint()
        bw = ctypes.c_uint()
        depth = ctypes.c_uint()
        self.x11.XGetGeometry(
            self.dpy,
            win,
            ctypes.byref(root),
            ctypes.byref(x),
            ctypes.byref(y),
            ctypes.byref(w),
            ctypes.byref(h),
            ctypes.byref(bw),
            ctypes.byref(depth),
        )
        return int(w.value), int(h.value)

    def focus(self, win: int) -> None:
        # Raising is enough for pointer hit-testing; XSetInputFocus can raise BadMatch until
        # the window is viewable and is not needed for hover/click events.
        self.x11.XRaiseWindow(self.dpy, win)
        self.x11.XSync(self.dpy, 0)
        time.sleep(0.15)

    def move(self, x: int, y: int) -> None:
        self.xtst.XTestFakeMotionEvent(self.dpy, -1, x, y, 0)
        self.x11.XSync(self.dpy, 0)

    def click(self, x: int, y: int) -> None:
        self.xtst.XTestFakeMotionEvent(self.dpy, -1, x, y, 0)
        self.x11.XSync(self.dpy, 0)
        time.sleep(0.01)
        self.xtst.XTestFakeButtonEvent(self.dpy, 1, 1, 0)
        self.x11.XSync(self.dpy, 0)
        time.sleep(0.01)
        self.xtst.XTestFakeButtonEvent(self.dpy, 1, 0, 0)
        self.x11.XSync(self.dpy, 0)


def track_point(win_origin: tuple[int, int], win_size: tuple[int, int], frac: float) -> tuple[int, int]:
    """Root coordinates on the timeline track for a clip fraction in [0, 1]."""
    w = float(win_size[0])
    left = ROOT_PAD_X + CARD_PAD_X + PREVIEW_W_16_9 + TRACK_GAP_X
    right = w - ROOT_PAD_X - CARD_PAD_X
    track_w = right - left
    local_x = TL_PAD + max(0.0, min(1.0, frac)) * max(1.0, track_w - TL_PAD * 2.0)
    return int(round(win_origin[0] + left + local_x)), int(round(win_origin[1] + TRACK_Y))


# ---------------------------------------------------------------- trace + proc helpers
@dataclass
class TraceEvent:
    ts_ns: int
    name: str
    detail: str
    fields: dict[str, str] = field(default_factory=dict)


class TraceReader:
    def __init__(self, proc: subprocess.Popen) -> None:
        self.proc = proc
        self.events: list[TraceEvent] = []
        self.other_lines: list[str] = []
        self._cond = threading.Condition()
        self._thread = threading.Thread(target=self._read, daemon=True)
        self._thread.start()

    def _read(self) -> None:
        assert self.proc.stderr is not None
        for raw in self.proc.stderr:
            line = raw.rstrip("\n")
            if line.startswith("BENCH\t"):
                parts = line.split("\t", 3)
                if len(parts) >= 3:
                    try:
                        ts = int(parts[1])
                    except ValueError:
                        continue
                    detail = parts[3] if len(parts) > 3 else ""
                    fields: dict[str, str] = {}
                    for token in detail.split():
                        if "=" in token:
                            key, value = token.split("=", 1)
                            fields[key] = value
                    event = TraceEvent(ts, parts[2], detail, fields)
                    with self._cond:
                        self.events.append(event)
                        self._cond.notify_all()
            else:
                with self._cond:
                    self.other_lines.append(line)
                    self._cond.notify_all()

    def snapshot(self) -> list[TraceEvent]:
        with self._cond:
            return list(self.events)

    def wait_for(
        self, pred: Callable[[TraceEvent], bool], timeout_s: float, start_index: int = 0
    ) -> Optional[TraceEvent]:
        deadline = time.monotonic() + timeout_s
        idx = start_index
        with self._cond:
            while True:
                while idx < len(self.events):
                    event = self.events[idx]
                    idx += 1
                    if pred(event):
                        return event
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return None
                self._cond.wait(timeout=min(remaining, 0.2))

    def wait_name(self, name: str, timeout_s: float, start_index: int = 0) -> Optional[TraceEvent]:
        return self.wait_for(lambda e: e.name == name, timeout_s, start_index)

    def count(self) -> int:
        with self._cond:
            return len(self.events)


def read_proc(pid: int) -> tuple[int, int, int]:
    """Returns (rss_kb, pss_kb, cpu_ticks) for pid; missing fields become 0."""
    rss = 0
    pss = 0
    ticks = 0
    try:
        with open(f"/proc/{pid}/status", "r", encoding="utf-8") as fh:
            for line in fh:
                if line.startswith("VmRSS:"):
                    rss = int(line.split()[1])
                elif line.startswith("VmHWM:"):
                    pass
    except OSError:
        pass
    try:
        with open(f"/proc/{pid}/smaps_rollup", "r", encoding="utf-8") as fh:
            for line in fh:
                if line.startswith("Pss:"):
                    pss = int(line.split()[1])
                    break
    except OSError:
        pass
    try:
        with open(f"/proc/{pid}/stat", "r", encoding="utf-8") as fh:
            parts = fh.read().split()
            ticks = int(parts[13]) + int(parts[14])
    except (OSError, ValueError, IndexError):
        pass
    return rss, pss, ticks


def read_hwm(pid: int) -> int:
    try:
        with open(f"/proc/{pid}/status", "r", encoding="utf-8") as fh:
            for line in fh:
                if line.startswith("VmHWM:"):
                    return int(line.split()[1])
    except (OSError, ValueError):
        pass
    return 0


class ProcSampler:
    def __init__(self, pid: int, interval_s: float = 0.05) -> None:
        self.pid = pid
        self.interval_s = interval_s
        self.samples: list[tuple[int, int, int, int]] = []
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self) -> None:
        while not self._stop.is_set():
            rss, pss, ticks = read_proc(self.pid)
            if rss or pss or ticks:
                self.samples.append((time.monotonic_ns(), rss, pss, ticks))
            self._stop.wait(self.interval_s)

    def stop(self) -> None:
        self._stop.set()
        self._thread.join(timeout=1.0)

    def peak_rss_kb(self) -> int:
        return max((s[1] for s in self.samples), default=0)

    def peak_pss_kb(self) -> int:
        return max((s[2] for s in self.samples), default=0)

    def last(self) -> tuple[int, int, int, int]:
        return self.samples[-1] if self.samples else (0, 0, 0, 0)


def cpu_seconds_from_ticks(ticks: int) -> float:
    try:
        hz = os.sysconf(os.sysconf_names["SC_CLK_TCK"])
    except (ValueError, OSError):
        hz = 100
    return ticks / float(hz)


def start_app(binary: Path, args: list[str], env_extra: Optional[dict[str, str]] = None) -> subprocess.Popen:
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
    return subprocess.Popen(
        [str(binary), *args],
        stdin=subprocess.PIPE,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        text=True,
        bufsize=1,
        env=env,
    )


def stop_app(proc: subprocess.Popen, grace_s: float = 2.0) -> None:
    if proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=grace_s)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=2.0)


# ---------------------------------------------------------------- report helpers
def fmt_ms(ns: float) -> str:
    return f"{ns / 1e6:.1f} ms"


def fmt_s(ns: float) -> str:
    return f"{ns / 1e9:.3f} s"


def fmt_mb(kb: float) -> str:
    return f"{kb / 1024.0:.1f} MB"


# ---------------------------------------------------------------- startup benchmark
def bench_startup(args: argparse.Namespace) -> dict:
    binary = Path(args.binary)
    empty = bool(args.empty)
    video = "" if empty else str(Path(args.video).resolve())
    timeout_s = args.timeout_s
    runs = args.runs
    all_runs: list[dict] = []
    driver = X11Driver()
    label = "empty shell" if empty else Path(video).name

    print(f"\n== startup: {label} ({runs} run{'s' if runs != 1 else ''}, wait_prefill={args.wait_prefill})")
    for run in range(runs):
        spawn_ns = time.monotonic_ns()
        launch_args = [] if empty else [video]
        proc = start_app(binary, launch_args, {"BLOOD_SPLIT_BENCH": "1"})
        reader = TraceReader(proc)
        sampler = ProcSampler(proc.pid)
        try:
            win = driver.find_window(proc.pid, timeout_s=10.0)
            driver.focus(win)
            if empty:
                reader.wait_name("pump_first", timeout_s)
            elif args.wait_prefill:
                if reader.wait_name("prefill_done", timeout_s) is None:
                    raise RuntimeError("prefill_done timed out; increase --timeout-s")
            else:
                if reader.wait_name("preview_ready", timeout_s) is None:
                    raise RuntimeError("preview_ready timed out; increase --timeout-s")
                reader.wait_name("detect_done", timeout_s)
                reader.wait_name("thumbs_done", timeout_s)
            # Give the final draw and steady-state allocations a moment to land.
            time.sleep(0.35)
            rss, pss, ticks = read_proc(proc.pid)
            hwm = read_hwm(proc.pid)
            sampler.stop()
            events = reader.snapshot()
            elapsed_ns = time.monotonic_ns() - spawn_ns
        finally:
            stop_app(proc)

        by_name: dict[str, TraceEvent] = {}
        for event in events:
            by_name.setdefault(event.name, event)
        main_ev = by_name.get("main_enter")
        base_ts = main_ev.ts_ns if main_ev else spawn_ns

        def t_of(name: str) -> Optional[float]:
            event = by_name.get(name)
            return None if event is None else (event.ts_ns - base_ts) / 1e6

        def detail_t(name: str, key: str) -> Optional[int]:
            event = by_name.get(name)
            if event is None or key not in event.fields:
                return None
            try:
                return int(event.fields[key])
            except ValueError:
                return None

        entry = {
            "run": run + 1,
            "video": video,
            "wall_ns": elapsed_ns,
            "main_enter_vs_spawn_ms": (base_ts - spawn_ns) / 1e6,
            "window_open_ms": t_of("window_open"),
            "media_open_ns": detail_t("media_open_done", "open_ns"),
            "load_done_ms": t_of("load_done"),
            "pump_first_ms": t_of("pump_first"),
            "thumbs_done_ms": t_of("thumbs_done"),
            "thumbs_work_ns": detail_t("thumbs_done", "work_ns"),
            "preview_ready_ms": t_of("preview_ready"),
            "preview_latency_ns": detail_t("preview_ready", "latency_ns"),
            "preview_decode_ns": detail_t("preview_ready", "decode_ns"),
            "detect_done_ms": t_of("detect_done"),
            "detect_elapsed_ns": detail_t("detect_done", "elapsed_ns"),
            "detect_work_ns": detail_t("detect_done", "work_ns"),
            "detect_frames": detail_t("detect_done", "frames"),
            "prefill_done_ms": t_of("prefill_done"),
            "prefill_work_ns": detail_t("prefill_done", "work_ns"),
            "prefill_count": detail_t("prefill_done", "count"),
            "rss_kb": rss,
            "pss_kb": pss,
            "hwm_kb": max(hwm, sampler.peak_rss_kb()),
            "peak_pss_kb": sampler.peak_pss_kb(),
            "cpu_s": cpu_seconds_from_ticks(ticks),
        }
        all_runs.append(entry)
        fields = []
        for label, key, unit in [
            ("main_enter", "main_enter_vs_spawn_ms", "ms"),
            ("window_open", "window_open_ms", "ms"),
            ("load_done", "load_done_ms", "ms"),
            ("pump_first", "pump_first_ms", "ms"),
            ("thumbs_done", "thumbs_done_ms", "ms"),
            ("preview_ready", "preview_ready_ms", "ms"),
            ("detect_done", "detect_done_ms", "ms"),
            ("prefill_done", "prefill_done_ms", "ms"),
        ]:
            val = entry[key]
            if val is not None:
                fields.append(f"{label}={val:.1f}{unit}")
        print(f"  run {run + 1}: " + "  ".join(fields))
        if not empty:
            print(
                "    "
                + f"media_open={fmt_ms(entry['media_open_ns'] or 0)}"
                + f"  thumbs_work={fmt_s(entry['thumbs_work_ns'] or 0)}"
                + f"  preview_latency={fmt_s(entry['preview_latency_ns'] or 0)}"
                + f"  preview_decode={fmt_s(entry['preview_decode_ns'] or 0)}"
                + f"  detect_elapsed={fmt_s(entry['detect_elapsed_ns'] or 0)}"
                + f"  detect_work={fmt_s(entry['detect_work_ns'] or 0)}"
                + f"  prefill_work={fmt_s(entry['prefill_work_ns'] or 0)}"
            )
        print(
            "    "
            + f"RSS={fmt_mb(entry['rss_kb'])}  PSS={fmt_mb(entry['pss_kb'])}"
            + f"  peakRSS/VmHWM={fmt_mb(entry['hwm_kb'])}  peakPSS={fmt_mb(entry['peak_pss_kb'])}"
            + f"  CPU={entry['cpu_s']:.2f}s  wall={fmt_s(entry['wall_ns'])}"
        )
    return {"kind": "startup", "video": video, "empty": empty, "runs": all_runs}


# ---------------------------------------------------------------- interaction benchmark
def find_next_event(
    reader: TraceReader, start_idx: int, name: str, timeout_s: float
) -> tuple[Optional[TraceEvent], int]:
    deadline = time.monotonic() + timeout_s
    idx = start_idx
    while time.monotonic() < deadline:
        events = reader.snapshot()
        while idx < len(events):
            event = events[idx]
            idx += 1
            if event.name == name:
                return event, idx
        time.sleep(0.005)
    return None, idx


def send_hover(
    driver: X11Driver,
    proc: subprocess.Popen,
    reader: TraceReader,
    video: str,
    frac: float,
    timeout_s: float,
    click: bool = True,
) -> dict:
    win = driver.find_window(proc.pid, timeout_s=5.0)
    driver.focus(win)
    origin = driver.window_origin(win)
    size = driver.window_size(win)
    x, y = track_point(origin, size, frac)
    start_idx = reader.count()
    # Park the pointer away from the app first so reusing the same target coordinate still
    # produces a fresh Enter/Motion event on the next run.
    driver.move(1, 1)
    time.sleep(0.01)
    sent_ns = time.monotonic_ns()
    if click:
        driver.click(x, y)
    else:
        driver.move(x, y)
    target_event, idx = find_next_event(reader, start_idx, "preview_target", min(timeout_s, 15.0))
    result: dict = {
        "frac": frac,
        "x": x - origin[0],
        "y": y - origin[1],
        "click": click,
        "sent_ns": sent_ns,
        "target_event": None,
        "ready_event": None,
    }
    if target_event is None:
        result["error"] = "no preview_target trace"
        return result
    result["target_event"] = {
        "ts_ns": target_event.ts_ns,
        "delay_ms": (target_event.ts_ns - sent_ns) / 1e6,
        "key": target_event.fields.get("key"),
        "hit": "hit" in target_event.detail,
        "detail": target_event.detail,
    }
    if "hit" in target_event.detail:
        return result
    key = target_event.fields.get("key")
    ready_event: Optional[TraceEvent] = None
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        events = reader.snapshot()
        while idx < len(events):
            event = events[idx]
            idx += 1
            if event.name == "preview_ready" and event.fields.get("key") == key:
                ready_event = event
                break
        if ready_event is not None:
            break
        time.sleep(0.005)
    if ready_event is not None:
        result["ready_event"] = {
            "ts_ns": ready_event.ts_ns,
            "delay_ms": (ready_event.ts_ns - sent_ns) / 1e6,
            "latency_ns": int(ready_event.fields.get("latency_ns", "0")),
            "decode_ns": int(ready_event.fields.get("decode_ns", "0")),
            "slices": int(ready_event.fields.get("slices", "0")),
            "detail": ready_event.detail,
        }
    else:
        result["error"] = "no preview_ready trace"
    return result


def bench_interact(args: argparse.Namespace) -> dict:
    binary = Path(args.binary)
    video = str(Path(args.video).resolve())
    timeout_s = args.timeout_s
    driver = X11Driver()
    spawn_ns = time.monotonic_ns()
    proc = start_app(binary, [video], {"BLOOD_SPLIT_BENCH": "1"})
    reader = TraceReader(proc)
    sampler = ProcSampler(proc.pid)
    results: dict = {"kind": "interact", "video": video, "early_delay_ms": args.early_delay_ms, "steps": []}
    try:
        win = driver.find_window(proc.pid, timeout_s=10.0)
        driver.focus(win)
        if args.early_delay_ms is not None:
            load_done = reader.wait_name("load_done", timeout_s=10.0)
            if load_done is None:
                raise RuntimeError("load_done trace not observed")
            time.sleep(args.early_delay_ms / 1000.0)
            print(f"\n== interact (early trigger {args.early_delay_ms} ms after load_done): {Path(video).name}")
            for frac in args.sequence_fracs:
                step = send_hover(driver, proc, reader, video, frac, timeout_s)
                results["steps"].append(step)
                _print_step(step)
            results["phase"] = "early"
        else:
            if args.wait_prefill:
                ready_marker = reader.wait_name("prefill_done", timeout_s)
                if ready_marker is None:
                    raise RuntimeError("prefill_done timed out; increase --timeout-s")
            else:
                ready_marker = reader.wait_name("preview_ready", timeout_s)
                if ready_marker is None:
                    raise RuntimeError("preview_ready timed out; increase --timeout-s")
                reader.wait_name("detect_done", timeout_s)
                reader.wait_name("thumbs_done", timeout_s)
            time.sleep(0.2)
            print(f"\n== interact (settled, wait_prefill={args.wait_prefill}): {Path(video).name}")
            for frac in args.sequence_fracs:
                step = send_hover(driver, proc, reader, video, frac, timeout_s)
                results["steps"].append(step)
                _print_step(step)
            results["phase"] = "settled"
        rss, pss, ticks = read_proc(proc.pid)
        results["rss_kb"] = rss
        results["pss_kb"] = pss
        results["cpu_s"] = cpu_seconds_from_ticks(ticks)
        results["hwm_kb"] = max(read_hwm(proc.pid), sampler.peak_rss_kb())
        print(
            "  "
            + f"RSS={fmt_mb(rss)}  PSS={fmt_mb(pss)}  VmHWM={fmt_mb(results['hwm_kb'])}"
            + f"  CPU={results['cpu_s']:.2f}s  wall={fmt_s(time.monotonic_ns() - spawn_ns)}"
        )
    finally:
        sampler.stop()
        stop_app(proc)
    return results


def _print_step(step: dict) -> None:
    target = step.get("target_event")
    if not target:
        print(f"  frac={step['frac']:.3f}: {step.get('error', 'failed')}")
        return
    mode = "hit" if target["hit"] else "miss"
    line = f"  frac={step['frac']:.3f} {mode:4s} key={target.get('key')} target={target['delay_ms']:.1f} ms"
    ready = step.get("ready_event")
    if ready:
        line += (
            f"  ready={ready['delay_ms']:.1f} ms"
            + f"  (from_target={ready['latency_ns'] / 1e6:.1f} ms"
            + f", decode={ready['decode_ns'] / 1e6:.1f} ms"
            + f", slices={ready['slices']})"
        )
    elif step.get("error"):
        line += f"  {step['error']}"
    print(line)


# ---------------------------------------------------------------- multi-open benchmark
def run_multi_once(
    binary: Path, video: str, count: int, preview: bool, timeout_s: float
) -> dict:
    args = ["--bench-open", str(count)]
    if preview:
        args.append("--preview")
    args.append(video)
    spawn_ns = time.monotonic_ns()
    proc = start_app(binary, args)
    reader = TraceReader(proc)
    try:
        ready = reader.wait_name("bench_ready", timeout_s)
        if ready is None:
            raise RuntimeError(f"multi-open did not reach ready for count={count} preview={preview}")
        time.sleep(0.05)
        rss, pss, ticks = read_proc(proc.pid)
        hwm = read_hwm(proc.pid)
        elapsed_ns = time.monotonic_ns() - spawn_ns
        opens = [e for e in reader.snapshot() if e.name == "bench_open"]
        open_ns = [int(e.fields.get("open_ns", "0")) for e in opens]
        preview_ns = [int(e.fields.get("preview_ns", "0")) for e in opens]
    finally:
        if proc.stdin:
            try:
                proc.stdin.close()
            except OSError:
                pass
        try:
            proc.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            stop_app(proc)
    return {
        "count": count,
        "preview": preview,
        "ready_ms": elapsed_ns / 1e6,
        "rss_kb": rss,
        "pss_kb": pss,
        "hwm_kb": hwm,
        "cpu_s": cpu_seconds_from_ticks(ticks),
        "open_ms_avg": (sum(open_ns) / len(open_ns) / 1e6) if open_ns else None,
        "open_ms_first": open_ns[0] / 1e6 if open_ns else None,
        "preview_ms_avg": (sum(preview_ns) / len(preview_ns) / 1e6) if preview_ns else None,
    }


def linear_fit(points: list[tuple[float, float]]) -> dict:
    n = len(points)
    if n < 2:
        return {"slope_kb": None, "intercept_kb": None, "r2": None}
    mean_x = sum(x for x, _ in points) / n
    mean_y = sum(y for _, y in points) / n
    sxx = sum((x - mean_x) ** 2 for x, _ in points)
    sxy = sum((x - mean_x) * (y - mean_y) for x, y in points)
    slope = sxy / sxx if sxx else 0.0
    intercept = mean_y - slope * mean_x
    ss_tot = sum((y - mean_y) ** 2 for _, y in points)
    ss_res = sum((y - (slope * x + intercept)) ** 2 for x, y in points)
    r2 = 1.0 - (ss_res / ss_tot) if ss_tot else 1.0
    return {"slope_kb": slope, "intercept_kb": intercept, "r2": r2}


def bench_multi_open(args: argparse.Namespace) -> dict:
    binary = Path(args.binary)
    video = str(Path(args.video).resolve())
    modes = args.modes
    results: dict = {"kind": "multi-open", "video": video, "modes": {}}
    for mode in modes:
        preview = mode == "preview"
        counts = args.preview_counts if preview else args.raw_counts
        rows: list[dict] = []
        print(f"\n== multi-open ({'warm preview decoder + buffer' if preview else 'media open only'}): {Path(video).name}")
        for count in counts:
            row = run_multi_once(binary, video, count, preview, args.timeout_s)
            rows.append(row)
            print(
                f"  n={count:3d}  RSS={fmt_mb(row['rss_kb']):>9s}  PSS={fmt_mb(row['pss_kb']):>9s}"
                + f"  VmHWM={fmt_mb(row['hwm_kb']):>9s}  ready={row['ready_ms']:.0f} ms"
                + (f"  open_avg={row['open_ms_avg']:.1f} ms" if row["open_ms_avg"] else "")
                + (f"  preview_avg={row['preview_ms_avg']:.1f} ms" if row["preview_ms_avg"] else "")
            )
        fit_pss = linear_fit([(r["count"], r["pss_kb"]) for r in rows])
        fit_rss = linear_fit([(r["count"], r["rss_kb"]) for r in rows])
        steady = [r for r in rows if r["count"] >= 2]
        if steady:
            first = steady[0]
            last = steady[-1]
            delta = last["pss_kb"] - first["pss_kb"]
            marginal = delta / max(1, last["count"] - first["count"])
        else:
            marginal = fit_pss["slope_kb"]
        results["modes"][mode] = {
            "rows": rows,
            "fit_rss": fit_rss,
            "fit_pss": fit_pss,
            "marginal_pss_kb": marginal,
        }
        if fit_pss["slope_kb"] is not None:
            print(
                f"  linear fit PSS: {fmt_mb(fit_pss['slope_kb'])}/file + "
                f"{fmt_mb(fit_pss['intercept_kb'])} baseline (R^2={fit_pss['r2']:.5f})"
            )
        if fit_rss["slope_kb"] is not None:
            print(
                f"  linear fit RSS: {fmt_mb(fit_rss['slope_kb'])}/file + "
                f"{fmt_mb(fit_rss['intercept_kb'])} baseline (R^2={fit_rss['r2']:.5f})"
            )
    return results


def system_projection(results: dict) -> None:
    """Print rough file-count ceilings from available system memory."""
    meminfo: dict[str, int] = {}
    try:
        with open("/proc/meminfo", "r", encoding="utf-8") as fh:
            for line in fh:
                parts = line.split()
                if len(parts) >= 2:
                    meminfo[parts[0].rstrip(":")] = int(parts[1])
    except OSError:
        return
    avail_kb = meminfo.get("MemAvailable", 0)
    total_kb = meminfo.get("MemTotal", 0)
    if not avail_kb:
        return
    print("\n== system memory projections")
    print(f"  MemTotal={fmt_mb(total_kb)}  MemAvailable={fmt_mb(avail_kb)}")
    for mode, data in results.get("modes", {}).items():
        slope = data.get("fit_pss", {}).get("slope_kb")
        if not slope or slope <= 0:
            continue
        print(f"  {mode}: {fmt_mb(slope)}/file")
        for label, budget in [
            ("25% available", avail_kb * 0.25),
            ("50% available", avail_kb * 0.50),
            ("75% available", avail_kb * 0.75),
            ("1 GB", 1024.0 * 1024.0),
            ("2 GB", 2.0 * 1024.0 * 1024.0),
            ("4 GB", 4.0 * 1024.0 * 1024.0),
        ]:
            print(f"    {label:14s}: {int(budget / slope)} files")


# ---------------------------------------------------------------- CLI
def parse_counts(text: str) -> list[int]:
    out: list[int] = []
    for part in text.split(","):
        part = part.strip()
        if part:
            out.append(int(part))
    return sorted(set(out))


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=["startup", "interact", "multi-open", "all"])
    parser.add_argument("--video", default="", help="Path to the test video")
    parser.add_argument("--empty", action="store_true", help="Startup mode: launch with no video (empty shell)")
    parser.add_argument("--binary", default=str(DEFAULT_BIN), help="Path to blood-split binary")
    parser.add_argument("--runs", type=int, default=1, help="Startup runs to average/report")
    parser.add_argument("--timeout-s", type=float, default=180.0, help="Per-wait timeout in seconds")
    parser.add_argument("--json", default="", help="Write raw measurements as JSON")
    parser.add_argument("--wait-prefill", action="store_true", help="Wait for background preview prefill too")
    parser.add_argument(
        "--sequence",
        default="0.50,0.52,0.55,0.25,0.27",
        help="Timeline fractions to hover/click in interact mode",
    )
    parser.add_argument(
        "--early-delay-ms",
        type=float,
        default=None,
        help="Interact this many ms after load_done (measures startup-blocked click)",
    )
    parser.add_argument("--modes", default="raw,preview", help="Multi-open modes: raw,preview")
    parser.add_argument("--raw-counts", default="1,2,4,8,16,32,64", help="Counts for raw multi-open")
    parser.add_argument("--preview-counts", default="1,2,4,8,16", help="Counts for preview multi-open")
    args = parser.parse_args(argv)
    args.binary = str(Path(args.binary).resolve())
    if not Path(args.binary).exists():
        print(f"error: binary not found: {args.binary} (run scripts/build.sh)", file=sys.stderr)
        return 2
    needs_video = not (args.empty and args.command == "startup")
    if needs_video:
        if not args.video:
            print("error: --video is required", file=sys.stderr)
            return 2
        if not Path(args.video).exists():
            print(f"error: video not found: {args.video}", file=sys.stderr)
            return 2
    if args.timeout_s <= 0:
        print("error: --timeout-s must be positive", file=sys.stderr)
        return 2
    args.sequence_fracs = [float(x) for x in args.sequence.split(",") if x.strip()]
    args.modes = [m.strip() for m in args.modes.split(",") if m.strip()]
    args.raw_counts = parse_counts(args.raw_counts)
    args.preview_counts = parse_counts(args.preview_counts)
    if args.command == "interact":
        args.sequence = args.sequence_fracs

    empty = bool(args.empty and args.command == "startup")
    video = "" if empty else str(Path(args.video).resolve())
    payload: dict = {"timestamp": time.strftime("%Y-%m-%dT%H:%M:%S"), "video": video}
    if args.command in ("startup", "all") and empty:
        payload["startup"] = bench_startup(args)
    else:
        if args.command in ("startup", "all"):
            payload["startup"] = bench_startup(args)
        if args.command in ("interact", "all"):
            payload["interact"] = bench_interact(args)
        if args.command in ("multi-open", "all"):
            payload["multi-open"] = bench_multi_open(args)
            system_projection(payload["multi-open"])
    if args.json:
        out = Path(args.json)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        print(f"\nWrote {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
