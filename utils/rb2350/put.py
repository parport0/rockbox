#!/usr/bin/env python3
#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
# KIND, either express or implied.
#
"""Stores a file on the SD card of an RB2350. Uses the USB console.

This program needs the Python package pyserial. The firmware of the player must
contain the USB console (configure option --usb-console).

The player does not overwrite existing files."""

import argparse
import glob
import sys
import time
import zlib

import serial

PORTS = "/dev/serial/by-id/usb-Rockbox_RB2350*console*"


def find_port():
    ports = glob.glob(PORTS)
    if len(ports) != 1:
        sys.exit(f"expected one player, found {len(ports)}; use --port")
    return ports[0]


def wait_for_reply(port, timeout):
    """Waits for the next answer to the command "put".

    timeout: in seconds. After this time, the program exits with an error.
    Returns the text after "put: "."""
    received = b""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        received += port.read(4096)
        for line in received.split(b"\n")[:-1]:
            if b"] put: " in line:
                return line.split(b"] put: ")[1].decode("utf-8", "replace").strip()
    sys.exit("no answer from the player")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--port", help="the serial port of the player")
    parser.add_argument("file", help="the file to send")
    parser.add_argument("path", help="its absolute path on the player")
    args = parser.parse_args()

    if not args.path.startswith("/"):
        parser.error("the path on the player has to start with /")
    with open(args.file, "rb") as file:
        data = file.read()

    with serial.Serial(args.port or find_port(), 115200, timeout=0.05,
                       write_timeout=20) as port:
        # The player first sends its old output. This can contain answers to
        # earlier commands, so ignore it.
        quiet_since = time.monotonic()
        while time.monotonic() - quiet_since < 0.5:
            if port.read(4096):
                quiet_since = time.monotonic()

        port.write(b"\nput %d %08x %s\n" % (len(data), zlib.crc32(data),
                                            args.path.encode()))
        reply = wait_for_reply(port, 8)
        if reply == "ready":
            start = time.monotonic()
            # write_timeout is the limit for one call of write(). A large file
            # takes longer, so send it in blocks.

            for i in range(0, len(data), 65536):
                port.write(data[i:i + 65536])
            reply = wait_for_reply(port, 20)
            if reply.startswith("done"):
                seconds = time.monotonic() - start
                print(f"{len(data) // 1024} KB in {seconds:.1f} s")

    print(reply)
    sys.exit(not reply.startswith("done"))


if __name__ == "__main__":
    main()
