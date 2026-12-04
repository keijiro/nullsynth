#!/usr/bin/env python3
"""Host-side helper for the NullSynth command interface (CDC).

Usage:
  nullsynth.py [--port PORT] COMMAND [ARGS...]   send one command, print the reply
  nullsynth.py [--port PORT] --listen SECONDS    print asynchronous EVT lines
  nullsynth.py [--port PORT] --bootsel           1200 bps touch (reboot to BOOTSEL)
  nullsynth.py --sysex COMMAND [ARGS...]         print the command as MIDI SysEx (hex)

Only the Python standard library is used (POSIX termios), so it runs on
macOS and Linux without pyserial.
"""

import argparse
import glob
import os
import select
import sys
import termios
import time


def find_port():
    ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*"))
    if not ports:
        sys.exit("error: no CDC port found")
    if len(ports) > 1:
        sys.exit("error: several CDC ports found, use --port: " + " ".join(ports))
    return ports[0]


def open_port(path, baud=termios.B115200):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0                                    # iflag
    attrs[1] = 0                                    # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL | termios.HUPCL
    attrs[3] = 0                                    # lflag
    attrs[4] = baud
    attrs[5] = baud
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


class Port:
    def __init__(self, path):
        self.fd = open_port(path)
        self.buf = b""

    def close(self):
        os.close(self.fd)

    def write_line(self, text):
        os.write(self.fd, text.encode() + b"\n")

    def read_line(self, timeout):
        deadline = time.monotonic() + timeout
        while b"\n" not in self.buf:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            r, _, _ = select.select([self.fd], [], [], remaining)
            if r:
                try:
                    self.buf += os.read(self.fd, 4096)
                except BlockingIOError:
                    pass
        line, self.buf = self.buf.split(b"\n", 1)
        return line.decode(errors="replace")

    def command(self, text, timeout=2.0):
        """Sends a command and returns its OK/ERR reply. EVT lines received
        meanwhile are returned in a separate list."""
        self.write_line(text)
        events = []
        while True:
            line = self.read_line(timeout)
            if line is None:
                raise TimeoutError("no reply to: " + text)
            if line.startswith("EVT "):
                events.append(line)
            elif line.startswith("OK") or line.startswith("ERR"):
                return line, events


def sysex(text):
    """The command as MIDI SysEx: F0 7D "NullSynth cmd " <text> F7."""
    if not all(0x20 <= ord(c) <= 0x7E for c in text):
        sys.exit("error: only ASCII characters 0x20-0x7E are allowed")
    if len(text) > 127:
        sys.exit("error: longer than 127 characters")
    data = b"\xf0\x7dNullSynth cmd " + text.encode() + b"\xf7"
    return " ".join("%02X" % b for b in data)


def bootsel(path):
    fd = open_port(path, termios.B1200)
    os.close(fd)  # HUPCL drops DTR on close


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--listen", type=float, metavar="SECONDS")
    ap.add_argument("--bootsel", action="store_true")
    ap.add_argument("--sysex", action="store_true",
                    help="print the command as MIDI SysEx and exit (no port is opened)")
    ap.add_argument("command", nargs="*")
    args = ap.parse_args()

    if args.sysex:
        print(sysex(" ".join(args.command)))
        return

    path = args.port or find_port()
    if args.bootsel:
        bootsel(path)
        return

    port = Port(path)
    try:
        if args.command:
            reply, events = port.command(" ".join(args.command))
            for e in events:
                print(e)
            print(reply)
            if reply.startswith("ERR"):
                sys.exit(1)
        if args.listen:
            end = time.monotonic() + args.listen
            while time.monotonic() < end:
                line = port.read_line(end - time.monotonic())
                if line is not None:
                    print(line, flush=True)
    finally:
        port.close()


if __name__ == "__main__":
    main()
