"""Run the optional, fictional COM boundary/restart checks for a flashed M2 board."""

from __future__ import annotations

import argparse
import secrets
import sys
import time

from .model import Snapshot
from .transport import MAX_FRAME, add_output_options, encode_frame, make_sink, ping_frame, state_frame


def wire_steps(origin, ended_at):
    def ds(state, label, counter=0, instance=origin):
        return encode_frame(state_frame(Snapshot(state, label, "", 0, counter, instance,
                                                ended_at if counter else 0)))

    initial = ds("thinking", "思考中")
    # The split occurs inside a UTF-8 code point, not on a JSON delimiter.
    cut = initial.index("思".encode("utf-8")) + 1
    yield "CRLF ping; online but not synchronized", encode_frame(ping_frame())[:-1] + b"\r\n", 1.5
    yield "partial ds; still not synchronized", initial[:cut], 0.5
    yield "rest of ds plus duplicate in one write; thinking", initial[cut:] + initial, 2
    yield "bad JSON, unknown type/state and oversized line; then valid working", (
        b'{"t":\n{"t":"unknown"}\n{"t":"ds","state":"unknown"}\n' + b"X" * (MAX_FRAME + 1) + b"\n"
        + ds("working", "运行测试")
    ), 2
    yield "new end; happy once", ds("done", "已完成", 1), 2
    yield "same bi/dn; no happy replay", ds("done", "已完成", 1), 2
    # USB remains open; the fresh board still sees a new bridge instance.
    yield "new bi with pre-existing dn; baseline only", ds("done", "已完成", 8, origin + 1), 2
    yield "counter rollback under same bi; no happy replay", ds("done", "已完成", 3, origin + 1), 2
    yield "first new end after restart; happy once", ds("done", "已完成", 9, origin + 1), 2


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    add_output_options(parser)
    args = parser.parse_args(argv)
    sink = make_sink(args, parser)
    try:
        deadline = time.monotonic() + 8
        while not sink.ensure():
            if time.monotonic() >= deadline:
                print("Could not open the selected serial port.", file=sys.stderr)
                return 1
            time.sleep(0.1)
        origin = secrets.randbelow(0x7FFFFFFD) + 1
        for label, data, hold_seconds in wire_steps(origin, int(time.time())):
            # Intentionally sends fragmented and invalid bytes, unlike normal FrameSink.send().
            if sink.link is not None and not sink.link.send(data):
                print("Serial write failed; restart the wire check from the beginning.", file=sys.stderr)
                return 1
            if args.diagnostics:
                print(f"{time.time():.3f} bytes={len(data)} {label}", flush=True)
            if sink.link is not None:
                time.sleep(hold_seconds)
        return 0
    except (KeyboardInterrupt, BrokenPipeError):
        return 0
    finally:
        sink.close()


if __name__ == "__main__":
    raise SystemExit(main())
