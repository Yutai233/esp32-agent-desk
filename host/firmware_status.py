"""The host-only manifest and bounded snapshot source for the firmware publisher."""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import tempfile
import time

PROJECT_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BUILD_DIR = PROJECT_ROOT / 'build-agent-desk'  # ESP-IDF workspace build path
MANIFEST_NAME = 'firmware-record.json'
DEFAULT_MANIFEST = DEFAULT_BUILD_DIR / MANIFEST_NAME

MAX_MANIFEST = 16 * 1024
MAX_BOARD_RECORDS = 256
MAX_WIRE_FLASHES = 4
POLL_INTERVAL = 1.0
_BUILD_ID = re.compile(r'[0-9a-f]{64}')
_MAC = re.compile(r'[0-9a-f]{12}')


def valid_mac(mac):
    return isinstance(mac, str) and _MAC.fullmatch(mac) is not None and mac not in ('0' * 12, 'f' * 12)


def _unique_object(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError('duplicate JSON key')
    return result


def read_json(path, limit):
    with path.open('rb') as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError('JSON file is too large')
    value = json.loads(data, object_pairs_hook=_unique_object)
    if not isinstance(value, dict):
        raise ValueError('expected a JSON object')
    return value


def read_manifest(path):
    try:
        data = read_json(path, MAX_MANIFEST)
    except (OSError, ValueError, RecursionError):
        return None, {}
    build_id = data.get('id')
    if not isinstance(build_id, str) or _BUILD_ID.fullmatch(build_id) is None:
        build_id = None
    flashes = data.get('flashes')
    if not isinstance(flashes, dict):
        return build_id, {}
    return build_id, {mac: epoch for mac, epoch in flashes.items()
                      if valid_mac(mac) and type(epoch) is int and 0 <= epoch < 253402300800}


def newest(flashes):
    return sorted(flashes.items(), key=lambda item: (-item[1], item[0]))


def _atomic_write(path, data):
    # Put the temporary file on the same volume, and close it before replacing
    # (required on Windows). Readers only ever open the old or the new file.
    with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent,
                                     prefix=f'.{path.name}.', delete=False) as stream:
        temp = Path(stream.name)
        try:
            json.dump(data, stream, separators=(',', ':'))
            stream.write('\n')
            stream.flush()
            os.fsync(stream.fileno())
        except BaseException:
            stream.close()
            temp.unlink(missing_ok=True)
            raise
    try:
        # A brief open reader can deny deletion/sharing on Windows.
        for attempt in range(10):
            try:
                os.replace(temp, path)
                break
            except PermissionError as exc:
                if attempt == 9 or getattr(exc, 'winerror', None) not in (5, 32):
                    raise
                time.sleep(0.01)
    finally:
        temp.unlink(missing_ok=True)


def update_manifest(path, *, build_id=None, flash=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    # Serialize read/modify/replace among writers, not readers. Leave the lock
    # file in place: deleting its inode could split concurrent writers' locks.
    with path.with_name(f'.{path.name}.lock').open('a+b') as lock:
        lock.seek(0)
        if os.name == 'nt':
            import msvcrt
            msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)
        else:
            import fcntl
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
        previous_id, flashes = read_manifest(path)
        if flash is not None:
            mac, epoch = flash
            flashes[mac] = max(epoch, flashes.get(mac, 0))
        _atomic_write(path, {'id': previous_id if build_id is None else build_id,
                             'flashes': dict(newest(flashes)[:MAX_BOARD_RECORDS])})


def firmware_frame(build_id=None, flashes=None):
    entries = []
    for mac, epoch in newest(flashes or {}):
        try:
            wall = time.strftime('%m-%d %H:%M', time.localtime(epoch))
        except (OverflowError, OSError, ValueError):
            continue
        entries.append([mac, wall])
        if len(entries) == MAX_WIRE_FLASHES:
            break
    return {'t': 'fw.build', 'id': build_id, 'flashes': entries}


class FirmwareSource:
    def __init__(self, manifest=DEFAULT_MANIFEST):
        self._manifest = Path(manifest).absolute()
        self._latest = firmware_frame()

    def poll(self, stop):
        while not stop.is_set():
            self._latest = firmware_frame(*read_manifest(self._manifest))
            stop.wait(POLL_INTERVAL)

    def sample(self):
        # No disk access (or worker wait) on the transport scheduler.
        return self._latest
