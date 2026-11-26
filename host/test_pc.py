import ctypes
import http.client
import json
import threading
import unittest
from unittest.mock import patch

from host import pc
from host.model import Aggregator
from host.transport import Publisher, encode_frame, pc_frame


class SamplerTests(unittest.TestCase):
    def test_cpu_deltas_include_idle_in_kernel(self):
        previous = (100, 200, 300)
        self.assertEqual(pc.cpu_percent(previous, (176, 280, 320)), 24)
        self.assertEqual(pc.cpu_percent(previous, (200, 300, 300)), 0)
        self.assertEqual(pc.cpu_percent(previous, (100, 250, 350)), 100)
        for bad in (None, previous, (99, 200, 300), (121, 220, 400), (120, 240, 299)):
            with self.subTest(bad=bad):
                self.assertIsNone(pc.cpu_percent(previous, bad))

    def test_sampler_keeps_ram_independent_and_rebaselines_after_failure(self):
        sampler = pc.WindowsSampler()
        times = [(0, 0, 0), (76, 80, 20), None, (100, 100, 100), (100, 200, 100)]
        with patch.object(sampler, "_times", side_effect=times), patch.object(sampler, "_ram", return_value=61):
            self.assertEqual([sampler.sample() for _ in times], [
                {"cpu": None, "ram": 61}, {"cpu": 24, "ram": 61}, {"cpu": None, "ram": 61},
                {"cpu": None, "ram": 61}, {"cpu": 100, "ram": 61},
            ])

    @unittest.skipUnless(pc.sys.platform == "win32", "requires Windows")
    def test_native_ram_and_system_times(self):
        sampler = pc.WindowsSampler()
        self.assertEqual(ctypes.sizeof(pc.MemoryStatus), 64)
        self.assertEqual(len(sampler._times()), 3)
        first = sampler.sample()
        self.assertIsNone(first["cpu"])
        self.assertIn(first["ram"], range(101))


class TemperatureTests(unittest.TestCase):
    sensor_id = "/intelcpu/0/temperature/0"
    sensor = {"SensorId": sensor_id, "Type": "Temperature", "Text": "CPU Package"}

    def test_exact_id_type_and_signed_values(self):
        wrong = dict(self.sensor, SensorId="/gpu/0/temperature/0", RawValue=95)
        for fields, expected in (
            ({"RawValue": -12.6, "Value": "120 °C"}, -13), ({"Value": " 37,5 °C "}, 38),
            ({"RawValue": 150}, 150), ({"RawValue": -40}, -40), ({"RawValue": 0}, 0),
            ({"Value": "70 °F"}, None), ({"RawValue": True}, None),
            ({"RawValue": 150.1}, None), ({"RawValue": -40.1}, None), ({"RawValue": float("nan")}, None),
            ({"RawValue": None, "Value": "20 °C"}, None), ({"Type": "Load", "RawValue": 12}, None),
        ):
            with self.subTest(fields=fields):
                tree = {"Children": [wrong, {"Children": [dict(self.sensor, **fields)]}]}
                self.assertEqual(pc.sensor_temperature(tree, self.sensor_id), expected)
        self.assertIsNone(pc.sensor_temperature(wrong, self.sensor_id))
        self.assertIsNone(pc.sensor_temperature({"Children": [self.sensor, self.sensor]}, self.sensor_id))

    def test_http_uses_only_fixed_loopback_and_rejects_bad_responses(self):
        with patch.object(http.client, "HTTPConnection") as connect:
            connection = connect.return_value
            response = connection.getresponse.return_value.__enter__.return_value
            response.status = 200
            response.read.return_value = json.dumps(dict(self.sensor, RawValue=78)).encode()
            self.assertEqual(pc.read_temperature(self.sensor_id), 78)
            connect.assert_called_once_with("127.0.0.1", pc.LHM_PORT, timeout=0.75)
            connection.request.assert_called_once_with("GET", "/data.json")
            response.read.assert_called_once_with(pc.LHM_MAX_BODY + 1)
            for status, body in ((200, b"invalid"), (200, b" " * (pc.LHM_MAX_BODY + 1)), (302, b"")):
                response.status, response.read.return_value = status, body
                self.assertIsNone(pc.read_temperature(self.sensor_id))
            connection.request.side_effect = TimeoutError
            self.assertIsNone(pc.read_temperature(self.sensor_id))
            connection.close.assert_called()

    def test_failed_poll_replaces_old_value_and_cache_expires(self):
        stop = threading.Event()
        with patch.object(pc.time, "monotonic", return_value=100) as clock, \
                patch.object(pc, "read_temperature") as read:
            source = pc.TemperatureSource(lambda: read(self.sensor_id))
            self.assertIsNone(source.sample())
            for result in (78, None, -1):
                read.return_value = result
                with patch.object(stop, "wait", side_effect=lambda _: stop.set()):
                    source.poll(stop)
                    self.assertEqual(source.sample(), result)
                stop.clear()
            clock.return_value += pc.TEMP_MAX_AGE
            self.assertIsNone(source.sample())


class NvidiaTemperatureTests(unittest.TestCase):
    def test_reads_only_one_gpu_and_accepts_integer_celsius(self):
        with patch.object(pc.subprocess, "run") as run:
            for raw, expected in ((b" 52\r\n", 52), (b"0\n", 0), (b"-40\r\n", -40), (b"150", 150),
                                  (b"[N/A]", None), (b"52 C", None), (b"52\n58", None),
                                  (b"151", None), (b"-41", None), (b"1.5", None), (b"", None)):
                with self.subTest(raw=raw):
                    run.return_value.stdout = raw
                    self.assertEqual(pc.read_gpu_temperature("abs/nvidia-smi.exe"), expected)
            args, options = run.call_args
            self.assertEqual(args[0], ["abs/nvidia-smi.exe", "-i", "0", "--query-gpu=temperature.gpu",
                                       "--format=csv,noheader,nounits"])
            self.assertEqual(options["timeout"], 1.0)
            self.assertTrue(options["check"])

    def test_unavailable_executable_timeout_and_driver_error_clear_temperature(self):
        for error in (FileNotFoundError(), pc.subprocess.TimeoutExpired("nvidia-smi.exe", 1.0),
                      pc.subprocess.CalledProcessError(1, "nvidia-smi.exe")):
            with self.subTest(error=error), patch.object(pc.subprocess, "run", side_effect=error):
                self.assertIsNone(pc.read_gpu_temperature("nvidia-smi.exe"))


class PcWireTests(unittest.TestCase):
    def test_missing_null_zero_and_signed_values_are_distinct(self):
        self.assertEqual(encode_frame(pc_frame({"cpu": 0, "gpu_temp": -40})), b'{"t":"pc","cpu":0,"gpu_temp":-40}\n')
        self.assertEqual(pc_frame({"gpu_temp": None, "cpu": True, "ram": 101, "other": 1}), {"t": "pc", "gpu_temp": None})
        self.assertEqual(pc_frame({"cpu": 100, "ram": 100, "gpu_temp": 150}), {"t": "pc", "cpu": 100, "ram": 100, "gpu_temp": 150})
        self.assertEqual(pc_frame({"gpu_temp": 52, "temp": 78}), {"t": "pc", "gpu_temp": 52, "temp": 78})

    def test_pc_cadence_is_independent_of_dsh_and_recovers_on_reconnect(self):
        sink = Sink()
        publisher = Publisher(sink, lambda: {"cpu": 24, "ram": 61, "gpu_temp": None})
        snapshot = Aggregator(instance_id=1).snapshot()
        for now, state in ((0, None), (0.5, snapshot), (1, None), (2, None)):
            publisher.tick(now, state)
        self.assertEqual([frame["t"] for frame in sink.frames], ["ping", "pc", "ds", "ping", "pc"])
        sink.connected = False
        publisher.tick(2.1, None)
        sink.connected = True
        publisher.tick(2.2, None)
        self.assertEqual([frame["t"] for frame in sink.frames[-2:]], ["ping", "pc"])

    def test_slow_temperature_does_not_hold_heartbeat_or_cpu_ram(self):
        entered, release, stop = threading.Event(), threading.Event(), threading.Event()

        def blocked_read():
            entered.set()
            release.wait(5)
            return 78

        source = pc.TemperatureSource(blocked_read)
        thread = threading.Thread(target=source.poll, args=(stop,), daemon=True)
        thread.start()
        try:
            self.assertTrue(entered.wait(1))
            sink = Sink()
            publisher = Publisher(sink, lambda: {"cpu": 24, "ram": 61, "gpu_temp": source.sample()})
            publisher.tick(0, None)
            publisher.tick(2, None)
            self.assertEqual([frame["t"] for frame in sink.frames], ["ping", "pc", "ping", "pc"])
            self.assertEqual(sink.frames[-1], {"t": "pc", "cpu": 24, "ram": 61, "gpu_temp": None})
        finally:
            stop.set()
            release.set()
            thread.join(1)


class Sink:
    def __init__(self):
        self.connected = True
        self.frames = []

    def ensure(self):
        return self.connected

    def send(self, frame):
        self.frames.append(frame)
        return True
