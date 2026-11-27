"""Exercise BLE transport with a fake GATT peer; no radio or Bleak required."""

import argparse
from contextlib import redirect_stderr
from io import StringIO
from types import SimpleNamespace
import unittest

from host.ble_scan import discover_agent_buddies
from host.ble_transport import BleLink, CLAIM_STREAM, RELEASE_STREAM, SERVICE_UUID, WRITE_UUID
from host.transport import add_output_options, encode_frame, wait_for_link

ADDRESS = "AA:BB:CC:DD:EE:FF"


class FakeClient:
    def __init__(self, callback, mtu, reject_at):
        self.is_connected = False
        self.mtu_size = mtu
        self.writes = []
        self.reject_at = reject_at
        self.on_lost = callback
        self.char = SimpleNamespace(properties=["write"], protected=False)
        self.services = SimpleNamespace(get_characteristic=lambda uuid: self.char if uuid == WRITE_UUID else None)

    async def connect(self):
        self.is_connected = True

    async def disconnect(self):
        self.is_connected = False
        self.on_lost(self)

    async def write_gatt_char(self, characteristic, data, *, response):
        assert self.is_connected and characteristic is self.char and characteristic.protected and response
        self.writes.append(data)
        if len(self.writes) == self.reject_at:
            raise OSError("simulated GATT failure")


class ScanTests(unittest.IsolatedAsyncioTestCase):
    async def test_scan_uses_only_unique_bridge_advertisers(self):
        async def discover(**options):
            self.assertEqual(options, dict(timeout=4.0, service_uuids=[SERVICE_UUID], return_adv=True))
            result = {str(n): (SimpleNamespace(address=f'aa:bb:cc:dd:ee:{n:02x}'),
                               SimpleNamespace(service_uuids=[SERVICE_UUID])) for n in range(20)}
            result['duplicate'] = (SimpleNamespace(address='AA:BB:CC:DD:EE:00'),
                                   SimpleNamespace(service_uuids=[SERVICE_UUID]))
            result['not-a-buddy'] = (SimpleNamespace(address='00:00:00:00:00:00'),
                                     SimpleNamespace(service_uuids=[]))
            return result

        devices = await discover_agent_buddies(SimpleNamespace(discover=discover))
        self.assertEqual(len(devices), 16)
        self.assertEqual(devices[0], {'address': 'AA:BB:CC:DD:EE:00', 'name': 'Agent Desk EE00'})
        self.assertEqual(devices[-1], {'address': 'AA:BB:CC:DD:EE:0F', 'name': 'Agent Desk EE0F'})


class BleTests(unittest.TestCase):
    def make_link(self, *, mtu=23, reject_at=0):
        clients = []
        clock = SimpleNamespace(now=0.0)
        dev = SimpleNamespace(address=ADDRESS.lower())
        adv = SimpleNamespace(service_uuids=[SERVICE_UUID])

        async def scan(matches, *, timeout):
            self.assertFalse(matches(SimpleNamespace(address="00:11:22:33:44:55"), adv))
            self.assertFalse(matches(dev, SimpleNamespace(service_uuids=[])))
            return dev if matches(dev, adv) else None

        def client(device, *, disconnected_callback, services, **options):
            self.assertIs(device, dev)
            self.assertEqual(services, [SERVICE_UUID])
            self.assertEqual(options["winrt"], {"use_cached_services": True})
            link = FakeClient(disconnected_callback, mtu, reject_at if not clients else 0)
            clients.append(link)
            return link

        def protect(char):
            char.protected = True

        link = BleLink(ADDRESS, scan, client, protect, (), monotonic=lambda: clock.now)
        self.addCleanup(link.close)
        return link, clients, clock

    def test_exact_device_and_utf8_bytes_at_both_mtu_limits(self):
        data = encode_frame({"t": "ds", "label": "思考中" * 90})
        for mtu, max_chunk in ((23, 20), (517, 244)):
            with self.subTest(mtu=mtu):
                link, clients, _ = self.make_link(mtu=mtu)
                self.assertTrue(wait_for_link(link, timeout=1))
                self.assertTrue(link.send(data))
                self.assertEqual(clients[0].writes[0], CLAIM_STREAM)
                chunks = clients[0].writes[1:]
                self.assertGreater(len(chunks), 1)
                self.assertEqual(max(map(len, chunks)), max_chunk)
                self.assertEqual(b"".join(chunks), data)
                link.close()
                self.assertEqual(clients[0].writes[-1], RELEASE_STREAM)
                self.assertFalse(clients[0].is_connected)

    def test_failed_claim_never_sends_jsonl(self):
        link, clients, clock = self.make_link(reject_at=1)
        data = encode_frame({"t": "ping"})
        with redirect_stderr(StringIO()):
            self.assertFalse(wait_for_link(link, timeout=0.3))
            self.assertFalse(link.send(data))
            self.assertEqual(len(clients), 1)
            self.assertEqual(clients[0].writes[0], CLAIM_STREAM)
            self.assertNotIn(data, clients[0].writes)
            self.assertFalse(clients[0].is_connected)
            clock.now += 3
            self.assertTrue(wait_for_link(link, timeout=1))
            self.assertTrue(link.send(data))
        self.assertEqual(clients[1].writes, [CLAIM_STREAM, data])

    def test_failure_after_first_chunk_reopens_and_resends_from_start(self):
        link, clients, clock = self.make_link(reject_at=3)
        data = encode_frame({"t": "ds", "label": "运行测试" * 10})
        with redirect_stderr(StringIO()):
            self.assertTrue(wait_for_link(link, timeout=1))
            self.assertFalse(link.send(data))
            self.assertEqual(clients[0].writes, [CLAIM_STREAM, data[:20], data[20:40], RELEASE_STREAM])
            self.assertFalse(clients[0].is_connected)
            self.assertFalse(link.ensure())
            clock.now += 3
            self.assertTrue(wait_for_link(link, timeout=1))
            self.assertTrue(link.send(data))
        self.assertEqual(clients[1].writes[0], CLAIM_STREAM)
        self.assertEqual(b"".join(clients[1].writes[1:]), data)

    def test_cli_requires_a_single_valid_output(self):
        parser = argparse.ArgumentParser()
        add_output_options(parser)
        self.assertEqual(parser.parse_args(["--ble", ADDRESS.lower()]).ble, ADDRESS)
        self.assertEqual(parser.parse_args(["--port", "COM7"]).port, "COM7")
        self.assertTrue(parser.parse_args(["--no-serial"]).no_serial)
        for argv in ([], ["--ble", "not-a-mac"], ["--ble", ADDRESS, "--port", "COM7"],
                     ["--ble", ADDRESS, "--no-serial"]):
            with self.subTest(argv=argv), redirect_stderr(StringIO()), self.assertRaises(SystemExit):
                parser.parse_args(argv)
