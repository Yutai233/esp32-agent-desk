"""Optional Windows BLE transport; keep all Bleak I/O on one event loop."""

from __future__ import annotations

import asyncio
import concurrent.futures
import sys
import threading
import time

SERVICE_UUID = "4ad16483-54b1-4b54-8c56-26d28c33df1b"
WRITE_UUID = "4ad16484-54b1-4b54-8c56-26d28c33df1b"
CHUNK_MAX = 244
CONNECT_TIMEOUT = 10.0
WRITE_TIMEOUT = 5.0
RELEASE_TIMEOUT = 1.0
DISCONNECT_TIMEOUT = 2.0
CLAIM_STREAM = b"\x00"
RELEASE_STREAM = b"\x01"
RETRY_DELAY = 2.0


class BleLink:
    """Single-owner, reconnecting byte sink with explicit per-write ACKs."""

    write_timeout = WRITE_TIMEOUT

    def __init__(self, address, find_device, client_factory, protect_write, errors, *, monotonic=time.monotonic):
        self._address = address
        self._find_device = find_device
        self._client_factory = client_factory
        self._protect_write = protect_write
        self._errors = (*errors, OSError, TimeoutError, asyncio.TimeoutError, asyncio.CancelledError)
        self._clock = monotonic
        self._retry_at = 0.0
        self._pending = None
        self._client = None
        self._characteristic = None
        self._ready = threading.Event()
        self._closed = False
        self._warned = False
        self._loop = asyncio.new_event_loop()
        self._thread = threading.Thread(target=self._run, name="agent-buddy-ble", daemon=True)
        self._thread.start()

    def _run(self):
        try:
            self._loop.run_forever()
            pending = asyncio.all_tasks(self._loop)
            for task in pending:
                task.cancel()
            if pending:
                self._loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
            self._loop.run_until_complete(self._disconnect())
        finally:
            self._loop.close()

    @property
    def ready(self):
        return self._ready.is_set()

    @property
    def retrying(self):
        return self._warned

    def ensure(self):
        if self._closed:
            return False
        if self._pending is not None:
            if not self._pending.done():
                return False
            self._pending.result()
            self._pending = None
        if self._ready.is_set():
            return True
        if self._clock() >= self._retry_at:
            self._retry_at = self._clock() + RETRY_DELAY
            self._pending = asyncio.run_coroutine_threadsafe(self._connect(), self._loop)
        return False

    def _matches(self, device, advertisement):
        return (device.address.upper() == self._address and SERVICE_UUID in advertisement.service_uuids)

    def _lost(self, client):
        if client is self._client:
            self._ready.clear()

    async def _connect(self):
        await self._disconnect()
        try:
            device = await self._find_device(self._matches, timeout=4.0)
            if device is None:
                self._report_failure()
                return
            # WinRT's uncached discovery can fail on a freshly paired board.
            # Use the paired GATT cache; readiness still requires a live,
            # authenticated write acknowledged by the board below.
            client = self._client_factory(device, disconnected_callback=self._lost, services=[SERVICE_UUID],
                                          timeout=CONNECT_TIMEOUT, winrt={"use_cached_services": True})
            self._client = client
            await asyncio.wait_for(client.connect(), CONNECT_TIMEOUT)
            characteristic = client.services.get_characteristic(WRITE_UUID)
            if characteristic is None or "write" not in characteristic.properties:
                self._report_failure()
                await self._disconnect()
                return
            # Don't send data to an unverified peer, even if its address and
            # advertised service match. Windows must secure the GATT write.
            self._protect_write(characteristic)
            self._characteristic = characteristic
            # WinRT may reuse a physical BLE link across GATT sessions. This
            # authenticated write also clears any orphaned prefix on the board.
            await asyncio.wait_for(client.write_gatt_char(characteristic, CLAIM_STREAM, response=True), WRITE_TIMEOUT)
            if client.is_connected:
                self._ready.set()
                if self._warned:
                    print("Agent Desk BLE: device found; resuming output.", file=sys.stderr)
                    self._warned = False
            else:
                self._report_failure()
                await self._disconnect()
        except self._errors:
            if not self._closed:
                self._report_failure()
            await self._disconnect()

    def _report_failure(self):
        if not self._warned:
            print("Agent Desk BLE: device unavailable or write rejected; retrying. "
                  "Check Bluetooth, the selected address and Windows pairing.", file=sys.stderr)
            self._warned = True

    async def _disconnect(self):
        self._ready.clear()
        client, self._client = self._client, None
        characteristic, self._characteristic = self._characteristic, None
        if client is not None:
            try:
                if characteristic is not None and client.is_connected:
                    await asyncio.wait_for(
                        client.write_gatt_char(characteristic, RELEASE_STREAM, response=True), RELEASE_TIMEOUT)
            except self._errors:
                pass
            try:
                await asyncio.wait_for(client.disconnect(), DISCONNECT_TIMEOUT)
            except self._errors:
                pass

    async def _write_all(self, data):
        client = self._client
        if client is None or not client.is_connected:
            return False
        characteristic = self._characteristic
        limit = min(CHUNK_MAX, max(20, client.mtu_size - 3))
        for offset in range(0, len(data), limit):
            await client.write_gatt_char(characteristic, data[offset:offset + limit], response=True)
        return True

    async def _send(self, data):
        try:
            if await asyncio.wait_for(self._write_all(data), WRITE_TIMEOUT):
                return True
        except self._errors:
            pass
        self._report_failure()
        # A successful prefix may already be queued on the board. Never resume
        # an incomplete line on this connection after an ambiguous write.
        await self._disconnect()
        return False

    def send(self, data):
        if self._closed or not self._ready.is_set():
            return False
        job = asyncio.run_coroutine_threadsafe(self._send(data), self._loop)
        try:
            ok = job.result(WRITE_TIMEOUT + DISCONNECT_TIMEOUT + 1)
        except concurrent.futures.TimeoutError:
            # Don't start another connection or write while the OS call drains.
            self._ready.clear()
            self._pending = job
            ok = False
        if not ok:
            self._retry_at = self._clock() + RETRY_DELAY
        return ok

    def close(self):
        if not self._closed:
            self._closed = True
            self._loop.call_soon_threadsafe(self._loop.stop)
            self._thread.join(timeout=DISCONNECT_TIMEOUT + 1)


def make_windows_link(address):
    from bleak import BleakClient, BleakScanner
    from bleak.exc import BleakError
    from winrt.windows.devices.bluetooth.genericattributeprofile import GattProtectionLevel

    def protect_write(characteristic):
        characteristic.obj.protection_level = GattProtectionLevel.ENCRYPTION_AND_AUTHENTICATION_REQUIRED

    return BleLink(address, BleakScanner.find_device_by_filter, BleakClient, protect_write, (BleakError,))
