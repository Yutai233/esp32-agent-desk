"""Offline fixtures for ESP-IDF records and their independent USB/BLE snapshot."""

from contextlib import redirect_stderr, redirect_stdout
import hashlib
from io import StringIO
import json
from pathlib import Path
import shutil
import struct
import subprocess
import time
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch
from uuid import uuid4

from host import firmware_record as record, firmware_status as status
from host.model import Aggregator
from host.transport import FIRMWARE_INTERVAL, Publisher, encode_frame

ELF_DIGEST = bytes(range(32))
OLD_ID = 'a' * 64
MAC = 'aabbccddeeff'
WROTE = 'Wrote 288 bytes (128 compressed) at 0x00010000 in 0.1 seconds...'
FLASH_OK = ('esptool.py v4.13.0', 'Chip is ESP32-S3 (QFN56) (revision v0.2)',
            'MAC: AA:BB:CC:DD:EE:FF', WROTE, 'Hash of data verified.', 'Leaving...',
            'Hard resetting via RTS pin...')


def app_image(*, chip=9, magic=0xabcd5432, project=b'ESP32_Agent_Desk', elf_digest=ELF_DIGEST,
              address=0x3c000020, digest=True):
    header = bytearray(24)
    header[0], header[1], header[23] = 0xe9, 1, digest
    struct.pack_into('<H', header, 12, chip)
    desc = bytearray(256)
    struct.pack_into('<I', desc, 0, magic)
    desc[48:48 + len(project)] = project
    desc[144:176] = elf_digest
    checksum = 0xef
    for byte in desc:
        checksum ^= byte
    image = header + struct.pack('<II', address, len(desc)) + desc
    image.extend(b'\0' * (15 - len(image) % 16) + bytes((checksum,)))
    if digest:
        image.extend(hashlib.sha256(image).digest())
    return bytes(image)


class FixtureTests(unittest.TestCase):
    def setUp(self):
        # Use inherited permissions in the Windows test sandbox: Python
        # 3.13+ mkdir(mode=0o700) creates directories with private ACLs.
        self.root = Path(__file__).resolve().parent / f'fw-test-{uuid4().hex}'
        self.root.mkdir()
        self.addCleanup(shutil.rmtree, self.root)
        self.build = self.root / 'build-agent-desk'
        self.build.mkdir()
        self.manifest = self.build / status.MANIFEST_NAME
        self.app = self.build / record.APP_FILE
        self.app.write_bytes(app_image())
        self.desc = dict(project_name=record.PROJECT_NAME, target='esp32s3', app_bin=record.APP_FILE,
                         build_dir=str(self.build), project_path=str(self.root))
        self.write_json('project_description.json', self.desc)
        self.flash_meta = dict(
            flash_settings=dict(flash_mode='dio', flash_freq='80m', flash_size='16MB'),
            extra_esptool_args=dict(chip='esp32s3', before='default_reset', after='hard_reset', stub=True),
            app=dict(offset='0x10000', file=record.APP_FILE, encrypted='false'),
            flash_files={'0x0': 'bootloader/bootloader.bin', '0x10000': record.APP_FILE},
        )
        self.write_json('flasher_args.json', self.flash_meta)
        (self.build / 'bootloader').mkdir()
        (self.build / 'bootloader' / 'bootloader.bin').write_bytes(b'fixture')
        self.stdout = self.enterContext(redirect_stdout(StringIO()))
        self.stderr = self.enterContext(redirect_stderr(StringIO()))

    def write_json(self, name, data):
        (self.build / name).write_text(json.dumps(data), encoding='utf-8')

    def test_binary_description_id_not_image_digest(self):
        self.assertEqual(record.validate_project_image(self.build, self.root), ELF_DIGEST.hex())
        self.assertNotEqual(ELF_DIGEST, self.app.read_bytes()[-32:])
        self.app.write_bytes(app_image(digest=False))
        self.assertEqual(record.app_build_id(self.app), ELF_DIGEST.hex())

    def test_invalid_or_misidentified_images(self):
        raw = bytearray(app_image())
        checksum_failure = bytearray(app_image(digest=False))
        checksum_failure[-1] ^= 1
        raw[-1] ^= 1
        for image in (b'\xe9', app_image(chip=0), app_image(magic=0), app_image(project=b'Other'),
                      app_image(address=0x40000000), app_image(elf_digest=b'\0' * 32), app_image()[:48],
                      raw, checksum_failure, app_image() + b'extra'):
            with self.subTest(image=image[:32]), self.assertRaises(ValueError):
                self.app.write_bytes(image)
                record.app_build_id(self.app)
        self.app.write_bytes(app_image())
        for change in (dict(app_bin='bootloader.bin'), dict(target='esp32'), dict(project_name='Other'),
                       dict(project_path=str(self.root / 'foreign')), dict(build_dir=str(self.root / 'moved'))):
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.write_json('project_description.json', dict(self.desc, **change))
                record.validate_project_image(self.build, self.root)

    def test_successful_build_updates_only_build_id_and_failures_preserve_bytes(self):
        status.update_manifest(self.manifest, build_id=OLD_ID, flash=(MAC, 1234))
        before = self.manifest.read_bytes()
        with patch.object(record, '_idf_script', return_value=self.root / 'idf.py'), \
                patch.object(record.subprocess, 'run') as run:
            run.return_value = SimpleNamespace(returncode=25)
            self.assertEqual(record.run_build(self.build, self.manifest, self.root), 25)
            self.assertEqual(self.manifest.read_bytes(), before)
            run.return_value = SimpleNamespace(returncode=0)
            self.app.write_bytes(b'invalid')
            with self.assertRaises(ValueError):
                record.run_build(self.build, self.manifest, self.root)
            self.assertEqual(self.manifest.read_bytes(), before)
            self.app.write_bytes(app_image())
            self.assertEqual(record.run_build(self.build, self.manifest, self.root), 0)
            self.assertEqual(run.call_args.args[0][2:], ['-B', str(self.build), 'build'])
            self.assertEqual(run.call_args.kwargs, {'cwd': self.root})
        self.assertEqual(status.read_manifest(self.manifest), (ELF_DIGEST.hex(), {MAC: 1234}))

    def _flash(self, lines, returncode=0, *, app_only=True):
        process = MagicMock()
        process.stdout = StringIO('\n'.join(lines) + '\n')
        process.wait.return_value = returncode
        with patch.object(record.subprocess, 'Popen') as popen, patch.object(record.time, 'time', return_value=1827580080):
            popen.return_value.__enter__.return_value = process
            result = record.run_flash(self.build, self.manifest, self.root, 'COM6', 460800, app_only)
        self.assertEqual(popen.call_args.kwargs['cwd'], self.build)
        self.assertEqual(popen.call_args.kwargs['stderr'], subprocess.STDOUT)
        self.assertFalse(popen.call_args.kwargs.get('shell', False))
        return result, popen.call_args.args[0]

    def test_flash_success_uses_esptool_specific_address_and_preserves_build_id(self):
        status.update_manifest(self.manifest, build_id=OLD_ID, flash=(MAC, 1234))
        for app_only in (True, False):
            output = FLASH_OK if app_only else (*FLASH_OK[:3], WROTE.replace('00010000', '00000000'), *FLASH_OK[3:])
            result, argv = self._flash(output, app_only=app_only)
            self.assertEqual(result, 0)
            self.assertIn('write_flash', argv)
            self.assertIn('COM6', argv)
            self.assertIn('460800', argv)
            self.assertIn('./' + record.APP_FILE, argv)
            self.assertEqual('./bootloader/bootloader.bin' in argv, not app_only)
        self.assertEqual(status.read_manifest(self.manifest), (OLD_ID, {MAC: 1827580080}))

    def test_flash_fails_or_skips_ambiguous_mac_and_restart(self):
        status.update_manifest(self.manifest, build_id=OLD_ID, flash=(MAC, 1234))
        before = self.manifest.read_bytes()
        for output, exit_code, app_only in (
            (FLASH_OK, 2, True),
            (FLASH_OK, 0, False),  # Missing a write to the bootloader offset.
            ((*FLASH_OK[:2], 'MAC: aa:bb:cc:ff:fe:dd:ee:ff', *FLASH_OK[3:]), 0, True),
            ((*FLASH_OK[:2], 'MAC: 00:00:00:00:00:00', *FLASH_OK[3:]), 0, True),
            ((*FLASH_OK[:3], 'BASE MAC: 12:34:56:78:9a:bc', *FLASH_OK[3:]), 0, True),
            ((*FLASH_OK[:3], 'Lost connection, retrying...', *FLASH_OK[3:]), 0, True),
            ((*FLASH_OK[:3], 'Hard resetting via RTS pin...'), 0, True),
            ((*FLASH_OK[:3], WROTE.replace('00010000', '00020000'), *FLASH_OK[4:]), 0, True),
            ((*FLASH_OK[:3], WROTE), 0, True),
            (FLASH_OK[2:], 0, True),
        ):
            with self.subTest(output=output, exit_code=exit_code):
                result, _ = self._flash(output, exit_code, app_only=app_only)
                self.assertEqual(result, exit_code)
                self.assertEqual(self.manifest.read_bytes(), before)
        output = (*FLASH_OK[:2], 'BASE MAC: AA:BB:CC:DD:EE:FF', *FLASH_OK[3:])
        self.assertEqual(self._flash(output)[0], 0)
        self.assertEqual(status.read_manifest(self.manifest)[1], {MAC: 1827580080})

    def test_invalid_flash_manifest_does_not_start_esptool(self):
        self.flash_meta['flash_files']['0x0'] = '../unrelated.bin'
        self.write_json('flasher_args.json', self.flash_meta)
        with patch.object(record.subprocess, 'Popen') as popen, self.assertRaises(ValueError):
            try:
                record.run_flash(self.build, self.manifest, self.root, 'COM6')
            finally:
                popen.assert_not_called()
        self.assertFalse(self.manifest.exists())

    def test_atomic_replace_failure_keeps_previous_manifest_and_removes_temp(self):
        status.update_manifest(self.manifest, build_id=OLD_ID)
        old = self.manifest.read_bytes()
        real_replace = status.os.replace

        def failing_replace(temporary, target):
            self.assertEqual(temporary.parent, target.parent)
            self.assertEqual(target.read_bytes(), old)
            self.assertEqual(json.loads(temporary.read_bytes())['flashes'], {MAC: 222})
            raise OSError('replace failed')

        with patch.object(status.os, 'replace', side_effect=failing_replace), self.assertRaises(OSError):
            status.update_manifest(self.manifest, flash=(MAC, 222))
        self.assertEqual(self.manifest.read_bytes(), old)
        self.assertEqual(list(self.build.glob(f'.{self.manifest.name}.*')), [self.build / f'.{self.manifest.name}.lock'])
        with patch.object(status.os, 'replace', wraps=real_replace) as replace:
            status.update_manifest(self.manifest, flash=(MAC, 222))
            replace.assert_called_once()
        self.assertEqual(status.read_manifest(self.manifest), (OLD_ID, {MAC: 222}))

    def test_worker_reads_bounded_manifest_and_discard_keeps_schema(self):
        source = status.FirmwareSource(self.manifest)
        stop = MagicMock()

        def poll_once():
            stop.is_set.side_effect = (False, True)
            source.poll(stop)

        self.assertEqual(source.sample(), {'t': 'fw.build', 'id': None, 'flashes': []})
        for raw in (b'not json', b'{}' + b' ' * status.MAX_MANIFEST, b'[]', b'{"id":null,"id":null}', b'\xff'):
            self.manifest.write_bytes(raw)
            poll_once()
            self.assertEqual(source.sample(), {'t': 'fw.build', 'id': None, 'flashes': []})
        flashes = {f'{i:012x}': 1827580080 + i * 60 for i in range(1, 7)}
        self.write_json(self.manifest.name, dict(id=OLD_ID, flashes=dict(flashes, aabbccddeeff=True, bad=30)))
        poll_once()
        with patch.object(status, 'read_manifest', side_effect=AssertionError('scheduler did disk I/O')):
            got = source.sample()
        expected = [[mac, time.strftime('%m-%d %H:%M', time.localtime(epoch))]
                    for mac, epoch in reversed(list(flashes.items())[-4:])]
        self.assertEqual(got, {'t': 'fw.build', 'id': OLD_ID, 'flashes': expected})
        self.write_json(self.manifest.name, dict(id=OLD_ID.upper(), flashes={MAC: 1827580080}))
        poll_once()
        self.assertIsNone(source.sample()['id'])
        self.assertEqual(source.sample()['flashes'][0][0], MAC)

    def test_default_path_is_not_relative_to_bridge_working_directory(self):
        self.assertEqual(status.DEFAULT_MANIFEST, Path(record.__file__).resolve().parents[1]
                         / 'build-agent-desk' / 'firmware-record.json')


class PublisherTests(unittest.TestCase):
    def test_exact_wire_schema_periodic_without_relay_and_reconnect(self):
        class Sink:
            available = True

            def __init__(self):
                self.frames = []

            def ensure(self):
                return self.available

            def send(self, frame):
                self.frames.append(encode_frame(frame))
                return True

        sink = Sink()
        publisher = Publisher(sink, firmware_sample=lambda: status.firmware_frame(OLD_ID, {MAC: 1827580080}))
        snapshot = Aggregator(require_relay=True).snapshot()
        self.assertIsNone(snapshot)

        def firmware():
            return [frame for frame in sink.frames if frame.startswith(b'{"t":"fw.build"')]

        with patch.object(status.time, 'localtime', return_value=time.struct_time((2026, 11, 30, 21, 8, 0, 0, 0, -1))):
            expected = b'{"t":"fw.build","id":"' + OLD_ID.encode() + b'","flashes":[["aabbccddeeff","11-30 21:08"]]}\n'
            publisher.tick(0, snapshot)
            publisher.tick(0.1, snapshot)
            self.assertEqual(firmware(), [expected])
            publisher.tick(FIRMWARE_INTERVAL, snapshot)
            self.assertEqual(firmware(), [expected, expected])
            sink.available = False
            publisher.tick(FIRMWARE_INTERVAL + 0.1, snapshot)
            sink.available = True
            publisher.tick(FIRMWARE_INTERVAL + 0.2, snapshot)
            self.assertEqual(firmware(), [expected, expected, expected])
        self.assertEqual(encode_frame(status.firmware_frame()), b'{"t":"fw.build","id":null,"flashes":[]}\n')
        self.assertFalse(any(frame.startswith(b'{"t":"ds"') for frame in sink.frames))


if __name__ == '__main__':
    unittest.main()
