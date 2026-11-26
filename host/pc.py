"""Windows usage and NVIDIA GPU sampling, plus legacy opt-in LHM support."""

from __future__ import annotations

import ctypes
import http.client
import json
import os
import re
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

from .transport import PC_INTERVAL

LHM_SENSOR_ENV = "AGENT_BUDDY_LHM_SENSOR_ID"
LHM_PORT = 8085
LHM_MAX_BODY = 1024 * 1024
TEMP_MAX_AGE = 2 * PC_INTERVAL


class MemoryStatus(ctypes.Structure):
    _fields_ = [("length", wintypes.DWORD), ("load", wintypes.DWORD)] + [
        (name, ctypes.c_uint64) for name in (
            "total_phys", "avail_phys", "total_page_file", "avail_page_file",
            "total_virtual", "avail_virtual", "avail_extended_virtual",
        )
    ]


def cpu_percent(previous, current):
    if previous is None or current is None:
        return None
    idle, kernel, user = (after - before for before, after in zip(previous, current))
    total = kernel + user
    if idle < 0 or kernel < 0 or user < 0 or idle > kernel or total == 0:
        return None
    return round(100 * (total - idle) / total)


class WindowsSampler:
    def __init__(self):
        self._previous = None
        self._kernel = ctypes.WinDLL("kernel32") if sys.platform == "win32" else None
        if self._kernel is not None:
            self._kernel.GetSystemTimes.argtypes = [ctypes.POINTER(wintypes.FILETIME)] * 3
            self._kernel.GetSystemTimes.restype = wintypes.BOOL
            self._kernel.GlobalMemoryStatusEx.argtypes = [ctypes.POINTER(MemoryStatus)]
            self._kernel.GlobalMemoryStatusEx.restype = wintypes.BOOL

    def _times(self):
        ticks = (wintypes.FILETIME(), wintypes.FILETIME(), wintypes.FILETIME())
        if self._kernel is not None and self._kernel.GetSystemTimes(*(ctypes.byref(tick) for tick in ticks)):
            return tuple((tick.dwHighDateTime << 32) | tick.dwLowDateTime for tick in ticks)
        return None

    def _ram(self):
        status = MemoryStatus(length=ctypes.sizeof(MemoryStatus))
        if self._kernel is not None and self._kernel.GlobalMemoryStatusEx(ctypes.byref(status)):
            if 0 <= status.load <= 100:
                return status.load
        return None

    def sample(self):
        current = self._times()
        cpu = cpu_percent(self._previous, current)
        self._previous = current
        return {"cpu": cpu, "ram": self._ram()}


def sensor_temperature(tree, sensor_id):
    pending = [tree]
    match = None
    while pending:
        node = pending.pop()
        if not isinstance(node, dict):
            continue
        if node.get("SensorId") == sensor_id:
            if match is not None or node.get("Type") != "Temperature":
                return None
            match = node
        children = node.get("Children")
        if isinstance(children, list):
            pending.extend(children)
    if match is None:
        return None
    if "RawValue" in match:
        value = match["RawValue"]
    else:
        value = match.get("Value")
        if not isinstance(value, str):
            return None
        formatted = re.fullmatch(r"\s*([+-]?[0-9]+(?:[.,][0-9]+)?)\s*°C\s*", value)
        if formatted is None:
            return None
        value = float(formatted[1].replace(",", "."))
    if type(value) in (int, float) and -40 <= value <= 150:
        return round(value)
    return None


def read_temperature(sensor_id):
    connection = http.client.HTTPConnection("127.0.0.1", LHM_PORT, timeout=0.75)
    try:
        connection.request("GET", "/data.json")
        with connection.getresponse() as response:
            if response.status != 200:
                return None
            body = response.read(LHM_MAX_BODY + 1)
        if len(body) <= LHM_MAX_BODY:
            return sensor_temperature(json.loads(body), sensor_id)
    except (OSError, http.client.HTTPException, ValueError, RecursionError):
        pass
    finally:
        connection.close()
    return None


def find_nvidia_smi():
    if sys.platform != "win32":
        return None
    # Search driver install locations, never the current directory or PATH.
    for variable, relative in (
        ("SystemRoot", "System32/nvidia-smi.exe"),
        ("ProgramW6432", "NVIDIA Corporation/NVSMI/nvidia-smi.exe"),
        ("ProgramFiles", "NVIDIA Corporation/NVSMI/nvidia-smi.exe"),
    ):
        root = Path(os.environ.get(variable, ""))
        executable = root / relative
        if root.is_absolute() and executable.is_file():
            return executable
    return None


def read_gpu_temperature(executable):
    try:
        result = subprocess.run(
            [str(executable), "-i", "0", "--query-gpu=temperature.gpu", "--format=csv,noheader,nounits"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            timeout=1.0, check=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    except (OSError, subprocess.SubprocessError):
        return None
    raw = result.stdout.strip()
    if re.fullmatch(rb"-?[0-9]{1,3}", raw):
        value = int(raw)
        if -40 <= value <= 150:
            return value
    return None


class TemperatureSource:
    def __init__(self, read):
        self._read = read
        self._latest = (float("-inf"), None)

    def poll(self, stop):
        while not stop.is_set():
            start = time.monotonic()
            value = self._read()
            end = time.monotonic()
            self._latest = (end, value)
            stop.wait(max(0.0, PC_INTERVAL - (end - start)))

    def sample(self):
        updated, value = self._latest
        return value if time.monotonic() - updated < TEMP_MAX_AGE else None
