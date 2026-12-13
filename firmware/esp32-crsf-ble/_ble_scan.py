import asyncio, sys

try:
    from bleak import BleakScanner
except ImportError:
    import subprocess
    print("bleak not found, installing...")
    subprocess.check_call([sys.executable, '-m', 'pip', 'install', 'bleak'])
    from bleak import BleakScanner


async def main():
    print("Scanning BLE for 10 seconds...")
    devices = await BleakScanner.discover(timeout=10)
    print("=== Found %d device(s) ===" % len(devices))
    for d in devices:
        name = d.name or '(no name)'
        uuids = d.metadata.get('uuids') or []
        print("ADDR=%s NAME='%s' RSSI=%s SERVICES=%s" % (d.address, name, d.rssi, uuids))


asyncio.run(main())
