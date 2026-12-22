"""Local USB screen/test console. Configuration input is hidden and RAM-only."""
import argparse
import base64
from contextlib import nullcontext
import getpass
import json
from pathlib import Path
import re
import sys
import threading
import time

import serial


def send(port, text):
    port.write(text.encode("ascii") + b"\n")
    port.flush()


class Console:
    def __init__(self, port, log):
        self.port = port
        self.log = log
        self.pending = bytearray()

    def line(self):
        data = self.port.read_until(b"\n", size=2048)
        self.pending.extend(data)
        if not data.endswith(b"\n"):
            if len(self.pending) > 2048:
                self.pending.clear()
            return ""
        output = self.pending.decode("utf-8", errors="replace").strip()
        self.pending.clear()
        if output:
            print(output, flush=True)
            if self.log:
                self.log.write(output + "\n")
                self.log.flush()
        return output

    def expect(self, pattern, seconds=7):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            match = re.search(pattern, self.line())
            if match:
                return match
        raise RuntimeError(f"Timed out waiting for {pattern}")

    def command(self, text, pattern, seconds=7):
        send(self.port, text)
        return self.expect(pattern, seconds)


def configure(port):
    ssid = input("Wi-Fi SSID: ")
    password = getpass.getpass("Wi-Fi password (blank for open Wi-Fi): ")
    key = getpass.getpass("Grok API key: ")
    if not 1 <= len(ssid.encode()) <= 32 or len(password.encode()) > 64:
        raise ValueError("SSID must be 1–32 bytes and Wi-Fi password at most 64 bytes.")
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,256}", key):
        raise ValueError("Provide a valid non-empty API key.")
    config = json.dumps(dict(ssid=ssid, password=password, key=key),
                        ensure_ascii=False, separators=(",", ":")).encode()
    encoded = base64.b64encode(config).decode("ascii")
    if len(encoded) > 680:
        raise ValueError("Configuration is too long.")
    Console(port, None).command("config " + encoded, r"configuration loaded in RAM")


def monitor(console):
    stop = threading.Event()

    def receive():
        try:
            while not stop.is_set():
                console.line()
        except serial.SerialException as error:
            print(error, file=sys.stderr)

    reader = threading.Thread(target=receive, daemon=True)
    reader.start()
    try:
        print("Type help for commands. Ctrl+C exits.", flush=True)
        for line in sys.stdin:
            if line.startswith("config "):
                print("Use the Configure action for credentials.", flush=True)
            else:
                send(console.port, line.strip())
    finally:
        stop.set()
        reader.join(timeout=1)


def offline_status(console):
    return console.command(
        "status",
        r"R01 status boot=([0-9a-f]+).*fps=([1-9]\d*).*display=ok imu=ok .*touch=ok audio=ok rx=([1-9]\d*) "
        r"wifi=off mic_tx=0 config=0 pca=(missing|present) servo=locked busy=0 mode=idle voice=idle",
    )


def smoke(console):
    first = offline_status(console)
    console.command("selftest", r"R01 selftest motion=pass voice=pass")
    console.command("online start", r"credentials missing")
    dummy = base64.b64encode(b'{"ssid":"DeskBotSmoke","password":"","key":"test-only"}').decode("ascii")
    console.command("config " + dummy, r"configuration loaded in RAM")
    console.command("status", r"wifi=off mic_tx=0 config=1")
    console.command("config clear", r"configuration cleared")
    console.command("selftest link-loss", r"simulated link-loss recovery=pass")
    console.command("status", r"wifi=off mic_tx=0 config=0 .*servo=locked busy=0 mode=idle voice=idle")
    console.command("touch", r"touch feedback")
    console.command("mic", r"mic: complete peak=\d", 8)
    console.command("tone", r"tone: complete tx_blocks=[1-9]\d*")
    console.command("angle 0 999", r"range rejected")
    console.command("wiggle 0", r"PCA9685 missing \(preview\)|servo locked")
    console.command("demo", r"demo: listening")
    console.expect(r"demo: thinking")
    console.expect(r"demo: talking CH0")
    console.expect(r"demo: action CH1")
    console.expect(r"demo: idle")
    console.command("demo", r"demo: listening")
    console.command("stop", r"Stopped")
    current = offline_status(console)
    if current.group(1) != first.group(1) or int(current.group(3)) <= int(first.group(3)):
        raise RuntimeError("Unexpected reset or microphone RX stopped during the offline tests.")
    send(console.port, "reboot")
    console.expect(r"R01 ready", 15)
    console.expect(r"fps=[1-9]\d*", 8)
    second = offline_status(console)
    if second.group(1) == first.group(1):
        raise RuntimeError("Expected a fresh firmware boot ID.")
    print("R01 smoke: PASS (USB, offline software, initialized peripherals and I2S counters)", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("port")
    parser.add_argument("action", choices=("monitor", "configure", "smoke"))
    parser.add_argument("--log", type=Path)
    args = parser.parse_args()
    log_context = args.log.open("w", encoding="utf-8") if args.log else nullcontext()
    port = serial.Serial(baudrate=115200, timeout=0.2, write_timeout=2)
    port.dtr = port.rts = False
    port.port = args.port
    with log_context as log, port:
        try:
            if args.action == "configure":
                configure(port)
            elif args.action == "monitor":
                monitor(Console(port, log))
            else:
                smoke(Console(port, log))
        except KeyboardInterrupt:
            return


if __name__ == "__main__":
    main()
