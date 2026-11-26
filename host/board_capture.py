"""Single-cable board acceptance: send fictional frames and assert device traces."""
from __future__ import annotations

import argparse
import re
import secrets
from statistics import median
import time

from .replay import LIFECYCLE, LINK, replay, scene
from .replay_wire import wire_steps
from .transport import BAUD, encode_frame

VIEW = re.compile(rb"V,(\d+),([0-3]),([0-4]),([0-3]),(-1|[0-9]),(\d+)")
RX = re.compile(rb"R,(\d+),(\d+),(\d+),(\d+)")
METRICS = re.compile(rb"M,(\d+),(\d+),(\d+),(\d+),(\d{1,4}),(\d{1,4})")


class Capture:
    def __init__(self, port):
        self.port = port
        self.pending = b""
        self.views = []
        self.rx = []
        self.metrics = []

    def ensure(self):
        return True

    def send(self, frame):
        self.write(encode_frame(frame))
        return True

    def write(self, data):
        if self.port.write(data) != len(data):
            raise OSError("short COM write")

    def read(self):
        data = self.pending + self.port.read(self.port.in_waiting or 1)
        lines = data.split(b"\n")
        self.pending = lines.pop()[-160:]
        for line in lines:
            line = line.rstrip(b"\r")
            view = VIEW.fullmatch(line)
            rx = RX.fullmatch(line)
            metrics = METRICS.fullmatch(line)
            if view:
                record = tuple(map(int, view.groups()))
                self.views.append(record)
                print(f"{time.time():.3f} BOARD V {record}", flush=True)
            elif rx:
                record = tuple(map(int, rx.groups()))
                self.rx.append(record)
                print(f"{time.time():.3f} BOARD R {record}", flush=True)
            elif metrics:
                record = tuple(map(int, metrics.groups()))
                self.metrics.append(record)
                print(f"{time.time():.3f} BOARD M {record}", flush=True)

    def wait(self, duration):
        deadline = time.monotonic() + duration
        while time.monotonic() < deadline:
            self.read()
            time.sleep(0.01)
        self.read()


def consecutive_criteria(views, expected):
    """Require a subsequence, allowing extra frames and unrelated transitions."""
    remaining = iter(views)
    for want in expected:
        if not any(all(a == b or b is None for a, b in zip(v[1:], want)) for v in remaining):
            raise RuntimeError(f"missing board transition {want}")


def boundary(capture):
    start = len(capture.views)
    for label, payload, duration in wire_steps(secrets.randbelow(0x7FFFFFFD) + 1, int(time.time())):
        print(f"{time.time():.3f} SEND {label}", flush=True)
        capture.write(payload)
        capture.wait(duration)
    views = capture.views[start:]
    consecutive_criteria(views, [(1,None,None,0,None), (3,1,1,3,0), (3,1,2,4,0),
                                  (3,4,0,6,1), (3,4,0,0,8), (3,4,0,6,9)])
    happy = [v[-1] for v in views if v[4] == 6]
    if happy != [1, 9] or not any(invalid >= 3 and long >= 1 and drop == 0
                                  for _, invalid, long, drop in capture.rx):
        raise RuntimeError(f"wrong recovery counts or replayed completion: {happy}")


def link_recovery(capture):
    # Establish a known state, then a real link timeout. This keeps the first
    # observed ping-only transition independent of startup/USB-open timing.
    replay(capture, (LIFECYCLE[0], (11, None, None)), sleep=capture.wait)
    start = len(capture.views)
    replay(capture, LINK, sleep=capture.wait)
    consecutive_criteria(capture.views[start:], [(1,None,None,None,None), (3,2,0,5,None),
                                                  (2,None,None,None,None), (0,None,None,None,None),
                                                  (1,None,None,None,None), (3,0,0,None,0)])


def lifecycle(capture):
    start = len(capture.views)
    replay(capture, LIFECYCLE, sleep=capture.wait)
    consecutive_criteria(capture.views[start:], [(3,1,1,3,0), (3,1,3,3,0), (3,1,2,4,0),
                                                  (3,2,0,5,0), (3,1,2,4,0), (3,4,0,6,1),
                                                  (3,1,1,3,1), (3,3,0,7,1)])


def board_metrics(capture):
    for name, status, label, tool, sessions, state, phase, clip in (
        ('idle home', 'idle', '空闲', '', 0, 0, 0, 0),
        ('typing home', 'working', '运行测试', 'test', 1, 1, 2, 4),
    ):
        start = len(capture.views)
        replay(capture, (scene(status, label, tool, sessions, duration=21),), sleep=capture.wait)
        views = capture.views[start:]
        view = next((v for v in views if v[1:5] == (3, state, phase, clip)), None)
        if view is None or any(v[1] != 3 or v[4] == -1 for v in views[views.index(view):]):
            raise RuntimeError(f'{name}: keep the board awake on the home page throughout')
        # Exclude the first 5s window if it overlaps the previous phase.
        samples = [m for m in capture.metrics if m[0] >= view[0] + 5_250_000]
        if len(samples) < 2 or any(not (0 < m[3] <= m[1] and m[2] <= m[1] and
                                        m[4] <= 1000 and m[5] <= 1000) for m in samples):
            raise RuntimeError(f'{name}: missing or invalid metrics; check the diagnostic build')
        print(f'{name}: n={len(samples)} internal_min_sample={min(m[1] for m in samples)} B '
              f'boot_low_water={samples[-1][2]} B DMA_min_largest={min(m[3] for m in samples)} B '
              f'CPU0/1_median={median(m[4] for m in samples)/10:g}%/{median(m[5] for m in samples)/10:g}%', flush=True)
    if any(b[0] <= a[0] for a, b in zip(capture.metrics, capture.metrics[1:])):
        raise RuntimeError('board metrics timestamps stopped advancing')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    scenarios = {"wire": boundary, "link": link_recovery, "lifecycle": lifecycle, "metrics": board_metrics}
    parser.add_argument("--scenario", choices=scenarios, required=True)
    options = parser.parse_args()
    import serial
    ser = serial.Serial(baudrate=BAUD, timeout=0, write_timeout=2)
    ser.port = options.port
    ser.dtr = ser.rts = False
    ser.open()
    with ser:
        capture = Capture(ser)
        scenarios[options.scenario](capture)
    print(f"PASS: physical COM board capture ({options.scenario})", flush=True)


if __name__ == "__main__":
    main()
