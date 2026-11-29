#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""One socket receives, transmits and receives again on apps/vrt_49_2.

The test of the half duplex switch by a single subscriber (the old host tools are two sockets and end
their subscription at the end of a run; this one holds it): subscribe (the board streams I/Q), count the data
packets and their continuity, ask for a transmit run (TXGO, RF off, no sample packets: the run is
ended by TXEN, or by itself: a run without sample packets ends after 150 ms), watch the board go quiet,
and see the stream come back on the same subscription, as often as asked.

    hdx_cycle.py --to <the board's link-local address> --iface <the host's interface> --cycles 5 --rx-seconds 5

Each cycle prints: the TXAK code and the time it took, the data packets seen while the run goes on (must be
none), the milliseconds from TXGO to the first data packet of the returning stream, and the packets and
losses of the stream afterwards (the 4 bit packet count of the data packets must run on without a jump).
Exit status 0 when every cycle was clean.

The VITA 49.2 words used: bits 31..28 of the first word are the packet type (1: IF data with stream ID, 4:
IF context), 19..16 the packet count. Not a receiver: the samples are not looked at.
"""

import argparse
import select
import socket
import struct
import sys
import time

PORT = 4992


def log(msg):
    print(f"{time.monotonic() - T0:8.3f} {msg}", flush=True)


RCVBUF = 8 << 20  # the receive buffer asked for: a 20 MS/s stream is 40 MB/s


class Client:
    def __init__(self, to, iface, port):
        self.addr = (to, port, 0, socket.if_nametoindex(iface))
        self.s = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, RCVBUF)
        # the kernel clamps the request to net.core.rmem_max (Linux reports twice what it keeps); a smaller buffer
        # loses packets of the 20 MS/s stream in a burst of the host's scheduler, and the cycle then says "lost"
        got = self.s.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF)
        kept = got // 2 if sys.platform.startswith("linux") else got
        if kept < RCVBUF:
            log(f"warning: the socket's receive buffer is {kept} bytes, not the {RCVBUF} asked for: raise "
                f"net.core.rmem_max (sysctl, as root) or expect lost packets that are the host's")
        self.s.bind(("::", 0))
        self.cookie = None
        self.last_renew = 0.0
        self.data_pkts = 0
        self.lost = 0
        self.expect = None
        self.first_data = None
        self.ctx = 0
        self.status = 0

    def send(self, b):
        self.s.sendto(b, self.addr)

    def subscribe(self, tmo=3.0):
        end = time.monotonic() + tmo
        while time.monotonic() < end:
            self.send(b"VRTS")
            m = self.recv(0.3)
            if m and m[:4] == b"VRTC" and len(m) == 12:
                self.cookie = m[4:12]
                break
        else:
            raise SystemExit("no cookie: is the board there?")
        self.send(b"VRTS" + self.cookie)
        m = self.recv(1.0)
        if m == b"VRTB":
            raise SystemExit("the board is busy (VRTB): another host is subscribed")
        self.last_renew = time.monotonic()

    def renew(self):
        if time.monotonic() - self.last_renew >= 1.0:
            self.send(b"VRTS" + self.cookie)
            self.last_renew = time.monotonic()

    def recv(self, tmo):
        """Next datagram that is not a data packet (those are counted), or None."""
        end = time.monotonic() + tmo
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return None
            r, _, _ = select.select([self.s], [], [], left)
            if not r:
                return None
            try:
                d, _ = self.s.recvfrom(2048)
            except BlockingIOError:
                continue
            if self.count(d):
                continue
            return d

    def count(self, d):
        """True if d was a VITA data or context packet (counted), False for anything else."""
        if len(d) < 20 or d[:4] in (b"VRTC", b"VRTK", b"VRTB", b"TXAK", b"TXST", b"TXPO"):
            if d[:4] == b"TXST":
                self.status += 1
                return True
            return False
        w0 = struct.unpack_from(">I", d)[0]
        typ, cnt = w0 >> 28, (w0 >> 16) & 0xF
        if typ == 4:
            self.ctx += 1
            return True
        if typ not in (1, 3):
            return False
        now = time.monotonic()
        if self.first_data is None:
            self.first_data = now
        self.data_pkts += 1
        if self.expect is not None and cnt != self.expect:
            self.lost += (cnt - self.expect) & 0xF
        self.expect = (cnt + 1) & 0xF
        return True

    def restart_count(self):
        self.data_pkts = self.lost = 0
        self.expect = None
        self.first_data = None

    def listen(self, secs):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            self.renew()
            self.recv(min(0.2, max(0.0, end - time.monotonic())))

    def txgo(self, rate, nonce, secs=3600):
        self.send(b"TXGO" + self.cookie + struct.pack(">BBHII", rate, 0, 0, secs, nonce))
        t = time.monotonic()
        end = t + 3.0
        while time.monotonic() < end:
            self.renew()
            m = self.recv(0.2)
            if m and m[:4] == b"TXAK" and len(m) == 28:
                nonce_, code, flags, sid = struct.unpack_from(">IHHI", m, 4)
                return code, time.monotonic() - t, sid
        return None, 3.0, 0

    def txen(self, nonce):
        self.send(b"TXEN" + self.cookie + struct.pack(">I", nonce))

    def stop(self):
        self.send(b"VRTX" + self.cookie)


def main():
    global T0
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--to", required=True, help="the board's address (IPv6 link-local)")
    ap.add_argument("--iface", required=True)
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--cycles", type=int, default=3)
    ap.add_argument("--rx-seconds", type=float, default=5.0)
    ap.add_argument("--tx-seconds", type=float, default=0.12, help="how long the run is watched for stray data packets")
    ap.add_argument("--end", choices=("txen", "nodata", "alternate"), default="alternate",
                    help="how the run ends: TXEN, or by itself (no sample packets for 150 ms)")
    ap.add_argument("--rate", type=int, default=20, help="TX rate MS/s")
    args = ap.parse_args()
    T0 = time.monotonic()
    c = Client(args.to, args.iface, args.port)
    c.subscribe()
    log("subscribed")
    bad = 0
    c.listen(args.rx_seconds)
    log(f"rx: {c.data_pkts} data packets, {c.lost} lost, {c.ctx} contexts")
    if c.data_pkts == 0 or c.lost != 0:
        bad += 1
    for n in range(1, args.cycles + 1):
        end = args.end if args.end != "alternate" else ("txen" if n % 2 else "nodata")
        c.restart_count()
        t_go = time.monotonic()
        code, dt, sid = c.txgo(args.rate, n)
        log(f"cycle {n}: TXGO answered code {code} in {dt * 1000:.1f} ms, stream ID 0x{sid:08x}")
        if code != 0:
            bad += 1
            break
        # the stream is quiet while the run goes on (the receive packets of the TXGO's own round trip are not counted)
        c.restart_count()
        c.listen(args.tx_seconds)
        in_tx = c.data_pkts
        log(f"cycle {n}: during the run ({args.tx_seconds * 1000:.0f} ms) {in_tx} data packets, {c.status} statuses")
        if in_tx != 0:
            bad += 1
        if end == "txen":
            c.txen(n)
        # a run without sample packets ends by itself (150 ms of silence); TXEN ends it at once
        wait_until = time.monotonic() + 5.0
        while c.first_data is None and time.monotonic() < wait_until:
            c.renew()
            c.recv(0.05)
        back = (c.first_data - t_go) * 1000 if c.first_data else None
        log(f"cycle {n}: run ended by {end}; the stream came back {back and round(back)} ms after TXGO")
        c.listen(args.rx_seconds)
        log(f"cycle {n}: {c.data_pkts} data packets after it, {c.lost} lost, {c.ctx} contexts")
        if c.first_data is None or c.data_pkts == 0 or c.lost != 0:
            bad += 1
    c.stop()
    log("VRTX sent; " + ("CLEAN" if bad == 0 else f"{bad} problems"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
