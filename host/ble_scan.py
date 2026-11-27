"""List nearby Agent Desk BLE advertisers by the bridge service UUID."""

import asyncio
import json
import sys

from .ble_transport import SERVICE_UUID
from .transport import ble_address


async def discover_agent_buddies(scanner):
    found = await scanner.discover(timeout=4.0, service_uuids=[SERVICE_UUID], return_adv=True)
    addresses = sorted({ble_address(device.address) for device, adv in found.values()
                        if SERVICE_UUID in adv.service_uuids})[:16]
    return [{'address': address, 'name': f'Agent Desk {address.replace(":", "")[-4:]}'} for address in addresses]


def main():
    if sys.platform != 'win32':
        return 4
    try:
        from bleak import BleakScanner
        from bleak.exc import BleakError
    except ImportError:
        return 3
    try:
        devices = asyncio.run(discover_agent_buddies(BleakScanner))
    except (BleakError, OSError, asyncio.TimeoutError):
        return 5
    print(json.dumps(devices))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
