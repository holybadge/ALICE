#!/usr/bin/env python3
"""Shared stdlib-only support for isolated local-backend benchmarks."""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass
from functools import lru_cache
import json
import os
from pathlib import Path
import queue
import subprocess
import threading
import time
import uuid


TERMINAL_JOB_STATUSES = {"succeeded", "failed", "cancelled"}


def uuid7() -> str:
    value = bytearray(int(time.time() * 1000).to_bytes(6, "big") + os.urandom(10))
    value[6] = (value[6] & 0x0F) | 0x70
    value[8] = (value[8] & 0x3F) | 0x80
    return str(uuid.UUID(bytes=bytes(value)))


def percentile(values: list[int] | list[float], fraction: float) -> float | None:
    """Return a nearest-rank percentile without an optional statistics package."""
    if not values:
        return None
    if not 0 <= fraction <= 1:
        raise ValueError("percentile fraction must be within [0, 1]")
    ordered = sorted(values)
    index = min(len(ordered) - 1, max(0, int((len(ordered) - 1) * fraction + 0.5)))
    return float(ordered[index])


def _read_rss_bytes(pid: int) -> int | None:
    if pid <= 0:
        return None
    if os.name == "nt":
        return _read_windows_rss_bytes(pid)
    try:
        for line in Path(f"/proc/{pid}/status").read_text().splitlines():
            if line.startswith("VmRSS:"):
                return int(line.split()[1]) * 1024
    except (OSError, ValueError):
        return None
    return None


@lru_cache(maxsize=1)
def _windows_memory_api():
    import ctypes
    from ctypes import wintypes

    class ProcessMemoryCounters(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("PageFaultCount", wintypes.DWORD),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    psapi = ctypes.WinDLL("psapi", use_last_error=True)
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL
    psapi.GetProcessMemoryInfo.argtypes = [
        wintypes.HANDLE, ctypes.POINTER(ProcessMemoryCounters), wintypes.DWORD,
    ]
    psapi.GetProcessMemoryInfo.restype = wintypes.BOOL
    return kernel32, psapi, ProcessMemoryCounters


def _read_windows_rss_bytes(pid: int) -> int | None:
    import ctypes

    kernel32, psapi, counters_type = _windows_memory_api()
    # WorkingSetSize is resident memory; PagefileUsage is a different metric.
    handle = kernel32.OpenProcess(0x1000 | 0x0010, False, pid)
    if not handle:
        return None
    try:
        counters = counters_type()
        counters.cb = ctypes.sizeof(counters)
        if not psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb):
            return None
        return int(counters.WorkingSetSize)
    finally:
        kernel32.CloseHandle(handle)


@dataclass(frozen=True)
class JobMeasurement:
    total_seconds: float
    first_progress_seconds: float | None
    event_count: int
    completed: int
    total: int


class LocalBackendBenchmark:
    """Run sequential typed jobs against one isolated local-backend process."""

    def __init__(
        self,
        backend: Path,
        database: Path,
        environment: dict[str, str],
    ) -> None:
        self._process = subprocess.Popen(
            [str(backend), "--stdio", "--database", str(database)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=environment,
            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
        )
        if self._process.stdin is None or self._process.stdout is None or self._process.stderr is None:
            self._process.kill()
            raise RuntimeError("local backend pipes are unavailable")
        self._frames: queue.Queue[str | None] = queue.Queue()
        self._stderr_tail: deque[str] = deque(maxlen=40)
        self._reader = threading.Thread(target=self._read_frames, daemon=True)
        self._stderr_reader = threading.Thread(target=self._read_stderr, daemon=True)
        self._sampling_stopped = threading.Event()
        self._rss_lock = threading.Lock()
        self.initial_rss_bytes = _read_rss_bytes(self._process.pid)
        self.peak_rss_bytes = self.initial_rss_bytes
        self._rss_sampler = threading.Thread(target=self._sample_rss, daemon=True)
        self._reader.start()
        self._stderr_reader.start()
        self._rss_sampler.start()

    @property
    def pid(self) -> int:
        return self._process.pid

    def begin_rss_window(self) -> int | None:
        """Reset peak RSS accounting and return the current sidecar RSS."""
        with self._rss_lock:
            current = _read_rss_bytes(self._process.pid)
            self.initial_rss_bytes = current
            self.peak_rss_bytes = current
        return current

    def _read_frames(self) -> None:
        assert self._process.stdout is not None
        for line in self._process.stdout:
            self._frames.put(line)
        self._frames.put(None)

    def _read_stderr(self) -> None:
        assert self._process.stderr is not None
        for line in self._process.stderr:
            self._stderr_tail.append(line.rstrip())

    def _sample_rss(self) -> None:
        while not self._sampling_stopped.is_set():
            with self._rss_lock:
                rss = _read_rss_bytes(self._process.pid)
                if rss is not None:
                    self.peak_rss_bytes = max(self.peak_rss_bytes or rss, rss)
            if rss is None and self._process.poll() is not None:
                return
            self._sampling_stopped.wait(0.02)

    def run_job(
        self,
        method: str,
        params: dict[str, object],
        job_id: str,
        timeout_seconds: float,
    ) -> JobMeasurement:
        if timeout_seconds <= 0:
            raise TimeoutError("benchmark timeout expired before job submission")
        request_id = uuid7()
        frame = {
            "v": 1,
            "id": request_id,
            "method": method,
            "params": params,
        }
        assert self._process.stdin is not None
        self._process.stdin.write(json.dumps(frame, separators=(",", ":")) + "\n")
        self._process.stdin.flush()
        started = time.perf_counter()
        response_received = False
        terminal_status: str | None = None
        terminal_elapsed = 0.0
        first_progress: float | None = None
        event_count = 0
        completed = 0
        total = 0
        while not response_received or terminal_status is None:
            remaining = timeout_seconds - (time.perf_counter() - started)
            if remaining <= 0:
                raise TimeoutError(f"{method} job timed out")
            try:
                line = self._frames.get(timeout=remaining)
            except queue.Empty as error:
                raise TimeoutError(f"{method} job timed out") from error
            if line is None:
                diagnostics = "\n".join(self._stderr_tail)
                raise RuntimeError(
                    "local backend exited before benchmark completion"
                    + (f":\n{diagnostics}" if diagnostics else "")
                )
            decoded = json.loads(line)
            if decoded.get("id") == request_id:
                if not decoded.get("ok"):
                    raise RuntimeError(f"{method} request failed: {decoded.get('error')}")
                response_received = True
            data = decoded.get("data", {})
            if decoded.get("event") != "job.updated" or data.get("id") != job_id:
                continue
            event_count += 1
            elapsed = time.perf_counter() - started
            completed = int(data.get("completed", completed))
            total = int(data.get("total", total))
            if completed > 0 and first_progress is None:
                first_progress = elapsed
            status = data.get("status")
            if status in TERMINAL_JOB_STATUSES:
                terminal_status = str(status)
                terminal_elapsed = elapsed
        if terminal_status != "succeeded":
            diagnostics = "\n".join(self._stderr_tail)
            raise RuntimeError(
                f"{method} job ended as {terminal_status}"
                + (f":\n{diagnostics}" if diagnostics else "")
            )
        return JobMeasurement(
            total_seconds=terminal_elapsed,
            first_progress_seconds=first_progress,
            event_count=event_count,
            completed=completed,
            total=total,
        )

    def close(self) -> None:
        self._sampling_stopped.set()
        if self._process.poll() is None:
            assert self._process.stdin is not None
            self._process.stdin.close()
            try:
                self._process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                self._process.kill()
                self._process.wait()
        self._rss_sampler.join(timeout=1)
        self._reader.join(timeout=1)
        self._stderr_reader.join(timeout=1)
        for pipe in (self._process.stdin, self._process.stdout, self._process.stderr):
            if pipe is not None:
                pipe.close()
        if self._process.returncode:
            diagnostics = "\n".join(self._stderr_tail)
            raise RuntimeError(
                f"local backend exited with code {self._process.returncode}"
                + (f":\n{diagnostics}" if diagnostics else "")
            )

    def __enter__(self) -> "LocalBackendBenchmark":
        return self

    def __exit__(self, exception_type, exception, traceback) -> None:
        try:
            self.close()
        except Exception:
            if exception is None:
                raise


def isolated_environment(root: Path) -> dict[str, str]:
    model_root = root / "models"
    model_root.mkdir(exist_ok=True)
    environment = os.environ.copy()
    environment.update(
        {
            "TAGGER_MODEL_ROOT": str(model_root),
            "XDG_DATA_HOME": str(root / "xdg-data"),
            "XDG_CACHE_HOME": str(root / "xdg-cache"),
            "XDG_CONFIG_HOME": str(root / "xdg-config"),
            "XDG_STATE_HOME": str(root / "xdg-state"),
            "APPDATA": str(root / "appdata"),
            "LOCALAPPDATA": str(root / "localappdata"),
        }
    )
    for name in ("APPDATA", "LOCALAPPDATA"):
        Path(environment[name]).mkdir(exist_ok=True)
    return environment
