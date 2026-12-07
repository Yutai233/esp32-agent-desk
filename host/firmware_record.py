"""Build or flash ESP32 Agent Desk and record successful operations for the bridge."""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import struct
import subprocess
import sys
import time
from functools import reduce
from operator import xor

from .firmware_status import DEFAULT_BUILD_DIR, MANIFEST_NAME, PROJECT_ROOT, read_json, update_manifest, valid_mac

PROJECT_NAME = 'ESP32_Agent_Desk'
TARGET = 'esp32s3'
APP_FILE = f'{PROJECT_NAME}.bin'
MAX_IMAGE = 16 * 1024 * 1024


def app_build_id(path):
    """Validate the ESP32-S3 app image and read its esp_app_desc_t ELF digest."""
    with path.open('rb') as stream:
        image = stream.read(MAX_IMAGE + 1)
    if not 24 <= len(image) <= MAX_IMAGE or image[0] != 0xe9 or not 1 <= image[1] <= 16:
        raise ValueError('invalid ESP image header')
    if struct.unpack_from('<H', image, 12)[0] != 9 or image[23] not in (0, 1):
        raise ValueError('invalid ESP32-S3 image header')

    # esp_image_header_t (24), esp_image_segment_header_t (8), esp_app_desc_t (256).
    # The first segment must be DROM; don't search for the descriptor magic anywhere else.
    offset = 24
    checksum = 0xef
    view = memoryview(image)
    for index in range(image[1]):
        if offset + 8 > len(image):
            raise ValueError('truncated ESP image segment header')
        address, size = struct.unpack_from('<II', image, offset)
        start = offset + 8
        offset = start + size
        if size % 4 or offset > len(image):
            raise ValueError('invalid ESP image segment size')
        if index == 0:
            if size < 256 or not (0x3c000000 <= address < address + size <= 0x3e000000):
                raise ValueError('missing ESP32-S3 app description segment')
            if struct.unpack_from('<I', image, start)[0] != 0xabcd5432:
                raise ValueError('invalid ESP-IDF app description magic')
            if image[start + 48:start + 80].partition(b'\0')[0] != PROJECT_NAME.encode('ascii'):
                raise ValueError(f'app image is not {PROJECT_NAME}')
            elf_digest = image[start + 144:start + 176]
            if not any(elf_digest):
                raise ValueError('app image has no ELF digest')
        checksum = reduce(xor, view[start:offset], checksum)

    checksum_at = offset | 15  # esptool pads to the final byte of a 16-byte block.
    end = checksum_at + 1
    if len(image) < end or image[checksum_at] != checksum:
        raise ValueError('invalid ESP image checksum')
    if image[23]:
        if image[end:end + 32] != hashlib.sha256(view[:end]).digest():
            raise ValueError('invalid ESP image validation digest')
        end += 32
    if len(image) != end:
        raise ValueError('unexpected trailing data (only plain ESP-IDF app images are supported)')
    return elf_digest.hex()


def validate_project_image(build_dir, project_root):
    desc = read_json(build_dir / 'project_description.json', 4 * 1024 * 1024)
    if any(desc.get(key) != value for key, value in (
        ('project_name', PROJECT_NAME), ('target', TARGET), ('app_bin', APP_FILE),
    )):
        raise ValueError(f'build directory is not for {PROJECT_NAME} ({TARGET})')
    for field, expected in (('project_path', project_root), ('build_dir', build_dir)):
        declared = desc.get(field)
        # Copied or relocated build outputs can still contain absolute paths to
        # another checkout. Do not use them as the current project's artifacts.
        if not isinstance(declared, str) or not Path(declared).is_absolute() or Path(declared).resolve() != expected:
            raise ValueError(f'build metadata {field} does not match this project; rebuild with the correct build directory')
    app = build_dir / APP_FILE
    if app.resolve().parent != build_dir:
        raise ValueError('app image must be inside the build directory')
    return app_build_id(app)


def _idf_script():
    idf = os.environ.get('IDF_PATH')
    script = Path(idf) / 'tools' / 'idf.py' if idf else shutil.which('idf.py')
    if script is None or not Path(script).is_file():
        raise ValueError('idf.py not found; use an activated ESP-IDF terminal')
    return Path(script).resolve()


def run_build(build_dir, manifest, project_root):
    result = subprocess.run([sys.executable, str(_idf_script()), '-B', str(build_dir), 'build'], cwd=project_root)
    if result.returncode:
        return result.returncode
    build_id = validate_project_image(build_dir, project_root)
    update_manifest(manifest, build_id=build_id)
    print(f'Recorded successful build: {build_id}')
    return 0


_FLASH_MODE = {'keep', 'qio', 'qout', 'dio', 'dout'}
_FLASH_SIZE = {'keep', 'detect', '1MB', '2MB', '4MB', '8MB', '16MB', '32MB', '64MB', '128MB'}
_FLASH_FREQ = {'keep', '80m', '64m', '60m', '48m', '40m', '32m', '30m', '26m', '24m', '20m', '16m', '15m', '12m'}
_BEFORE = {'default_reset', 'usb_reset', 'no_reset', 'no_reset_no_sync'}
_AFTER = {'hard_reset', 'soft_reset', 'no_reset', 'no_reset_stub', 'watchdog_reset'}


def _choice(options, name, allowed):
    value = options.get(name)
    if not isinstance(value, str) or value not in allowed:
        raise ValueError(f'invalid {name} in flash metadata')
    return value


def _offset(value):
    if not isinstance(value, str) or re.fullmatch(r'0x[0-9a-fA-F]{1,8}', value) is None:
        raise ValueError('invalid offset in flash metadata')
    return int(value, 16)


def _safe_image_path(directory, value):
    if not isinstance(value, str) or re.fullmatch(r'[A-Za-z0-9_./-]+\.bin', value) is None:
        raise ValueError('invalid image path in flash metadata')
    relative = PurePosixPath(value)
    if relative.is_absolute() or '..' in relative.parts:
        raise ValueError('flash image path escapes the build directory')
    path = (directory / Path(relative)).resolve(strict=True)
    if not path.is_relative_to(directory) or not path.is_file():
        raise ValueError('flash image must be a regular file in the build directory')
    return f'./{relative.as_posix()}'  # Never an esptool option or @response file.


def flash_command(build_dir, port, baud, app_only):
    """Translate the typed ESP-IDF flasher metadata, not raw metadata argv."""
    data = read_json(build_dir / 'flasher_args.json', 64 * 1024)
    extra, settings, app, files = (data.get(key) for key in ('extra_esptool_args', 'flash_settings', 'app', 'flash_files'))
    if not all(isinstance(value, dict) for value in (extra, settings, app, files)):
        raise ValueError('incomplete ESP-IDF flash metadata')
    if extra.get('chip') != TARGET or type(extra.get('stub')) is not bool:
        raise ValueError('flasher target or stub setting does not match ESP32-S3')
    if app.get('file') != APP_FILE or app.get('encrypted') != 'false':
        raise ValueError('flash metadata does not select the plain Agent Desk app')
    if any(isinstance(value, dict) and value.get('encrypted') == 'true' for value in data.values()):
        raise ValueError('encrypted flash is not supported by this wrapper')
    app_offset = _offset(app.get('offset'))
    images = {_offset(address): name for address, name in files.items()}
    if len(images) != len(files) or images.get(app_offset) != APP_FILE or list(images.values()).count(APP_FILE) != 1:
        raise ValueError('flash image list does not match the app image')
    if app_only:
        images = {app_offset: APP_FILE}

    argv = [sys.executable, '-I', '-u', '-m', 'esptool', '--chip', TARGET, '--port', port,
            '--before', _choice(extra, 'before', _BEFORE), '--after', _choice(extra, 'after', _AFTER)]
    if baud is not None:
        argv.extend(('--baud', str(baud)))
    if not extra['stub']:
        argv.append('--no-stub')
    argv.append('write_flash')
    for name, allowed in (('flash_mode', _FLASH_MODE), ('flash_size', _FLASH_SIZE), ('flash_freq', _FLASH_FREQ)):
        argv.extend((f'--{name}', _choice(settings, name, allowed)))
    for address, image in images.items():
        argv.extend((hex(address), _safe_image_path(build_dir, image)))
    return argv, set(images)


_MAC_LINE = re.compile(r'(?:BASE MAC|MAC):[ \t]+([0-9a-f]{2}(?::[0-9a-f]{2}){5})', re.IGNORECASE)
_CHIP_LINE = re.compile(r'Chip is ESP32-S3(?: |$)')
_WRITE_LINE = re.compile(r'Wrote [1-9][0-9]* bytes(?: \([0-9]+ compressed\))? at 0x([0-9a-fA-F]{1,8}) in .+')


class FlashEvidence:
    """Extract evidence from one esptool 4.x write_flash process, not the serial console.

    ESP32S3ROM.read_mac reads the base eFuse MAC; esptool's command setup prints
    it as `MAC:` on S3. Other MAC formats (e.g. EUI-64, MAC_EXT) are not base MACs.
    """

    def __init__(self, addresses):
        self._pending = addresses.copy()
        self._chip = False
        self._mac = None
        self._ambiguous = False
        self._complete = False

    def accept(self, line):
        line = line.strip()
        if _CHIP_LINE.match(line):
            self._chip = True
        match = _MAC_LINE.fullmatch(line)
        if match and self._chip:
            candidate = match[1].replace(':', '').lower()
            if not valid_mac(candidate) or (self._mac is not None and self._mac != candidate):
                self._ambiguous = True
            self._mac = candidate
        if line == 'Lost connection, retrying...':
            # The v4 write retry path reconnects without rereading the MAC; a
            # board swapped onto the port could otherwise inherit this receipt.
            self._ambiguous = True
        wrote = _WRITE_LINE.fullmatch(line)
        if wrote:
            self._pending.discard(int(wrote[1], 16))
        if line == 'Leaving...':
            self._complete = not self._pending

    def mac_after_success(self):
        return self._mac if self._complete and not self._ambiguous else None


def run_flash(build_dir, manifest, project_root, port, baud=None, app_only=False):
    # Flash existing artifacts only: do not conflate flashing with an implicit
    # build (the normal idf.py flash target can invoke build steps beforehand).
    validate_project_image(build_dir, project_root)
    argv, addresses = flash_command(build_dir, port, baud, app_only)
    evidence = FlashEvidence(addresses)
    with subprocess.Popen(argv, cwd=build_dir, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, encoding='utf-8', errors='replace') as process:
        for line in process.stdout:
            print(line, end='', flush=True)
            evidence.accept(line)
        result = process.wait()
    if result:
        return result
    mac = evidence.mac_after_success()
    if mac is None:
        print('Flash record not updated: no unambiguous esptool write and device base MAC.', file=sys.stderr)
        return 0
    update_manifest(manifest, flash=(mac, int(time.time())))
    print(f'Recorded successful flash for {mac}')
    return 0


def _port(value):
    if re.fullmatch(r'[!-~]{1,256}', value) is None or value.startswith(('-', '@')):
        raise argparse.ArgumentTypeError('expected a serial port such as COM6 or /dev/ttyUSB0')
    return value


def _baud(value):
    baud = int(value)
    if baud <= 0:
        raise argparse.ArgumentTypeError('baud must be positive')
    return baud


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    shared = argparse.ArgumentParser(add_help=False)
    shared.add_argument('-B', '--build-dir', type=Path, default=DEFAULT_BUILD_DIR,
                        help='ESP-IDF build directory (default: this project’s build-agent-desk)')
    shared.add_argument('--manifest', type=Path, help=f'output path (default: BUILD_DIR/{MANIFEST_NAME})')
    commands = parser.add_subparsers(dest='action', required=True)
    commands.add_parser('build', parents=[shared], help='run ESP-IDF build and record the resulting app ID')
    flash = commands.add_parser('flash', parents=[shared], help='flash previously built images without rebuilding')
    flash.add_argument('-p', '--port', type=_port, required=True, help='explicit ESP32-S3 serial port (e.g. COM6)')
    flash.add_argument('-b', '--baud', type=_baud, help='optional esptool flashing baud rate')
    flash.add_argument('--app-only', action='store_true', help='flash just the app; default is full project')
    args = parser.parse_args(argv)
    try:
        build_dir = args.build_dir.resolve()
        manifest = args.manifest.absolute() if args.manifest is not None else build_dir / MANIFEST_NAME
        if args.action == 'build':
            return run_build(build_dir, manifest, PROJECT_ROOT)
        return run_flash(build_dir, manifest, PROJECT_ROOT, args.port, args.baud, args.app_only)
    except (OSError, ValueError, RecursionError, RuntimeError) as exc:
        print(f'{args.action}: {exc}', file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == '__main__':
    raise SystemExit(main())
