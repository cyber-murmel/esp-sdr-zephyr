#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fallback of vrt_udp.c for a few MS/s: subscribe ("VRTS", the board's "VRTC" + cookie, "VRTS" + cookie), renew, check the packet counter and
the sample index, write cs8 with zeros in the gaps. No settings: use vrt_udp for those.

The items of the data packets are what the context packets' payload format says (CIF0 bit 15): 8 bit (int8 I,Q pairs,
2 bytes a sample) or, at 80 MS/s, 4 bit (one byte a sample, I in the high nibble and Q in the low one, each signed 4 bit).
The output is int8 I,Q pairs either way (a 4 bit item sign extended and times 16); --raw writes the packets' sample bytes
as they are. Samples and losses are counted in samples. (Python keeps up with a few MS/s at most: 80 MS/s is vrt_udp's.)

Usage: vrt_udp.py <board address> [-p 4992] [-t seconds] [-o file] [--raw]
"""
import argparse
import socket
import struct
import sys
import time

sys.path.insert(0, __import__("os").path.join(__import__("os").path.dirname(__file__), "..", "..", "stream", "tools"))
from vrt_rx import parse  # noqa: E402  (the stream app's packet parser)

_I = bytes(b & 0xF0 for b in range(256))          # a 4 bit sample byte: I, the high nibble, as an int8 (times 16)
_Q = bytes((b << 4) & 0xFF for b in range(256))   # and Q, the low nibble


def item_bits(word0):
    """Bits per item of a payload format's first word: 8 (item sizes 7/7) or 4 (3/3) of a link efficient, complex
    cartesian, signed fixed point format without tags or repeats, else 0 (the layouts of the board are those two)."""
    packing, roc, dif, tags = word0 >> 31 & 1, word0 >> 29 & 3, word0 >> 24 & 0x1F, word0 & 0x00FFF000
    pack_size, item_size = word0 >> 6 & 0x3F, word0 & 0x3F
    if packing != 1 or roc != 1 or dif != 0 or tags or pack_size != item_size:
        return 0
    return {7: 8, 3: 4}.get(item_size, 0)


def unpack4(body):
    """4 bit samples (one byte each, I high nibble, Q low) to int8 I,Q pairs: each nibble sign extended, times 16."""
    out = bytearray(2 * len(body))
    out[0::2] = body.translate(_I)
    out[1::2] = body.translate(_Q)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host")
    ap.add_argument("-p", "--port", type=int, default=4992)
    ap.add_argument("-t", "--seconds", type=float, default=0)
    ap.add_argument("-o", "--out")
    ap.add_argument("--raw", action="store_true", help="write the packets' sample bytes as they are (4 bit items: one byte a sample)")
    a = ap.parse_args()
    ai = socket.getaddrinfo(a.host, a.port, type=socket.SOCK_DGRAM)
    ai = sorted(ai, key=lambda x: x[0] != socket.AF_INET6)[0]
    s = socket.socket(ai[0], socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
    s.connect(ai[4])
    s.settimeout(0.25)
    out = open(a.out, "wb") if a.out else None
    rate = 0.0
    failed_epoch = None     # the epoch of the failed run that was warned of (once per epoch)
    bits = 8        # bits per item in force: a context without the payload format is the 8 bit layout
    last = None
    nxt = None
    pk = lost = board = samples = restarts = 0
    start = renew = time.monotonic()
    cookie = None
    s.send(b"VRTS")
    while not a.seconds or time.monotonic() - start < a.seconds:
        if time.monotonic() - renew >= 0.25:
            s.send(b"VRTS" + cookie if cookie else b"VRTS")
            renew = time.monotonic()
        try:
            d = s.recv(65536)
        except (socket.timeout, ConnectionRefusedError):    # a board that is gone answers with ICMP: as vrt_udp.c, go on
            continue
        if d[:3] == b"VRT":
            if d[:4] == b"VRTC" and len(d) == 12:
                cookie = d[4:]
            elif d[:4] == b"VRTB":
                print("vrt_udp.py: another host has the stream", file=sys.stderr)
                return 3
            continue
        try:
            p = parse(d)
        except (ValueError, struct.error):
            continue
        if p["type"] in (4, 5):
            sev = p.get("state_event")
            if sev is not None and sev >> 30 & 1 and not sev >> 18 & 1:
                # the board's ring gave up starting this run: Valid Data enabled and clear, no data follows
                if failed_epoch != sev & 0xFF:
                    failed_epoch = sev & 0xFF
                    print("vrt_udp.py: WARNING: the board says that its run of epoch %d (rate %.0f S/s) does not start: its context has "
                          "the Valid Data indicator enabled and clear, no data follows; set other settings"
                          % (failed_epoch, p.get("sample_rate", 0)), file=sys.stderr)
                continue
            failed_epoch = None
            rate = p.get("sample_rate", rate)
            bits = item_bits(p["payload_format"] >> 32) if "payload_format" in p else 8
            continue
        if p["type"] != 1 or not rate or not bits:
            continue
        pk += 1
        t = p["trailer_word"]
        loss = bool(t >> 24 & 1 and t >> 12 & 1)
        idx = p["seconds"] * int(rate) + (p["fraction"] * int(rate) + 500000000000) // 1000000000000
        if last is not None and (p["count"] - last) & 15 != 1:
            lost += 1
        last = p["count"]
        body = p["body"]
        n = len(body) if bits == 4 else len(body) // 2         # samples in the packet
        # a gap is zeros for the samples that are missing: 2 bytes each, or 1 in a raw 4 bit file
        zero_bytes = 1 if a.raw and bits == 4 else 2
        if nxt is not None and idx > nxt + int(rate) * 5:
            # more than 5 s ahead: a restart of the board or the stream, not a gap to fill with zeros
            restarts += 1
            print("vrt_udp.py: the time axis jumped %d samples: a restart" % (idx - nxt), file=sys.stderr)
        elif nxt is not None and idx > nxt:
            if loss:
                board += idx - nxt
            if out:
                out.write(bytes(zero_bytes * (idx - nxt)))
        nxt = idx + n
        samples += n
        if out:
            out.write(unpack4(body) if bits == 4 and not a.raw else body)
    if cookie:
        s.send(b"VRTX" + cookie)
    print(f"vrt_udp.py: {pk} packets, {samples} samples, counter gaps {lost}, board drops {board} samples, restarts {restarts}",
          file=sys.stderr)
    return 0 if pk and not lost and not board and not restarts else 1


if __name__ == "__main__":
    sys.exit(main())
