"""Shared JSONL encoding and publisher, with a reconnecting USB sink."""

from __future__ import annotations

import argparse
import datetime as dt
import json
import re
import sys
import time

from .model import Snapshot

PING_INTERVAL = 2.0
PC_INTERVAL = 2.0
GIT_INTERVAL = 2.0
FIRMWARE_INTERVAL = 2.0
RELEASE_INTERVAL = 2.0
AIR_INTERVAL = 60.0
STATE_INTERVAL = 5.0
RECONNECT_INTERVAL = 2.0
MAX_FRAME = 2048
BAUD = 115200


def clock_fields():
    local = dt.datetime.now().astimezone()
    offset = local.utcoffset()
    return {"now": int(local.timestamp()), "tz": int(offset.total_seconds()) if offset else 0}


def ping_frame():
    return {"t": "ping", **clock_fields()}


def pc_frame(fields):
    frame = {"t": "pc"}
    for key, minimum, maximum in (("cpu", 0, 100), ("ram", 0, 100), ("gpu_temp", -40, 150), ("temp", -40, 150)):
        if key in fields:
            value = fields[key]
            if value is None or (type(value) is int and minimum <= value <= maximum):
                frame[key] = value
    return frame


def state_frame(snapshot: Snapshot):
    frame = {
        "t": "ds", "state": snapshot.state, "label": snapshot.label, "tool": snapshot.tool,
        "sessions": snapshot.sessions, "dn": snapshot.dn, "bi": snapshot.bi, "ld": snapshot.ld,
        **clock_fields(),
    }
    if snapshot.tokens is not None:
        frame["tok"] = snapshot.tokens
    if snapshot.minor is not None and snapshot.currency is not None:
        frame.update(bm=snapshot.minor, bc=snapshot.currency)
    if snapshot.token_history:
        frame['th'] = snapshot.token_history
    if snapshot.balance_history:
        frame['bh'] = snapshot.balance_history
    return frame


def encode_frame(frame):
    payload = json.dumps(frame, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode("utf-8")
    if len(payload) > MAX_FRAME:
        raise ValueError("JSONL frame too long")
    return payload + b"\n"


class SerialLink:
    """Retries the selected port, never sweeps or opens any other device."""

    write_timeout = 1.0

    def __init__(self, port, serial_factory, monotonic=time.monotonic):
        self.port = port
        self._factory = serial_factory
        self._clock = monotonic
        self._serial = None
        self._retry_at = 0.0

    def ensure(self):
        if self._serial is not None:
            return True
        if self._clock() < self._retry_at:
            return False
        handle = None
        try:
            handle = self._factory(baudrate=BAUD, timeout=0, write_timeout=self.write_timeout)
            handle.port = self.port
            handle.dtr = False
            handle.rts = False
            handle.open()
        except (OSError, ValueError):
            if handle is not None:
                self._close_handle(handle)
            self._retry_at = self._clock() + RECONNECT_INTERVAL
            return False
        self._serial = handle
        return True

    def send(self, data):
        handle = self._serial
        if handle is None:
            return False
        try:
            if handle.write(data) == len(data):
                return True
        except (OSError, ValueError):
            pass
        self.close()
        self._retry_at = self._clock() + RECONNECT_INTERVAL
        return False

    @staticmethod
    def _close_handle(handle):
        try:
            handle.close()
        except (OSError, ValueError):
            pass

    def close(self):
        handle, self._serial = self._serial, None
        if handle is not None:
            self._close_handle(handle)


class FrameSink:
    def __init__(self, link=None, diagnostics=False):
        self.link = link
        self.diagnostics = diagnostics

    def ensure(self):
        return self.link is None or self.link.ensure()

    @property
    def air_ttl_reserve(self):
        return getattr(self.link, 'write_timeout', 0)

    def send(self, frame):
        data = encode_frame(frame)
        if self.link is not None and not self.link.send(data):
            return False
        if self.diagnostics:
            # Exactly the board wire frame; no metadata, requests, or exception text.
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
        return True

    def close(self):
        if self.link is not None:
            self.link.close()


class Publisher:
    def __init__(self, sink, pc_sample=None, headset_sample=None, git_sample=None, firmware_sample=None,
                 release_sample=None, air_sample=None):
        self._sink = sink
        self._pc_sample = pc_sample
        self._headset_sample = headset_sample
        self._git_sample = git_sample
        self._firmware_sample = firmware_sample
        self._release_sample = release_sample
        self._air_sample = air_sample
        self._air_ttl_reserve = getattr(sink, 'air_ttl_reserve', 0)
        self._headset_key = None
        self._headset_conn_at = None
        self._headset_readings = {}
        self._last = None
        self._ping_due = 0.0
        self._state_due = 0.0
        self._pc_due = 0.0
        self._git_due = 0.0
        self._firmware_due = 0.0
        self._release_due = 0.0
        self._last_release = None
        self._air_due = 0.0
        self._last_air = None

    def tick(self, now, snapshot, take_approval_cue=None):
        if not self._sink.ensure():
            self._reset()
            if take_approval_cue is not None:
                take_approval_cue(live=False)
            return
        # The first tick on a connection is a handshake, not a cue replay.
        live = self._ping_due != 0.0
        if now >= self._ping_due:
            if not self._sink.send(ping_frame()):
                self._reset()
                return
            self._ping_due = now + PING_INTERVAL
        if snapshot is None:
            self._last = None
            self._state_due = 0.0
        elif snapshot != self._last or now >= self._state_due:
            if not self._sink.send(state_frame(snapshot)):
                self._reset()
                return
            self._last = snapshot
            self._state_due = now + STATE_INTERVAL
        # Check the live waits after state writes, which may block on BLE.
        # Do not queue this one-shot or retry it after an ambiguous write.
        if take_approval_cue is not None and take_approval_cue(live=live):
            if not self._sink.send({'t': 'ds.approval'}):
                self._reset()
                return
        if self._pc_sample is not None and now >= self._pc_due:
            if not self._sink.send(pc_frame(self._pc_sample())):
                self._reset()
                return
            self._pc_due = now + PC_INTERVAL
        if self._headset_sample is not None and not self._publish_headset(now, self._headset_sample()):
            self._reset()
            return
        if self._git_sample is not None and now >= self._git_due:
            if not self._sink.send(self._git_sample()):
                self._reset()
                return
            self._git_due = now + GIT_INTERVAL
        if self._firmware_sample is not None and now >= self._firmware_due:
            if not self._sink.send(self._firmware_sample()):
                self._reset()
                return
            self._firmware_due = now + FIRMWARE_INTERVAL
        if self._release_sample is not None:
            release = self._release_sample()
            if release != self._last_release or now >= self._release_due:
                if not self._sink.send(release):
                    self._reset()
                    return
                self._last_release = release
                self._release_due = now + RELEASE_INTERVAL
        if self._air_sample is not None:
            # Sample just before send: earlier BLE writes can block. A changing
            # TTL alone does not warrant a write on each publisher tick.
            air = self._air_sample(self._air_ttl_reserve)
            aq = air['aq']
            key = (aq['selected'], aq['today'], aq['tomorrow'])
            if key != self._last_air or now >= self._air_due:
                if not self._sink.send(air):
                    self._reset()
                    return
                self._last_air = key
                self._air_due = now + AIR_INTERVAL

    def _publish_headset(self, now, headset):
        state = headset.conn.value if now - headset.conn.at <= 3 else 'unknown'
        key = (headset.generation, state)
        conn_frame = {'t': 'headset.conn', 'state': state}
        if key != self._headset_key:
            if state == 'connected' and not self._sink.send({'t': 'headset.conn', 'state': 'unknown'}):
                return False
            if not self._sink.send(conn_frame):
                return False
            self._headset_key = key
            self._headset_conn_at = headset.conn.at
        elif state != 'unknown' and headset.conn.at != self._headset_conn_at:
            if not self._sink.send(conn_frame):
                return False
            self._headset_conn_at = headset.conn.at
        if state == 'connected':
            for kind, field, sample, max_age in (
                ('battery', 'pct', headset.battery, 1.5), ('audio', 'level', headset.audio, 0.3),
            ):
                if sample is None or sample is self._headset_readings.get(kind) or now - sample.at > max_age:
                    continue
                if not self._sink.send({'t': f'headset.{kind}', field: sample.value}):
                    return False
                self._headset_readings[kind] = sample
        return True

    def _reset(self):
        self._headset_key = None
        self._headset_conn_at = None
        self._last = None
        self._ping_due = 0.0
        self._state_due = 0.0
        self._pc_due = 0.0
        self._git_due = 0.0
        self._firmware_due = 0.0
        self._release_due = 0.0
        self._last_release = None
        self._air_due = 0.0
        self._last_air = None


def wait_for_link(sink, timeout=25):
    deadline = time.monotonic() + timeout
    while not sink.ensure():
        if time.monotonic() >= deadline:
            return False
        time.sleep(0.1)
    return True


def ble_address(value):
    if re.fullmatch(r"[0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5}", value) is None:
        raise argparse.ArgumentTypeError("expected a Bluetooth address like AA:BB:CC:DD:EE:FF")
    return value.upper()


def add_output_options(parser):
    outputs = parser.add_mutually_exclusive_group(required=True)
    outputs.add_argument("--port", help="Serial port, for example COM7")
    outputs.add_argument("--ble", type=ble_address, metavar="ADDRESS", help="Windows BLE address of the paired board")
    outputs.add_argument("--no-serial", action="store_true", help="Discard output or print it with --diagnostics")
    parser.add_argument("--diagnostics", action="store_true", help="Emit only sanitized wire JSONL to stdout")


def make_sink(args, parser):
    if args.no_serial:
        return FrameSink(diagnostics=args.diagnostics)
    if args.ble:
        if sys.platform != "win32":
            parser.error("BLE output is currently supported on Windows only")
        from .ble_transport import make_windows_link
        try:
            return FrameSink(make_windows_link(args.ble), args.diagnostics)
        except ImportError:
            parser.error("BLE output requires Bleak: python -m pip install -r host/requirements-ble.txt")
    try:
        import serial
    except ImportError:
        parser.error("serial output requires pyserial: python -m pip install -r host/requirements.txt")
    if not hasattr(serial, "Serial"):
        parser.error("the installed serial module is not pyserial")
    return FrameSink(SerialLink(args.port, serial.Serial), args.diagnostics)
