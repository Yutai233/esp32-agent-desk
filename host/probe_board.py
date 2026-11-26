"""Probe the installed DSH turn loop and Python bridge, optionally with real USB."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import secrets
import subprocess
import threading
import time
from contextlib import ExitStack

from .board_capture import Capture, consecutive_criteria
from .bridge import RelayServer, TOKEN_ENV
from .model import Aggregator
from .transport import BAUD, Publisher


class Sink:
    def __init__(self, capture):
        self.capture = capture
        self.states = []
        self.metrics_seen = False

    def ensure(self):
        return True

    def send(self, frame):
        if self.capture is not None:
            self.capture.send(frame)
        if frame['t'] == 'ds':
            self.states.append((frame['state'], frame['dn']))
            self.metrics_seen |= (frame.get('tok'), frame.get('bm'), frame.get('bc'), frame.get('th')) == (
                138, 1203, 1, (0, 0, 0, 0, 0, 0, 138),
            )
            print(f"{time.time():.3f} BRIDGE {frame['state']} dn={frame['dn']}", flush=True)
        return True

    def wait(self, seconds):
        if self.capture is None:
            time.sleep(seconds)
        else:
            self.capture.wait(seconds)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', help='Requires a freshly started bridge-capture firmware on the home page')
    args = parser.parse_args()
    if not os.environ.get('DSH_NODE_EXECUTABLE') or not os.environ.get('DSH_INSTALL_DIR'):
        parser.error('Set DSH_NODE_EXECUTABLE and DSH_INSTALL_DIR as documented in the Host guide.')
    env = dict(os.environ, ELECTRON_RUN_AS_NODE='1')
    token = secrets.token_hex(24)
    env[TOKEN_ENV] = token
    with ExitStack() as stack:
        capture = None
        if args.port:
            import serial
            ser = serial.Serial(baudrate=BAUD, timeout=0, write_timeout=2)
            ser.port = args.port
            ser.dtr = ser.rts = False
            ser.open()
            stack.enter_context(ser)
            capture = Capture(ser)
        aggregate = Aggregator(require_relay=True)
        wake = threading.Event()
        server = stack.enter_context(RelayServer(0, aggregate, wake, f'Bearer {token}'.encode('ascii')))
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        stack.callback(thread.join)
        stack.callback(server.shutdown)
        sink = Sink(capture)
        publisher = Publisher(sink)
        publisher.tick(time.monotonic(), aggregate.snapshot())
        sink.wait(.5)
        script = Path(__file__).resolve().with_name('probe_native_turn.mjs')
        command = [env['DSH_NODE_EXECUTABLE'], str(script), str(server.server_port)]
        # Capture only the child process stdout/stderr; the fixture emits event
        # names, never messages or credentials. On Windows GUI-subsystem Node
        # hosts can otherwise have no inherited console attached.
        with subprocess.Popen(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              encoding='utf-8', errors='replace') as proc:
            try:
                deadline = time.monotonic() + 14
                while time.monotonic() < deadline:
                    publisher.tick(time.monotonic(), aggregate.snapshot())
                    sink.wait(.03)
                    if proc.poll() is not None:
                        if proc.returncode or (('done', 1) in sink.states and (
                            capture is None or any(v[4] == 6 for v in capture.views)
                        )):
                            break
                else:
                    raise RuntimeError('native DSH probe timed out')
            finally:
                if proc.poll() is None:
                    proc.terminate()
                output, _ = proc.communicate(timeout=3)
                print(output.rstrip(), flush=True)
            if proc.returncode:
                raise RuntimeError(f'native DSH probe exited {proc.returncode}')
        states = iter(sink.states)
        for needed in [('thinking', 0), ('working', 0), ('thinking', 0), ('done', 1)]:
            if not any(state == needed for state in states):
                raise RuntimeError(f'missing bridge transition {needed}')
        if not sink.metrics_seen:
            raise RuntimeError('missing fixture token and balance fields in the same ds frame')
        print('PASS: metric fixtures passed through Cordis injection, relay HTTP and ds encoding', flush=True)
        if capture is not None:
            consecutive_criteria(capture.views, [(3, 1, 1, 3, 0), (3, 1, 2, 4, 0), (3, 4, 0, 6, 1)])
        print('PASS: installed DSH -> relay -> Python bridge' + (' -> COM -> board' if capture else ''), flush=True)


if __name__ == '__main__':
    main()
