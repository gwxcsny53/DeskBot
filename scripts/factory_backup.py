"""Read the complete factory flash twice, with bounded retries on Windows USB."""
import argparse
import hashlib
import json
from datetime import datetime
from pathlib import Path

import esptool
from serial import SerialException

SIZE = 16 * 1024 * 1024
CHUNK = 4 * 1024  # Stable block size with the Windows USB Serial/JTAG endpoint.


def connect(port, mac):
    rom = esptool.detect_chip(port)
    try:
        if rom.CHIP_NAME != "ESP32-S3" or ":".join(f"{b:02x}" for b in rom.read_mac("BASE_MAC")) != mac:
            raise RuntimeError("The connected chip changed during backup.")
        stub = rom.run_stub()
        # The caller independently verified flash-id. Check the JEDEC density again on reconnect.
        if (stub.flash_id() >> 16) & 0xFF != 0x18:
            raise RuntimeError("The connected flash is not 16 MiB.")
        stub.change_baud(921600)
        stub.flash_set_parameters(SIZE)
        return stub
    except BaseException:
        rom._port.close()
        raise


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("port")
    parser.add_argument("mac")
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    args.folder.mkdir(parents=True)
    digests = []
    stub = None
    try:
        for name in ("factory.bin", "factory-repeat.bin"):
            digest = hashlib.sha256()
            with (args.folder / name).open("xb") as output:
                while output.tell() < SIZE:
                    offset = output.tell()
                    for attempt in range(5):
                        try:
                            if stub is None:
                                stub = connect(args.port, args.mac)
                            count = min(CHUNK, SIZE - offset)
                            data = stub.read_flash(offset, count)
                            if len(data) != count:
                                raise esptool.FatalError("Short flash read")
                            break
                        except (SerialException, esptool.FatalError, StopIteration):
                            if stub is not None:
                                stub._port.close()
                                stub = None
                            if attempt == 4:
                                raise
                            print(f"{name}: retry at 0x{offset:06x}", flush=True)
                    output.write(data)
                    digest.update(data)
                    if output.tell() % (1024 * 1024) == 0:
                        print(f"{name}: {output.tell() // (1024 * 1024)}/16 MiB", flush=True)
            digests.append(digest.hexdigest())
        if digests[0] != digests[1]:
            raise RuntimeError("Factory reads differed. Both reads were retained.")
        record = dict(chip="ESP32-S3", mac=args.mac, size=SIZE,
                      sha256=digests[0], repeatSha256=digests[1],
                      verifiedAt=datetime.now().astimezone().isoformat())
        manifest = args.folder / "manifest.json"
        with manifest.open("x", encoding="ascii") as output:
            json.dump(record, output, indent=2)
        print(f"Verified {SIZE} bytes twice. SHA-256 {digests[0]}\nManifest: {manifest}", flush=True)
    finally:
        if stub is not None:
            try:
                esptool.reset_chip(stub)
            finally:
                stub._port.close()


if __name__ == "__main__":
    main()
