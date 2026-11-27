"""Replay fictional ESP32 Agent Desk frames without DSH or profile changes."""

from __future__ import annotations

import argparse
import math
import secrets
import sys
import time

from .model import MAX_UINT32, Snapshot
from .transport import PING_INTERVAL, STATE_INTERVAL, add_output_options, make_sink, ping_frame, state_frame, wait_for_link


def scene(state, label, tool="", sessions=0, *, duration=2, complete=False):
    return (duration, (state, label, tool, sessions), complete)


LIFECYCLE = (
    scene("idle", "空闲"),
    scene("thinking", "思考中", sessions=1),
    scene("compacting", "思考中", sessions=1),
    scene("working", "运行测试", "test", sessions=1),
    scene("waiting", "等待确认", sessions=1),
    scene("waiting", "等待回答", sessions=1),
    scene("working", "修改文件", "write", sessions=1),
    scene("done", "已完成", duration=5, complete=True),
    scene("idle", "空闲"),
    scene("thinking", "思考中", sessions=1),
    scene("error", "执行出错", duration=6),
    scene("idle", "空闲"),
)
LINK = (
    (3, None, False),                 # ping only: online, no initial snapshot
    scene("waiting", "等待确认", sessions=1),
    (17, None, False),                # ping only: DS snapshot expires
    (11, None, None),                 # no ping/state: USB link expires
    (3, None, False),                 # reconnect first with ping only
    scene("idle", "空闲"),              # fresh snapshot after reconnect
)


def replay(sink, steps, speed=1.0, *, monotonic=time.monotonic, wall=time.time, sleep=time.sleep):
    bi = secrets.randbelow(MAX_UINT32) + 1
    dn = ld = 0
    next_ping = next_state = 0.0
    for duration, payload, complete in steps:
        end = monotonic() + duration / speed
        if complete:
            dn += 1
            ld = int(wall())
        snapshot = Snapshot(*payload, dn, bi, ld) if payload is not None else None
        if snapshot is not None:
            next_state = 0.0
        while (now := monotonic()) < end:
            if complete is not None:
                if not sink.ensure():
                    next_ping = next_state = 0.0
                else:
                    ok = True
                    if now >= next_ping:
                        ok = sink.send(ping_frame())
                        next_ping = now + PING_INTERVAL / speed
                    if ok and snapshot is not None and now >= next_state:
                        ok = sink.send(state_frame(snapshot))
                        next_state = now + STATE_INTERVAL / speed
                    if not ok:
                        next_ping = next_state = 0.0
            sleep(min(0.05, max(0, end - monotonic())))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    add_output_options(parser)
    parser.add_argument("--scenario", choices=("lifecycle", "link", "all"), default="all")
    parser.add_argument("--speed", type=float, default=1.0, help="Simulation speed (use 1 for real board timeouts)")
    args = parser.parse_args(argv)
    if not math.isfinite(args.speed) or not 0.001 <= args.speed <= 100:
        parser.error("speed must be within 0.001..100")
    phases = {"lifecycle": LIFECYCLE, "link": LINK, "all": LINK + LIFECYCLE}
    sink = make_sink(args, parser)
    try:
        if args.ble and not wait_for_link(sink):
            print("Could not open the selected BLE device.", file=sys.stderr)
            return 1
        replay(sink, phases[args.scenario], args.speed)
    except (KeyboardInterrupt, BrokenPipeError):
        return 0
    finally:
        sink.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
