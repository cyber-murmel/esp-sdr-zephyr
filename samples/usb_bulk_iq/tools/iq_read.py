#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read the usb_bulk_iq stream from the board and print the byte rate.

Reads --bytes or --seconds of the vendor bulk IN endpoint (the board sends little endian int16
I/Q pairs, I0 Q0 I1 Q1 ..., full scale 16384), prints how much arrived and at what rate, and
with --out writes the bytes to a file (numpy.fromfile(f, "<i2").reshape(-1, 2) reads it back).

  python3 iq_read.py --seconds 5
  python3 iq_read.py --bytes 4000000 --out iq.bin

Needs pyusb (python3-usb, in the nix shell) and permission to open the device (a udev rule, or
sudo). The device is 2fe3:0006, product "zsdr usb_bulk_iq".
"""

import argparse
import sys
import time

try:
    import usb.core
    import usb.util
except ImportError:
    sys.exit("pyusb is needed (python3-usb)")

VID, PID = 0x2FE3, 0x0006
PRODUCT = "zsdr usb_bulk_iq"
OLD_PRODUCT = "ESP-SDR usb_bulk_iq"  # firmware from before the rename
BLOCK = 4096


def find_device():
    denied = False
    for dev in usb.core.find(find_all=True, idVendor=VID, idProduct=PID):
        try:
            if usb.util.get_string(dev, dev.iProduct) in (PRODUCT, OLD_PRODUCT):
                return dev
        except usb.core.USBError:
            denied = True
    if denied:
        sys.exit("%04x:%04x is there but cannot be opened: permission? "
                 "(the udev rules of doc/apps/build-and-flash.md, \"USB IDs and host access\")"
                 % (VID, PID))
    return None


def open_bulk_in(dev):
    """Claim the vendor interface; return (interface number, IN endpoint)."""
    for intf in dev.get_active_configuration():
        if intf.bInterfaceClass != 0xFF:
            continue
        for ep in intf:
            if usb.util.endpoint_direction(ep.bEndpointAddress) == usb.util.ENDPOINT_IN:
                usb.util.claim_interface(dev, intf.bInterfaceNumber)
                return intf.bInterfaceNumber, ep
    sys.exit("no vendor bulk IN interface")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--bytes", type=int, help="stop after this many bytes")
    ap.add_argument("--seconds", type=float, help="stop after this long (default 5)")
    ap.add_argument("--out", help="write the samples to this file")
    args = ap.parse_args()
    if args.bytes is None and args.seconds is None:
        args.seconds = 5.0

    dev = find_device()
    if dev is None:
        sys.exit("no %s on the bus" % PRODUCT)
    intf, ep = open_bulk_in(dev)
    out = open(args.out, "wb") if args.out else None
    total = 0
    t0 = time.monotonic()
    try:
        # The board streams while the device is configured. Each 4096 byte block ends with a
        # zero-length packet, so a read returns after one block; read one block at a time.
        while True:
            if args.bytes is not None and total >= args.bytes:
                break
            if args.seconds is not None and time.monotonic() - t0 >= args.seconds:
                break
            try:
                data = ep.read(BLOCK, timeout=2000)
            except usb.core.USBTimeoutError:
                sys.exit("no data for 2 s: is the board streaming?")
            if args.bytes is not None:
                data = data[:args.bytes - total]
            total += len(data)
            if out:
                out.write(bytes(data))
    finally:
        dt = time.monotonic() - t0
        usb.util.release_interface(dev, intf)
        usb.util.dispose_resources(dev)
        if out:
            out.close()
    print("%d bytes in %.2f s: %.1f kB/s, %.1f kS/s of I/Q pairs"
          % (total, dt, total / dt / 1e3, total / 4 / dt / 1e3))


if __name__ == "__main__":
    main()
