#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A fake S31 board and a stand-in for vrt_udp, for tests without hardware.

  fake_vrt.py serve [--port P] [--rate R] [--tone HZ] [--drop 50-52,200] [--packets N] [--pps N]
      plays the board side of the cookie handshake (VRTS, VRTC, VRTS + cookie, VRTK; VRTB, VRTT, VRTX), then sends VRT context and signal data packets
      (cs8, a complex tone) to the subscriber. Packets listed by --drop are numbered
      but not sent, which is how a real loss looks to the receiver. At 80 MS/s (--rate 80e6) the items are 4 bit as the
      board's are (the context's payload format says 3/3; one byte a sample, I high nibble, Q low, twice the samples in a
      packet; Python cannot keep real time at that rate: give --pps).
  fake_vrt.py vrt_udp HOST:PORT [-r rate] [-f freq] [-g gain|auto] [-t seconds] [-o file|-]
      the command line of the C receiver: writes raw cs8 with gaps zero filled, status on stderr.
"""
import argparse
import hashlib
import socket
import struct
import sys
import time

import numpy as np

STREAM_ID = 0x5D5D0001
SPP = 720                      # samples per packet: 1440 byte payload, LAN MTU 1492 (20 byte header, 4 byte trailer)
RATE_4BIT = 80e6               # the board's 4+4 bit mode: 4 bit items, one byte a sample, so 2 * SPP samples in a packet
FORMAT_I8, FORMAT_I4 = 0xA00001C7, 0xA00000C3   # payload format word 0: link efficient, complex cartesian, signed, sizes 7/7 and 3/3
Q20 = 1 << 20


def data_packet(count, sec, ps, payload, lost=False):
    """Type 1 (data with stream ID), trailer, TSI=UTC, TSF=real time; trailer bit 24/12 = sample loss."""
    words = 1 + 1 + 1 + 2 + len(payload) // 4 + 1
    hdr = 1 << 28 | 1 << 26 | 1 << 22 | 3 << 20 | (count & 15) << 16 | words
    trailer = (1 << 24 | 1 << 12) if lost else 0
    return struct.pack(">IIIQ", hdr, STREAM_ID, sec, ps) + payload + struct.pack(">I", trailer)


def context_packet(count, freq, rate, gain=-1, sec=0, ps=0, changed=True, epoch=0, failed=False):
    """The board's context packet, field for field as vrt_cmd_context() builds it with libvrt: type 4,
    nd0, TSI other, TSF real time, CIF0 (change, bandwidth, rf frequency, gain, sample rate, state and event with the settings epoch in
    its bits 7..0, payload format,
    CIF1 enable), CIF1 (v49 spec compliance), the fields in that order, the spec word last (4: VITA 49.2).
    Frequencies in Q44.20 Hz, gain Q9.7, payload format link efficient complex cartesian signed, 8 bit items (4 bit at
    80 MS/s). failed: the context of a run that does not start (vrt_cmd_context_failed(): the state and event word has the
    Valid Data indicator enabled, bit 30, and clear, bit 18)."""
    q = lambda hz: list(struct.unpack(">II", struct.pack(">q", round(hz * Q20))))
    cif0 = changed << 31 | 1 << 29 | 1 << 27 | 1 << 23 | 1 << 21 | 1 << 16 | 1 << 15 | 1 << 1
    words = [STREAM_ID, sec, ps >> 32, ps & 0xFFFFFFFF, cif0, 1 << 3] + q(rate) + q(freq) + \
        [round(gain * 128) & 0xFFFF] + q(rate) + [(epoch & 0xFF) | failed << 30, FORMAT_I4 if rate == RATE_4BIT else FORMAT_I8, 0, 4]
    hdr = 4 << 28 | 1 << 25 | 3 << 22 | 2 << 20 | (count & 15) << 16 | (1 + len(words))
    return struct.pack(f">{1 + len(words)}I", hdr, *words)


def decode_command(pkt):
    """(freq, gain, rate) of a command packet, None where absent (CIF0 bits 27, 23, 21)."""
    w = struct.unpack(f">{len(pkt) // 4}I", pkt)
    cif0, i, out = w[4], 5, []
    for bit, n in ((27, 2), (23, 1), (21, 2)):
        if cif0 >> bit & 1:
            raw = w[i] if n == 1 else struct.unpack(">q", struct.pack(">II", w[i], w[i + 1]))[0]
            out.append(((raw - (raw >> 15 & 1) * 65536) / 128 if n == 1 else raw / Q20))
            i += n
        else:
            out.append(None)
    return tuple(out)


RATES = (80e6, 40e6, 20e6, 16e6, 10e6, 8e6, 5e6, 4e6, 3.2e6, 2.5e6, 2e6, 1.6e6, 1.25e6, 1e6, 0.8e6, 0.64e6)
FREQ_RANGE, GAIN_MAX = (2.2e9, 2.9e9), 71           # src/rx_radio.c; 71 is what the S31 reports at boot
OUT_OF_RANGE = 0x10000000


def ack_packet(message_id, executed, errors=None, validation=False):
    """The execution acknowledge of ctl.c send_ack(): CAM execution (bit 19), executed (bit 10) and, when
    the command asked for error words and some setting is refused, errors (bit 16), EIF0 and one response
    word per refused field (CIF0 order: rf frequency 27, gain 23, sample rate 21, payload format 15). With
    validation the acknowledge is a validation one (CAM bit 20, no executed): the answer to a dry run."""
    errors = errors or {}
    bits = {"freq": 27, "gain": 23, "rate": 21, "format": 15}
    eif0 = sum(1 << bits[k] for k in errors)
    cam = 1 << 20 if validation else 1 << 19 | executed << 10
    words = [STREAM_ID, cam | bool(errors) << 16, message_id]
    if errors:
        words += [eif0] + [OUT_OF_RANGE for k in sorted(errors, key=lambda k: -bits[k])]
    return struct.pack(f">{1 + len(words)}I", 6 << 28 | 1 << 26 | (1 + len(words)), *words)


NO_80 = False       # --no-80: an image without the 4+4 bit mode, which refuses 80e6 as any rate it does not have
FAIL_RATE = 0       # --fail-rate R: a run at that rate does not start (the board's ring gave up: no data, the failed run's context)
LEGACY = False      # --legacy: the board before the probe for 80 MS/s: it drops the commands of a host that is not the subscriber


def command_format(pkt):
    """The payload format word 0 of a command packet (CIF0 bit 15, after the fields of bits 27, 23, 21), None if absent."""
    w = struct.unpack(f">{len(pkt) // 4}I", pkt)
    cif0, i = w[4], 5 + 2 * (w[4] >> 27 & 1) + (w[4] >> 23 & 1) + 2 * (w[4] >> 21 & 1)
    return w[i] if cif0 >> 15 & 1 else None


def query_ack_packet(message_id, freq, rate, gain=-1, epoch=0):
    """The query-state acknowledge of src/vrt_cmd.c send_ack(): CAM query state (bit 18), then the fields of a context
    (CIF0 bits 27, 23, 21, 16 and 15: frequency, gain, rate, the settings epoch, the payload format of the rate)."""
    q = lambda hz: list(struct.unpack(">II", struct.pack(">q", round(hz * Q20))))
    cif0 = 1 << 27 | 1 << 23 | 1 << 21 | 1 << 16 | 1 << 15
    words = [STREAM_ID, 1 << 18, message_id, cif0] + q(freq) + [round(gain * 128) & 0xFFFF] + q(rate) \
        + [epoch & 0xFF, FORMAT_I4 if rate == RATE_4BIT else FORMAT_I8, 0]
    return struct.pack(f">{1 + len(words)}I", 6 << 28 | 1 << 26 | (1 + len(words)), *words)


def is_query(d):
    """A query of the state alone (CAM query state, nothing else asked, no settings)."""
    w = struct.unpack(f">{len(d) // 4}I", d)
    return len(w) >= 5 and bool(w[2] >> 18 & 1) and not w[2] >> 19 & 1 and not w[2] >> 20 & 1 and w[4] == 0


class Budget:
    """The firmware's limits on a host that is not the subscriber (ctl_proto_query_ok and the dry run's own, ctlproto.c): two
    a second from a source IP address (not its port) and ten in all, counted apart for queries and for dry runs."""

    def __init__(self):
        self.ip = {}                       # source IP: [window start, queries, dry runs]
        self.win, self.n = 0.0, {"query": 0, "probe": 0}

    def ok(self, addr, kind):
        now = time.monotonic()
        if now - self.win >= 1.0:
            self.win, self.n = now, {"query": 0, "probe": 0}
        w = self.ip.setdefault(addr[0], [now, 0, 0])
        if now - w[0] >= 1.0:
            w[:] = [now, 0, 0]
        i = 1 if kind == "query" else 2
        w[i] += 1
        if w[i] > 2:                       # this source is over its budget: the ask does not count in the ten in all
            return False                   # (ctlproto.c: src_limit() && limit(), vrt_sim: the same short circuit)
        self.n[kind] += 1
        return self.n[kind] <= 10


def probe_packet(message_id=7):
    """The SoapySDR module's probe for 80 MS/s (osmosdr/soapy/vrt_wire.h buildProbe80): a dry run with a validation acknowledge and
    the error words asked for, the sample rate 80e6 and the 4 bit payload format."""
    words = [STREAM_ID, 0x00910000, message_id, 1 << 21 | 1 << 15] + list(struct.unpack(">II", struct.pack(">q", round(80e6 * Q20)))) \
        + [FORMAT_I4, 0]
    return struct.pack(f">{1 + len(words)}I", 6 << 28 | (1 + len(words)), *words)


def is_probe(d):
    """A dry run (action mode 1) that asks for a validation acknowledge (CAM bit 20) and nothing else."""
    cam = struct.unpack(">I", d[8:12])[0]
    return bool(cam >> 20 & 1) and cam >> 23 & 3 == 1 and not cam >> 19 & 1 and not cam >> 18 & 1


def answer_probe(s, d, addr):
    """handle_command() for a dry run, whoever sends it (a host that is not the subscriber too, as the firmware's query budget
    allows): the fields are checked as for an execute and a validation acknowledge answers, no errors when it takes them,
    nothing is applied. The rate must be in the list (80e6 not with --no-80) and the payload format that of the rate."""
    cam, mid = struct.unpack(">II", d[8:16])
    _, _, rate = decode_command(d)
    fmt = command_format(d)
    bad = {}
    if rate is not None and (rate not in RATES or (NO_80 and rate == RATE_4BIT)):
        bad["rate"] = rate
    if fmt is not None and fmt != (FORMAT_I4 if rate == RATE_4BIT and "rate" not in bad else FORMAT_I8):
        bad["format"] = fmt
    s.sendto(ack_packet(mid, False, bad if cam >> 16 & 1 else None, validation=True), addr)


def answer_command(s, d, addr, ctx):
    """handle_command() of src/vrt_cmd.c for the subscriber: refuse a frequency out of range or not whole, a
    gain not -1 or a whole index in range, a rate not in the list; execute only when nothing is refused
    (permit_errors, CAM bit 25, executes the rest); acknowledge with executed and the error words."""
    cam, mid = struct.unpack(">II", d[8:16])
    freq, gain, rate = decode_command(d)
    bad = {}
    if freq is not None and not (FREQ_RANGE[0] <= freq <= FREQ_RANGE[1] and freq == int(freq)):
        bad["freq"] = freq
    if gain is not None and not (gain == -1 or (gain == int(gain) and 0 <= gain <= GAIN_MAX)):
        bad["gain"] = gain
    if rate is not None and (rate not in RATES or (NO_80 and rate == RATE_4BIT)):
        bad["rate"] = rate
    executed = (not bad or bool(cam >> 25 & 1)) and cam >> 23 & 3 == 2       # only the action mode execute applies anything
    if executed:
        changed = False
        for key, v in (("freq", freq), ("gain", gain), ("rate", rate)):
            if v is not None and key not in bad:
                changed |= ctx[key] != v
                ctx[key] = v
        if changed:                                          # an accepted change that restarts the ring: the settings epoch
            ctx["epoch"] = (ctx["epoch"] + 1) & 0xFF
    if cam >> 19 & 1:                                        # execution acknowledge wanted
        s.sendto(ack_packet(mid, executed, bad if cam >> 16 & 1 else None), addr)
    if cam >> 20 & 1 and not LEGACY:                         # validation acknowledge wanted (a dry run): the board before the probe has none
        s.sendto(ack_packet(mid, False, bad if cam >> 16 & 1 else None, validation=True), addr)
    if executed:
        s.sendto(context_packet(0, **ctx, failed=bool(FAIL_RATE) and ctx["rate"] == FAIL_RATE), addr)
    print("fake_vrt: command", decode_command(d), "refused" if bad else "executed", sorted(bad), file=sys.stderr, flush=True)


def tone_block(n0, n, tone, rate, amp=0.5, bits=8):
    """Payload of samples n0..n0+n of exp(j 2 pi tone t), amplitude amp of full scale: cs8 (128), or at 4 bit one
    byte a sample, I in the high nibble and Q in the low one (signed, full scale 8)."""
    ph = 2 * np.pi * tone / rate * (np.arange(n0, n0 + n) % round(rate / np.gcd(round(rate), round(tone))))
    if bits == 4:
        i = np.clip(np.round(amp * 8 * np.cos(ph)), -8, 7).astype(np.int8)
        q = np.clip(np.round(amp * 8 * np.sin(ph)), -8, 7).astype(np.int8)
        return (((i & 0xF) << 4) | (q & 0xF)).astype(np.uint8).tobytes()
    iq = np.empty(2 * n, np.int8)
    iq[0::2] = np.round(amp * 128 * np.cos(ph))
    iq[1::2] = np.round(amp * 128 * np.sin(ph))
    return iq.tobytes()


def parse_map(spec):
    """"100:3,200:1" to {100: 3, 200: 1}"""
    return {int(k): int(v) for k, _, v in (p.partition(":") for p in spec.split(",") if p)}


def parse_drop(spec):
    out = set()
    for part in filter(None, spec.split(",")):
        a, _, b = part.partition("-")
        out.update(range(int(a), int(b or a) + 1))
    return out


def cookie_of(addr):
    return hashlib.blake2b(repr(addr).encode(), digest_size=8).digest()


def serve(a):
    """The board side: VRTS -> VRTC + cookie; VRTS + cookie subscribes (VRTK) or renews or says VRTB;
    VRTT + cookie takes over; VRTX + cookie stops. --other-host: someone else holds the stream."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 8 << 20)
    s.bind(("127.0.0.1", a.port))
    sub = ("127.0.0.1", 1) if a.other_host else None
    ctx = {"freq": a.freq, "rate": a.rate, "gain": -1, "epoch": 0}
    budget = Budget()

    def control(d, addr):
        nonlocal sub
        if d[:1] and d[0] >> 4 == 6:
            if addr == sub:                                  # a command from the subscriber
                answer_command(s, d, addr, ctx)
            elif is_probe(d):                                # a dry run of another host (the board before it is silent)
                if not LEGACY and budget.ok(addr, "probe"):
                    answer_probe(s, d, addr)
            elif is_query(d):                                # a query of another host: the state, under the query budget
                if budget.ok(addr, "query"):
                    mid = struct.unpack(">I", d[12:16])[0]
                    s.sendto(query_ack_packet(mid, ctx["freq"], ctx["rate"], ctx["gain"], ctx["epoch"]), addr)
            return
        verb, ck = d[:4], d[4:]
        if verb == b"VRTS" and ck != cookie_of(addr):            # no cookie or a stale one
            s.sendto(b"VRTC" + cookie_of(addr), addr)
        elif ck != cookie_of(addr):
            pass
        elif verb == b"VRTX" and sub == addr:
            sub = None
        elif verb == b"VRTT" or (verb == b"VRTS" and sub is None):
            sub = addr
            s.sendto(b"VRTK", addr)
        elif verb == b"VRTS" and sub != addr:
            s.sendto(b"VRTB", addr)

    while sub is None or sub[1] == 1:                  # until a host holds the stream (not the pretend one)
        control(*s.recvfrom(64))
    dest = sub
    # A run is the stream at one rate: its packets have that rate's item width (4 bit at 80 MS/s, else 8 bit), its time
    # starts where the last run's ended, and a command that sets another rate (answer_command) starts the next one.
    cur = None
    base_ps, i0, bits, spp, pps, period = 100 * 10**12, 0, 8, SPP, 0.0, 1
    cache, shift, offset, late = {}, 0, 0, []
    s.sendto(context_packet(0, **ctx, failed=bool(FAIL_RATE) and ctx["rate"] == FAIL_RATE), dest)
    s.setblocking(False)
    due = last_failed = t_start = time.perf_counter()
    refailed = False
    for i in range(a.packets):
        try:                                       # renewals are read; VRTX + cookie stops the stream
            while True:
                control(*s.recvfrom(64))
                if sub is None:
                    return
        except BlockingIOError:
            pass
        if ctx["rate"] != cur:
            if cur is not None:                    # the old run's end is the new one's start
                base_ps += ((i - i0) * spp + shift + offset) * 10**12 // round(cur)
            cur, i0, shift, offset, cache = ctx["rate"], i, 0, 0, {}
            bits = 4 if cur == RATE_4BIT else 8
            spp = SPP * (2 if bits == 4 else 1)    # samples in a packet: the same 1440 bytes at 4 bit
            pps = a.pps or cur / spp
            period = round(cur / np.gcd(round(cur), round(a.tone)))
        while time.perf_counter() < due:
            time.sleep(max(0, min(0.0005, due - time.perf_counter() - 0.0002)))
        due += 1 / pps
        if FAIL_RATE and ctx["rate"] == FAIL_RATE:  # the ring gave up: no data, the failed run's context once a second
            if a.refail and not refailed and time.perf_counter() - t_start >= a.refail:
                refailed = True                    # the settings changed (by another host, say): the next run fails too, its epoch
                ctx["epoch"] = (ctx["epoch"] + 1) & 0xFF
                last_failed = 0.0
            if time.perf_counter() - last_failed >= 1.0:
                s.sendto(context_packet(0, **ctx, changed=False, failed=True), dest)
                last_failed = time.perf_counter()
            continue
        if i == a.evict:                           # another host takes the stream: VRTB to our renewals
            sub = ("127.0.0.1", 1)
        shift += a.jump.get(i, 0) * spp
        offset += a.restart.get(i, 0) * round(cur)
        if i in a.drop or sub != dest:
            continue
        m = (i - i0) * spp + shift                 # the tone's sample index: jumps skip samples, restarts do not
        if m % period not in cache:
            cache[m % period] = tone_block(m, spp, a.tone, cur, bits=bits)
        sec, ps = divmod(base_ps + (m + offset) * 10**12 // round(cur), 10**12)
        out = [data_packet(i, sec, ps, cache[m % period])]
        if i == a.swap:                            # arrives after the next one
            late = out
            continue
        s.sendto(out[0], dest)
        if late:
            s.sendto(late[0], dest)
            late = []
        if i % 1000 == 999:
            s.sendto(context_packet(i // 1000, **ctx, changed=False), dest)
    time.sleep(0.2)
    if not a.no_end:
        s.sendto(b"", dest)    # end marker the stand-in understands: an empty datagram


def context_bits(pkt):
    """Bits per item (8, 4, or 0: not a layout of the board) of a context packet's payload format, CIF0 bit 15; 8 when it
    has none."""
    w = struct.unpack(f">{len(pkt) // 4}I", pkt)
    cif0, i = w[5], 6                                  # header, stream ID, seconds, picoseconds (2), then CIF0
    i += sum(cif0 >> b & 1 for b in (1, 2, 3))         # CIF1, CIF2, CIF3 words follow CIF0
    for bit, n in ((30, 1), (29, 2), (28, 2), (27, 2), (26, 2), (25, 2), (24, 1), (23, 1), (22, 1), (21, 2),
                   (20, 2), (19, 1), (18, 1), (17, 2), (16, 1)):
        i += n * (cif0 >> bit & 1)
    if not cif0 >> 15 & 1:
        return 8
    return {FORMAT_I8: 8, FORMAT_I4: 4}.get(w[i], 0)


def vrt_udp(a):
    """Like the C tool: VRTS, cookie, VRTS + cookie renewed every second, exit 3 on VRTB, VRTX + cookie."""
    host, _, port = a.addr.rpartition(":")
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
    s.connect((host, int(port or 4992)))
    s.settimeout(0.25)
    print("vrt_udp: IPv4", file=sys.stderr)
    out = sys.stdout.buffer if a.o == "-" else open(a.o, "wb")
    last, got, gaps, cookie, bits = None, 0, 0, None, 8
    t_end, renew, idle = time.time() + a.t if a.t else None, 0, time.time()
    while (t_end is None or time.time() < t_end) and time.time() - idle < 2:
        if time.time() - renew >= 1:
            s.send(b"VRTS" + (cookie or b""))
            renew = time.time()
        try:
            p = s.recv(65536)
        except (socket.timeout, ConnectionRefusedError):
            continue
        idle = time.time()
        if not p:
            break
        if p[:3] == b"VRT":
            if p[:4] == b"VRTC":
                cookie = p[4:]
                s.send(b"VRTS" + cookie)
            elif p[:4] == b"VRTB":
                print("vrt_udp: another host has the stream", file=sys.stderr)
                sys.exit(3)
            continue
        if p[0] >> 4 == 4:                                   # a context: the items' width (CIF0 bit 15)
            bits = context_bits(p)
            continue
        if p[0] >> 4 != 1 or not bits:
            continue
        cnt, body = p[1] & 15, p[20:-4]
        if bits == 4:                                        # to int8 pairs, as vrt_udp writes them
            b = np.frombuffer(body, np.uint8)
            iq = np.empty(2 * len(b), np.uint8)
            iq[0::2] = b & 0xF0
            iq[1::2] = (b << 4) & 0xFF
            body = iq.tobytes()
        if last is not None and cnt != (last + 1) & 15:
            miss = (cnt - last - 1) & 15
            gaps += miss
            out.write(bytes(miss * len(body)))
        out.write(body)
        last, got = cnt, got + 1
    if cookie:
        s.send(b"VRTX" + cookie)
    out.flush()
    print(f"vrt_udp: {got} data packets, {gaps} lost", file=sys.stderr)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("serve")
    p.add_argument("--port", type=int, default=4992)
    p.add_argument("--rate", type=float, default=1e6)
    p.add_argument("--freq", type=float, default=2.44e9)
    p.add_argument("--tone", type=float, default=125e3)
    p.add_argument("--drop", type=parse_drop, default=set())
    p.add_argument("--packets", type=int, default=1000)
    p.add_argument("--pps", type=float, default=0)
    p.add_argument("--jump", type=parse_map, default={}, help="PKT:N the board drops N packets of samples, counter goes on")
    p.add_argument("--restart", type=parse_map, default={}, help="PKT:S the time index jumps by S seconds (a restart)")
    p.add_argument("--swap", type=int, default=-1, help="PKT: it arrives after the next packet")
    p.add_argument("--evict", type=int, default=-1, help="PKT: another host takes the stream here")
    p.add_argument("--other-host", action="store_true", help="another host holds the stream: VRTB until VRTT")
    p.add_argument("--no-80", action="store_true", help="a board image without 80 MS/s: that rate is refused as any it does not have")
    p.add_argument("--fail-rate", type=float, default=0, help="a run at this rate does not start: no data, only the context of the failed run")
    p.add_argument("--refail", type=float, default=0, help="S: with --fail-rate, S seconds in the settings change and the next run fails too (another epoch, no good context between)")
    p.add_argument("--no-end", action="store_true", help="no empty datagram at the end (the stand-in for vrt_udp wants it, a block counts it as bad)")
    p.add_argument("--legacy", action="store_true", help="the board before the probe for 80 MS/s (and without it): no answer to a dry run")
    p.set_defaults(fn=serve)
    p = sub.add_parser("vrt_udp")
    p.add_argument("addr")
    p.add_argument("-r", type=float)
    p.add_argument("-f", type=float)
    p.add_argument("-g")
    p.add_argument("-t", type=float, default=0)
    p.add_argument("-o", default="-")
    p.set_defaults(fn=vrt_udp)
    a = ap.parse_args()
    FAIL_RATE = getattr(a, "fail_rate", 0)
    LEGACY = getattr(a, "legacy", False)
    NO_80 = getattr(a, "no_80", False) or LEGACY
    a.fn(a)
