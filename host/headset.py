"""Supervise the Windows headset sampler; publish only enums and measurements."""
from __future__ import annotations

import base64
from dataclasses import dataclass
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time


@dataclass(frozen=True)
class Sample:
    at: float
    value: str | int | None


@dataclass(frozen=True)
class HeadsetSnapshot:
    generation: int
    conn: Sample
    battery: Sample | None = None
    audio: Sample | None = None


class HeadsetSource:
    def __init__(self):
        self._lock = threading.Lock()
        self._proc = None
        self._generation = 0
        self._epoch = -1
        self._latest = HeadsetSnapshot(0, Sample(float('-inf'), 'unknown'))

    def snapshot(self):
        with self._lock:
            return self._latest

    def _reset(self):
        with self._lock:
            self._epoch = -1
            self._generation += 1
            self._latest = HeadsetSnapshot(self._generation, Sample(time.monotonic(), 'unknown'))

    def accept(self, line, now):
        try:
            message = json.loads(line)
        except (ValueError, RecursionError):
            return False
        if not isinstance(message, dict) or set(message) != {'kind', 'epoch', 'value'}:
            return False
        kind, epoch, value = message['kind'], message['epoch'], message['value']
        if type(epoch) is not int or epoch < 0:
            return False
        with self._lock:
            latest = self._latest
            if kind == 'conn':
                if value not in ('connected', 'disconnected', 'unknown') or epoch < self._epoch:
                    return False
                if epoch != self._epoch or value != latest.conn.value or now - latest.conn.at > 3:
                    self._generation += 1
                    self._epoch = epoch
                    latest = HeadsetSnapshot(self._generation, Sample(now, value))
                self._latest = HeadsetSnapshot(self._generation, Sample(now, value), latest.battery, latest.audio)
            elif kind in ('battery', 'audio') and epoch == self._epoch and latest.conn.value == 'connected':
                maximum = 100 if kind == 'battery' else 7
                if value is not None and (type(value) is not int or not 0 <= value <= maximum):
                    return False
                new = Sample(now, value)
                self._latest = HeadsetSnapshot(self._generation, latest.conn,
                    new if kind == 'battery' else latest.battery, new if kind == 'audio' else latest.audio)
            else:
                return False
        return True

    def _start(self, scratch=None):
        root = Path(__file__).resolve().parent
        powershell = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'System32/WindowsPowerShell/v1.0/powershell.exe'
        script = (root / 'headset.ps1').read_text(encoding='utf-8')
        command = base64.b64encode(script.encode('utf-16-le')).decode('ascii')
        env = {**os.environ, 'BUDDY_HEADSET_NATIVE': str(root / 'headset_native.cs')}
        env['AGENT_BUDDY_HEADSET_NAME'] = env.get('AGENT_BUDDY_HEADSET_NAME', '').strip()
        if scratch is not None:
            env.update(TEMP=scratch, TMP=scratch)
        return subprocess.Popen([str(powershell), '-NoLogo', '-NoProfile', '-NonInteractive', '-EncodedCommand', command],
                                env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                creationflags=subprocess.CREATE_NO_WINDOW)

    def poll(self, stop, wake):
        if sys.platform != 'win32':
            return
        warned = False
        while not stop.is_set():
            proc = scratch = None
            try:
                # Windows PowerShell's Add-Type compiles C# at startup. A new
                # per-worker directory keeps its output out of the shared Temp
                # directory, which can be inaccessible under a hosted Python.
                try:
                    scratch = tempfile.TemporaryDirectory(prefix='build-headset-',
                        dir=Path(__file__).resolve().parent.parent, ignore_cleanup_errors=True)
                except OSError:
                    pass  # Read-only project copies can use Windows' default Temp.
                with self._lock:
                    if stop.is_set():
                        return
                    proc = self._proc = self._start(scratch.name if scratch else None)
                while not stop.is_set():
                    line = proc.stdout.readline(512)
                    if not line or not line.endswith(b'\n'):
                        break
                    if self.accept(line, time.monotonic()):
                        warned = False
                        wake.set()
            except (OSError, ValueError):
                pass
            finally:
                if proc is not None:
                    try:
                        proc.kill()
                    except OSError:
                        pass
                    proc.stdout.close()
                    proc.wait()
                    with self._lock:
                        self._proc = None
                if scratch is not None:
                    scratch.cleanup()
                self._reset()
                wake.set()
            if not stop.is_set() and not warned:
                # Do not forward the raw PowerShell error (it can include local paths).
                try:
                    print('ESP32 Agent Desk headset: Windows sampler stopped; retrying.', file=sys.stderr)
                except (OSError, ValueError):
                    pass
                warned = True
            stop.wait(5)

    def close(self):
        with self._lock:
            if self._proc is not None:
                try:
                    self._proc.terminate()
                except OSError:
                    pass
