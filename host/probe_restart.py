"""Restart real bridge CLI processes and check their counters, optionally on an ESP32."""
from __future__ import annotations

import argparse
from contextlib import ExitStack, contextmanager
import http.client
import json
import os
import queue
import secrets
import socket
import subprocess
import sys
import threading
import time

from .board_capture import Capture, consecutive_criteria
from .bridge import TOKEN_ENV
from .transport import BAUD, ping_frame


@contextmanager
def bridge(port, token):
    # Forward the CLI's exact wire bytes; the parent is the only COM owner so
    # that the capture firmware can return view traces on that same cable.
    command = [sys.executable, '-B', '-m', 'host.bridge', '--no-serial', '--diagnostics',
               '--listen-port', str(port)]
    frames = queue.Queue()
    with subprocess.Popen(command, env=dict(os.environ, **{TOKEN_ENV: token}), stdout=subprocess.PIPE) as child:
        def read_stdout():
            try:
                for line in child.stdout:
                    frames.put(line)
            finally:
                frames.put(None)

        reader = threading.Thread(target=read_stdout, daemon=True)
        reader.start()
        try:
            yield child.pid, frames
        finally:
            if child.poll() is None:
                child.terminate()
            try:
                child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait(timeout=3)
            reader.join(timeout=3)


def event(port, token, session, seq, name, **fields):
    body = json.dumps(dict(v=1, session_id=session, seq=seq, event=name, **fields), separators=(',', ':'))
    connection = http.client.HTTPConnection('127.0.0.1', port, timeout=2)
    try:
        connection.request('POST', '/event', body, {'Content-Type': 'application/json', 'Authorization': f'Bearer {token}'})
        with connection.getresponse() as response:
            if response.status != 204:
                raise RuntimeError(f'bridge returned HTTP {response.status}')
    finally:
        connection.close()


class Trace:
    def __init__(self, capture, frames, pid):
        self.capture, self.frames, self.pid = capture, frames, pid

    def read(self, seconds):
        try:
            line = self.frames.get(timeout=seconds)
        except queue.Empty:
            line = b''
        if line is None:
            raise RuntimeError(f'bridge process {self.pid} exited before returning expected wire frames')
        if line:
            if self.capture is not None:
                self.capture.write(line)
            frame = json.loads(line)
            if frame['t'] == 'ds':
                print(f"BRIDGE pid={self.pid} bi={frame['bi']} dn={frame['dn']} {frame['state']}", flush=True)
        else:
            frame = None
        if self.capture is not None:
            self.capture.read()
        return frame

    def until(self, state, dn, bi=None):
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            f = self.read(.03)
            if f and f['t'] == 'ds' and f['state'] == state and f['dn'] == dn:
                if bi is not None and f['bi'] != bi:
                    raise RuntimeError('bridge instance changed within one process')
                return f['bi']
        raise RuntimeError(f'missing bridge state {state}/{dn}')

    def drain(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.read(.03)


def probe(capture):
    with socket.socket() as reservation:
        reservation.bind(('127.0.0.1', 0))
        port = reservation.getsockname()[1]
    token = secrets.token_hex(24)
    instances = []
    for count in (2, 1):
        session = secrets.token_hex(16)
        with bridge(port, token) as (pid, frames):
            trace = Trace(capture, frames, pid)
            bi = trace.until('idle', 0)
            if bi in instances:
                raise RuntimeError('bridge process restart did not change bi')
            instances.append(bi)
            trace.drain(.25)  # let the board establish the new instance baseline
            for n in range(1, count + 1):
                event(port, token, session, n * 2 - 1, 'turn_start', turn_id=n)
                trace.until('thinking', n - 1, bi)
                trace.drain(.15)
                event(port, token, session, n * 2, 'turn_end', turn_id=n, outcome='completed')
                trace.until('done', n, bi)
                trace.drain(1.85)  # happy lasts 1.52 s; observe its return to idle
    if capture is not None:
        consecutive_criteria(capture.views, [(3, 0, 0, 0, 0), (3, 4, 0, 6, 1), (3, 4, 0, 6, 2),
                                            (3, 0, 0, 0, 0), (3, 4, 0, 6, 1), (3, 4, 0, 0, 1)])
        happy = [v[-1] for v in capture.views if v[4] == 6]
        if happy != [1, 2, 1]:
            raise RuntimeError(f'unexpected happy clips across process restart: {happy}')
        first_happy = next(i for i, v in enumerate(capture.views) if v[4] == 6)
        if any(v[1] != 3 for v in capture.views[first_happy:]):
            raise RuntimeError('board lost fresh state during the bridge restart')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', help='A freshly started bridge-capture board on the home page; omit for host-only')
    args = parser.parse_args()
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
            # Establish successful traffic in both directions before launching
            # the children. A ready board is online but has no DS snapshot yet.
            capture.send(ping_frame())
            capture.wait(.6)
            if not any(view[1] == 1 for view in capture.views):
                raise RuntimeError('no ping-only trace; reset the capture board, then keep it on the home page')
        probe(capture)
    print('PASS: real bridge process restart and fresh counter baseline' + (' on physical COM board' if capture else ' (host only)'), flush=True)


if __name__ == '__main__':
    main()
