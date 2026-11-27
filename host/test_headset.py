import io
import os
from pathlib import Path
import threading
import unittest
from unittest.mock import Mock, patch

from host.headset import HeadsetSource
from host.transport import Publisher


class Sink:
    def __init__(self):
        self.frames = []
        self.online = True

    def ensure(self):
        return self.online

    def send(self, frame):
        if not self.online:
            return False
        self.frames.append(frame)
        return True

    def headset(self):
        result = [frame for frame in self.frames if frame['t'].startswith('headset.')]
        self.frames.clear()
        return result


class HeadsetTests(unittest.TestCase):
    def setUp(self):
        self.source = HeadsetSource()
        self.sink = Sink()
        self.publisher = Publisher(self.sink, headset_sample=self.source.snapshot)

    def sample(self, at, message):
        self.assertTrue(self.source.accept(message, at))

    def publish(self, at):
        self.publisher.tick(at, None)
        return self.sink.headset()

    def test_connection_readings_and_switch(self):
        self.assertEqual(self.publish(0), [{'t': 'headset.conn', 'state': 'unknown'}])
        self.sample(1, '{"kind":"conn","epoch":1,"value":"connected"}')
        self.sample(1.01, '{"kind":"battery","epoch":1,"value":0}')
        self.sample(1.02, '{"kind":"audio","epoch":1,"value":0}')
        self.assertEqual(self.publish(1.03), [
            {'t': 'headset.conn', 'state': 'unknown'}, {'t': 'headset.conn', 'state': 'connected'},
            {'t': 'headset.battery', 'pct': 0}, {'t': 'headset.audio', 'level': 0},
        ])
        self.assertEqual(self.publish(1.15), [])
        self.sample(1.20, '{"kind":"audio","epoch":1,"value":0}')
        self.assertEqual(self.publish(1.21), [{'t': 'headset.audio', 'level': 0}])
        self.sample(2, '{"kind":"conn","epoch":1,"value":"connected"}')
        self.sample(2.01, '{"kind":"audio","epoch":1,"value":null}')
        self.assertEqual(self.publish(2.02), [
            {'t': 'headset.conn', 'state': 'connected'}, {'t': 'headset.audio', 'level': None},
        ])
        self.sample(3, '{"kind":"conn","epoch":2,"value":"connected"}')
        self.assertFalse(self.source.accept('{"kind":"audio","epoch":1,"value":7}', 3.01))
        self.assertIsNone(self.source.snapshot().battery)
        self.assertEqual(self.publish(3.02), [
            {'t': 'headset.conn', 'state': 'unknown'}, {'t': 'headset.conn', 'state': 'connected'},
        ])
        self.assertEqual(self.publish(6), [])
        self.assertEqual(self.publish(6.01), [{'t': 'headset.conn', 'state': 'unknown'}])

    def test_serial_reconnect_does_not_extend_battery_age(self):
        self.sample(1, '{"kind":"conn","epoch":1,"value":"connected"}')
        self.sample(1.01, '{"kind":"battery","epoch":1,"value":76}')
        self.sample(1.02, '{"kind":"audio","epoch":1,"value":7}')
        self.publish(1.03)
        self.sink.online = False
        self.assertEqual(self.publish(2), [])
        self.sink.online = True
        self.sample(2.01, '{"kind":"audio","epoch":1,"value":4}')
        self.assertEqual(self.publish(2.02), [
            {'t': 'headset.conn', 'state': 'unknown'}, {'t': 'headset.conn', 'state': 'connected'},
            {'t': 'headset.audio', 'level': 4},
        ])
        self.sample(3, '{"kind":"conn","epoch":1,"value":"connected"}')
        self.sample(3.01, '{"kind":"battery","epoch":1,"value":76}')
        self.assertEqual(self.publish(3.02), [
            {'t': 'headset.conn', 'state': 'connected'}, {'t': 'headset.battery', 'pct': 76},
        ])

    def test_invalid_and_stale_measurements(self):
        self.assertFalse(self.source.accept('{"kind":"audio","epoch":1,"value":1}', 0))
        self.sample(1, '{"kind":"conn","epoch":1,"value":"connected"}')
        for message in ('[1,2]', '{"kind":"conn","epoch":1,"value":"paired"}',
                        '{"kind":"battery","epoch":1,"value":101}',
                        '{"kind":"audio","epoch":1,"value":true}',
                        '{"kind":"audio","epoch":1,"value":8}',
                        '{"kind":"audio","epoch":1,"value":1.0}',
                        '{"kind":"battery","epoch":1,"value":1,"device":"x"}'):
            self.assertFalse(self.source.accept(message, 1.01))
        self.sample(1.02, '{"kind":"audio","epoch":1,"value":7}')
        self.sample(1.03, '{"kind":"battery","epoch":1,"value":76}')
        self.assertEqual(self.publish(2.60), [
            {'t': 'headset.conn', 'state': 'unknown'}, {'t': 'headset.conn', 'state': 'connected'},
        ])
        self.sample(4.01, '{"kind":"conn","epoch":1,"value":"connected"}')
        self.assertIsNone(self.source.snapshot().audio)
        self.assertIsNone(self.source.snapshot().battery)
        self.sample(5, '{"kind":"conn","epoch":2,"value":"disconnected"}')
        self.assertEqual(self.publish(5.01), [{'t': 'headset.conn', 'state': 'disconnected'}])

    def test_compiler_scratch_is_passed_only_to_child(self):
        original_temp = os.environ.get('TEMP')
        with patch('host.headset.subprocess.CREATE_NO_WINDOW', 0, create=True), \
             patch('host.headset.subprocess.Popen') as launch:
            self.source._start(r'C:\path with spaces\build-headset-test')
        env = launch.call_args.kwargs['env']
        self.assertEqual(env['TEMP'], r'C:\path with spaces\build-headset-test')
        self.assertEqual(env['TMP'], env['TEMP'])
        self.assertEqual(os.environ.get('TEMP'), original_temp)

    def test_compiler_scratch_is_cleaned_after_worker_exits(self):
        stop, wake = threading.Event(), threading.Event()
        paths = []
        observed = []
        worker = Mock()
        worker.stdout = io.BytesIO(b'{"kind":"conn","epoch":1,"value":"connected"}\n')

        def start(scratch):
            paths.append(Path(scratch))
            self.assertTrue(paths[0].is_dir())
            return worker

        def wait():
            self.assertTrue(paths[0].is_dir())
            observed.append(self.source.snapshot().conn.value)
            stop.set()

        worker.wait.side_effect = wait
        with patch('host.headset.sys.platform', 'win32'), patch.object(self.source, '_start', start):
            self.source.poll(stop, wake)
        self.assertEqual(observed, ['connected'])
        self.assertTrue(wake.is_set())
        self.assertTrue(worker.stdout.closed)
        self.assertFalse(paths[0].exists())
