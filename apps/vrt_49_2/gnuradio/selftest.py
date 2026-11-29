#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Headless self test, no board and no display: a fake sender on 127.0.0.1 (fake_vrt.py) with known
losses, received through vrt_source and through the pipe path with a stand-in for vrt_udp.

  nix-shell -p gnuradio.pythonEnv --run 'QT_QPA_PLATFORM=offscreen python3 selftest.py'
"""
import socket
import struct
import subprocess
import threading
import sys
import time
from pathlib import Path

import numpy as np
import pmt
from gnuradio import blocks, gr

import vrt_pipe
import fake_vrt
from vrt_source import VrtBusy, command, parse, parse_ack, vrt_source

HERE = Path(__file__).resolve().parent
# Packets encoded by libvrt as the board (src/vrt_cmd.c) and vrt_udp.c build them: see golden_gen.c.
GOLDEN_CONTEXT = bytes.fromhex(
    "42e500125d5d00010000007b000000001b2e0200a8a1800200000008000007a120000000000916f7200000000000ff80000007a12000000000000007a00001c70000000000000004")
# the same at 80 MS/s: 4 bit items (payload format item sizes 3/3)
GOLDEN_CONTEXT_80 = bytes.fromhex(
    "42e500125d5d00010000007b000000001b2e0200a8a180020000000800004c4b40000000000916f7200000000000ff8000004c4b4000000000000007a00000c30000000000000004")
# the context of a run that does not start: the same with the Valid Data indicator enabled and clear (state word 0x40000007)
GOLDEN_CONTEXT_FAILED = bytes.fromhex(
    "42e500125d5d00010000007b000000001b2e0200a8a180020000000800004c4b40000000000916f7200000000000ff8000004c4b4000000040000007a00000c30000000000000004")
# the SoapySDR module's probe for 80 MS/s (a dry run with a validation acknowledge) and its acknowledges
GOLDEN_PROBE_80 = bytes.fromhex("600000095d5d000100910000000000070020800000004c4b40000000a00000c300000000")
GOLDEN_VALIDATION_CLEAN = bytes.fromhex("640000045d5d00010010000000000007")
GOLDEN_VALIDATION_REFUSED = bytes.fromhex("640000075d5d00010011000000000007002080001000000010000000")
# the query-state acknowledge (frequency, gain, rate, the epoch, the payload format)
GOLDEN_QUERY_ACK = bytes.fromhex(
    "6400000d5d5d0001000400000000000508a18000000916f7200000000000ff80000007a12000000000000003a00001c700000000")
GOLDEN_QUERY_ACK_80 = bytes.fromhex(
    "6400000d5d5d0001000400000000000508a180000008fc43300000000000060000004c4b40000000000000c8a00000c300000000")
GOLDEN_COMMAND_ALL = bytes.fromhex(
    "6000000a5d5d0001010d00000000000108a00000000916f72000000000000f00000007a120000000")
GOLDEN_COMMAND_AUTO = bytes.fromhex(
    "600000085d5d0001010d00000000000200a000000000ff8000002625a0000000")
GOLDEN_COMMAND_FREQ = bytes.fromhex(
    "600000075d5d0001010d000000000003080000000008fc4330000000")
GOLDEN_ACK_EXECUTED = bytes.fromhex(
    "640000045d5d00010008040000000001")
GOLDEN_ACK_REFUSED = bytes.fromhex(
    "640000075d5d00010009000000000002082000001000000010000000")
RATE, TONE, PACKETS, DROP = 1e6, 125e3, 600, "100-102,300,450-452"
SPP = 720
PORT = 4992 + 17


def sender(rate=RATE, drop=DROP, packets=PACKETS, port=PORT, pps=0, other=False, extra=()):
    return subprocess.Popen([sys.executable, str(HERE / "fake_vrt.py"), "serve", "--port", str(port), "--rate", str(rate),
                             "--tone", str(TONE), "--drop", drop, "--packets", str(packets), "--pps", str(pps)]
                            + ["--other-host"] * other + list(extra))


def check(name, x, tags=None):
    zero = np.abs(x) == 0
    runs = np.flatnonzero(np.diff(np.r_[0, zero.astype(int), 0]))   # start/stop of zero runs
    starts, lens = runs[0::2], runs[1::2] - runs[0::2]
    good = x[~zero]
    spec = np.abs(np.fft.fft(good[:65536] * np.blackman(65536)))
    f = np.fft.fftfreq(65536, 1 / RATE)[np.argmax(spec)]
    amp = np.sqrt(np.mean(np.abs(good) ** 2))
    print(f"{name}: {len(x)} samples (expected {PACKETS * SPP}), tone {f / 1e3:.2f} kHz (expected {TONE / 1e3:g}), "
          f"rms {amp:.3f} (expected {0.5:.3f}), zero runs at packets {starts // SPP} of {lens // SPP} packets")
    ok = len(x) == PACKETS * SPP and abs(f - TONE) < RATE / 65536 * 2 and abs(amp - 0.5) < 0.01
    ok &= list(starts // SPP) == [100, 300, 450] and list(lens // SPP) == [3, 1, 3]
    if tags is not None:
        ov = [(t.offset, pmt.to_long(t.value)) for t in tags if pmt.symbol_to_string(t.key) == "overflow"]
        other = {pmt.symbol_to_string(t.key): t.value for t in tags if pmt.symbol_to_string(t.key) != "overflow"}
        print(f"  overflow tags at packets {[o // SPP for o, _ in ov]} of {[n // SPP for _, n in ov]} packets;"
              f" rx_freq {pmt.to_double(other['rx_freq']) / 1e6:g} MHz, rx_rate {pmt.to_double(other['rx_rate']):g}, "
              f"rx_time {pmt.write_string(other['rx_time'])}")
        ok &= [o // SPP for o, _ in ov] == [100, 300, 450] and [n // SPP for _, n in ov] == [3, 1, 3]
        ok &= pmt.to_double(other["rx_rate"]) == RATE and pmt.to_double(other["rx_freq"]) == 2.44e9
    return bool(ok)


def via_block():
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", PORT), blocks.vector_sink_c()
    tb.connect(src, snk)
    s = sender()
    tb.start()
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    return check("vrt_source", np.array(snk.data(), np.complex64), snk.tags())


def via_pipe():
    s = sender(port=PORT + 1)
    proc = vrt_pipe.start_receiver([sys.executable, str(HERE / "fake_vrt.py"), "vrt_udp", f"127.0.0.1:{PORT + 1}", "-o", "-"])
    tb = gr.top_block()
    src, snk = blocks.file_descriptor_source(1, proc.stdout.fileno(), False), blocks.vector_sink_c()
    tb.connect(src, blocks.interleaved_char_to_complex(False, 128.0), snk)
    tb.run()                                              # ends when the stand-in closes the pipe
    s.wait()
    print("  stand-in exit status", proc.wait())
    return check("pipe", np.array(snk.data(), np.complex64))


def tone_check(name, x, rate, n_want):
    """A clean +TONE tone of rms 0.5 of n_want samples at this rate (4 bit items quantise it: the rms is within 0.03; a
    swapped I and Q would show as -TONE)."""
    good = x[:65536]
    spec = np.abs(np.fft.fft(good * np.blackman(len(good))))
    f = np.fft.fftfreq(len(good), 1 / rate)[np.argmax(spec)]
    amp = np.sqrt(np.mean(np.abs(good) ** 2))
    zeros = int(np.sum(np.abs(x) == 0))
    print(f"{name}: {len(x)} samples (expected {n_want}), tone {f / 1e3:.2f} kHz (expected {TONE / 1e3:g}), rms {amp:.3f}, "
          f"{zeros} zero samples")
    return len(x) == n_want and abs(f - TONE) < rate / len(good) * 2 and abs(amp - 0.5) < 0.03 and zeros < n_want // 50


def via_block_80():
    """80 MS/s: the sender's context says 4 bit items, a packet has 1440 samples of one byte; the block unpacks them."""
    packets = 200
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", PORT + 14), blocks.vector_sink_c()
    tb.connect(src, snk)
    s = sender(rate=80e6, drop="", packets=packets, port=PORT + 14, pps=4000)
    tb.start()
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    ok = tone_check("vrt_source 80 MS/s", np.array(snk.data(), np.complex64), 80e6, packets * 2 * SPP)
    rates = [pmt.to_double(t.value) for t in snk.tags() if pmt.symbol_to_string(t.key) == "rx_rate"]
    return ok and rates == [80e6] and src.lost == 0


def via_pipe_80():
    """The same through the pipe path: the stand-in for vrt_udp writes int8 pairs from the 4 bit items, as vrt_udp does."""
    packets = 200
    s = sender(rate=80e6, drop="", packets=packets, port=PORT + 16, pps=4000)
    proc = vrt_pipe.start_receiver([sys.executable, str(HERE / "fake_vrt.py"), "vrt_udp", f"127.0.0.1:{PORT + 16}", "-o", "-"])
    tb = gr.top_block()
    src, snk = blocks.file_descriptor_source(1, proc.stdout.fileno(), False), blocks.vector_sink_c()
    tb.connect(src, blocks.interleaved_char_to_complex(False, 128.0), snk)
    tb.run()
    s.wait()
    print("  stand-in exit status", proc.wait())
    return tone_check("pipe 80 MS/s", np.array(snk.data(), np.complex64), 80e6, packets * 2 * SPP)


def rate_change():
    """8 -> 80 -> 8 MS/s, commanded while the flowgraph runs: the fake's data packets follow the commanded rate's item
    width (8 bit items, 4 bit ones at 80 MS/s, 8 bit again), and the block, which takes the width from each context, gives
    a clean +TONE tone in every part (the rx_rate tags say where the parts begin; the margin skips the packets held back
    around a boundary)."""
    packets, port = 2400, PORT + 18
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", port, rate=8e6), blocks.vector_sink_c()
    tb.connect(src, snk)
    s = sender(rate=8e6, drop="", packets=packets, port=port, pps=2000, extra=["--no-end"])   # no empty datagram: the block counts it bad
    tb.start()
    time.sleep(0.5)
    src.sock.send(command(rate=80e6, message_id=2))
    time.sleep(0.5)
    src.sock.send(command(rate=8e6, message_id=3))
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    x = np.array(snk.data(), np.complex64)
    marks = sorted((t.offset, pmt.to_double(t.value)) for t in snk.tags() if pmt.symbol_to_string(t.key) == "rx_rate")
    rates = [r for _, r in marks]
    ok = rates == [8e6, 80e6, 8e6]
    margin = 12000
    for k, (o, r) in enumerate(marks):
        end = marks[k + 1][0] if k + 1 < len(marks) else len(x)
        seg = x[o + margin:end - margin][:65536]
        if len(seg) < 20000:
            print(f"rate change: part {k} at {r / 1e6:g} MS/s has {len(seg)} samples: too short")
            ok = False
            continue
        f = np.fft.fftfreq(len(seg), 1 / r)[np.argmax(np.abs(np.fft.fft(seg * np.blackman(len(seg)))))]
        amp = np.sqrt(np.mean(np.abs(seg) ** 2))
        print(f"rate change: part {k} at {r / 1e6:g} MS/s: {end - o} samples, tone {f / 1e3:.2f} kHz, rms {amp:.3f}")
        ok &= abs(f - TONE) < r / len(seg) * 2 and abs(amp - 0.5) < 0.03
    print(f"rate change: rx_rate tags {rates}, restarts {src.restarts}, bad {src.bad}")
    return bool(ok and src.restarts == 2 and src.bad == 0 and src.error is None)


def failed_start():
    """The board's ring gives up starting the run at 80 MS/s (fake_vrt --fail-rate 80e6: no data, the failed run's context once a
    second, the state word's Valid Data indicator enabled and clear): the block says so once for the epoch, not each second, and
    no samples come from that run; a command that retunes it (another epoch, the run fails again, no context of a flowing run
    between) is warned of once more; a command to another rate starts a run again that flows. The run before and after are
    clean tones."""
    packets, port = 8000, PORT + 23
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", port, rate=8e6), blocks.vector_sink_c()
    tb.connect(src, snk)
    s = sender(rate=8e6, drop="", packets=packets, port=port, pps=2000, extra=["--no-end", "--fail-rate", "80e6"])
    tb.start()
    time.sleep(0.5)
    n_before = len(snk.data())
    src.sock.send(command(rate=80e6, message_id=2))
    time.sleep(1.4)                                          # a periodic failed context or two: one warning, for epoch 1
    src.sock.send(command(freq=2.45e9, rate=80e6, message_id=3))   # retuned: epoch 2, the run fails again
    time.sleep(1.4)
    n_failed = len(snk.data())
    src.sock.send(command(rate=8e6, message_id=4))
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    x = np.array(snk.data(), np.complex64)
    after = x[-65536:]                                      # the end of the run that flows again (the fake's clock ran on meanwhile: a gap fill before it)
    f = np.fft.fftfreq(len(after), 1 / 8e6)[np.argmax(np.abs(np.fft.fft(after * np.blackman(len(after)))))] if len(after) > 20000 else 0
    print(f"failed start: samples before {n_before}, during the failed run {n_failed - n_before} (a few held packets at most), "
          f"after {len(x) - n_failed}, tone {f / 1e3:.2f} kHz, warned runs {src.failed_runs}, bad {src.bad}")
    return bool(src.failed_runs == 2 and n_failed - n_before < 20000 and len(x) - n_failed > 100000 and abs(f - TONE) < 8e6 / len(after) * 2
                and src.bad == 0 and src.error is None)


def no_80():
    """A board image without 80 MS/s (fake_vrt --no-80) refuses that rate like any it does not have: the error names the
    sample rate (the block takes the rate as given; the SoapySDR module falls back to 40 MS/s)."""
    s = sender(port=PORT + 19, drop="", packets=3000, extra=["--no-80"])
    tb = gr.top_block()
    src = vrt_source("127.0.0.1", PORT + 19, rate=80e6)
    tb.connect(src, blocks.null_sink(8))
    tb.start()
    done = threading.Thread(target=tb.wait, daemon=True)
    done.start()
    done.join(8)
    print(f"no 80 MS/s: flowgraph ended: {not done.is_alive()}; error: {src.error}")
    s.kill()
    tb.stop()
    tb.wait()
    return not done.is_alive() and not src.acked and "sample rate" in str(src.error)


def wait_bound(port, board):
    """The fake has bound its port (it imports numpy first): binding it ourselves fails."""
    end = time.time() + 20
    while time.time() < end and board.poll() is None:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            try:
                s.bind(("127.0.0.1", port))
            except OSError:
                return True
        time.sleep(0.05)
    return False


def probe_80():
    """The probe for 80 MS/s, from a host that is not the subscriber and before any subscription: a board with the mode answers
    a validation acknowledge with no errors, one without it (--no-80) names the rate and the format, the board before the
    probe (--legacy) does not answer; nothing is applied (the next probe is answered the same)."""
    ok = True
    for k, (extra, want) in enumerate([([], "clean"), (["--no-80"], "refused"), (["--legacy"], "silent")]):
        port = PORT + 20 + k
        board = sender(port=port, drop="", packets=10, extra=extra)
        got = None
        if wait_bound(port, board):
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                s.settimeout(0.4)
                for _ in range(2):
                    s.sendto(fake_vrt.probe_packet(9), ("127.0.0.1", port))
                    try:
                        w = struct.unpack(">%dI" % (len(pkt := s.recv(64)) // 4), pkt)
                    except socket.timeout:
                        got = "silent"
                        continue
                    refused = bool(w[2] >> 16 & 1)
                    got = "refused" if refused and w[4] == 1 << 21 | 1 << 15 else "clean" if not refused and w[2] >> 20 & 1 else "other"
        board.kill()
        board.wait()
        print(f"probe 80 MS/s {extra or 'normal'}: {got} (wanted {want})")
        ok &= got == want
    return bool(ok)


def discontinuity(name, port, extra, drop="", packets=300, want=None, **kw):
    """Run the block against the fake with a fault; want = (samples, zero runs [(packet, packets)], tag names)."""
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", port), blocks.vector_sink_c()
    tb.connect(src, snk)
    s = sender(port=port, drop=drop, packets=packets, extra=extra)
    tb.start()
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    x = np.array(snk.data(), np.complex64)
    zero = np.abs(x) == 0
    edges = np.flatnonzero(np.diff(np.r_[0, zero.astype(int), 0]))
    runs = [(int(a) // SPP, int(b - a) // SPP) for a, b in zip(edges[0::2], edges[1::2])]
    tags = sorted({pmt.symbol_to_string(t.key) for t in snk.tags()} - {"rx_freq", "rx_rate"})
    ov = [(t.offset // SPP, pmt.to_long(t.value) // SPP) for t in snk.tags() if pmt.symbol_to_string(t.key) == "overflow"]
    f = np.angle(x[1:] * np.conj(x[:-1])) * RATE / 2 / np.pi
    print(f"{name}: {len(x)} samples, zero runs (packet, length) {runs}, tags {tags}, overflow {ov}, "
          f"restarts {src.restarts}, late {src.late}, tone jitter {np.median(np.abs(f - TONE)) / 1e3:.2f} kHz")
    return (len(x), runs, tags) == want


def golden():
    """The packets as libvrt writes them: the fake must build the same bytes, and the parser must read
    them (the first context parser read the CIF1 word as a frequency and a rate of 268 MS/s)."""
    ctx = fake_vrt.context_packet(5, 2.44e9, 8e6, -1, 123, 456000000, True, 7)
    p = parse(GOLDEN_CONTEXT)
    cmds = [command(2.44e9, 30, 8e6, 1), command(None, -1, 40e6, 2), command(2.412e9, None, None, 3)]
    print(f"golden context: rf {p['rf_frequency']:g} Hz, rate {p['sample_rate']:g}, fake builds the same bytes: {ctx == GOLDEN_CONTEXT}; "
          f"commands equal: {cmds == [GOLDEN_COMMAND_ALL, GOLDEN_COMMAND_AUTO, GOLDEN_COMMAND_FREQ]}; "
          f"fake decodes: {fake_vrt.decode_command(GOLDEN_COMMAND_ALL)}")
    refused = fake_vrt.ack_packet(2, False, {"freq": 3.5e9, "rate": 3e6})
    acks = (parse_ack(GOLDEN_ACK_EXECUTED), parse_ack(GOLDEN_ACK_REFUSED), parse_ack(fake_vrt.struct.pack(">IIII", 6 << 28 | 4, 0x5D5D0001, 1 << 19, 9)))
    print(f"acks: executed {acks[0]}, refused {acks[1]}, a CAM without executed {acks[2]}; fake builds the same bytes: "
          f"{fake_vrt.ack_packet(1, True) == GOLDEN_ACK_EXECUTED and refused == GOLDEN_ACK_REFUSED}")
    src = vrt_source("127.0.0.1", PORT + 5)                      # feed it the context, then two packets in a row
    src._packet(GOLDEN_CONTEXT)
    for i in range(2):
        src._packet(fake_vrt.data_packet(i, 100, 90 * i * 10**6, bytes(2 * SPP)))
    src.flush()
    print(f"block: rate {src.rate:g}, {len(src.buf)} samples buffered for 2 packets (no gap fill)")
    # the 80 MS/s context, 4 bit items: the fake builds the bytes libvrt does, the parser says 4 bit, and the block
    # unpacks a byte a sample, I the high nibble and Q the low one (0x7f: I 7, Q -1; 0x80: I -8, Q 0; 0x08: I 0, Q -8)
    ctx80 = fake_vrt.context_packet(5, 2.44e9, 80e6, -1, 123, 456000000, True, 7)
    p80 = parse(GOLDEN_CONTEXT_80)
    src80 = vrt_source("127.0.0.1", PORT + 15)
    src80._packet(GOLDEN_CONTEXT_80)
    src80._packet(fake_vrt.data_packet(0, 100, 0, bytes([0x7F, 0x80, 0x08, 0xF1]) * 360))
    src80.flush()
    want80 = np.array([7 - 1j, -8 + 0j, 0 - 8j, -1 + 1j], np.complex64) / 8
    four = len(src80.buf) == 1440 and bool(np.all(src80.buf[:4] == want80)) and src80.bits == 4
    print(f"4 bit: context built as libvrt: {ctx80 == GOLDEN_CONTEXT_80}, parsed item bits {p80['item_bits']} (8 bit context: "
          f"{p['item_bits']}), block {src80.bits} bit, {len(src80.buf)} samples from 1440 bytes, unpacked right: {four}")
    four = four and ctx80 == GOLDEN_CONTEXT_80 and p80["item_bits"] == 4 and p["item_bits"] == 8 and p80["sample_rate"] == 80e6
    failed = (fake_vrt.context_packet(5, 2.44e9, 80e6, -1, 123, 456000000, True, 7, failed=True) == GOLDEN_CONTEXT_FAILED
              and parse(GOLDEN_CONTEXT_FAILED)["failed"] and parse(GOLDEN_CONTEXT_FAILED)["epoch"] == 7
              and not parse(GOLDEN_CONTEXT_80)["failed"])
    print(f"context of a run that does not start built as libvrt does and read as failed: {failed}")
    four = four and failed
    probe = (fake_vrt.probe_packet(7) == GOLDEN_PROBE_80 and fake_vrt.is_probe(GOLDEN_PROBE_80)
             and fake_vrt.ack_packet(7, False, None, validation=True) == GOLDEN_VALIDATION_CLEAN
             and fake_vrt.ack_packet(7, False, {"rate": 80e6, "format": 1}, validation=True) == GOLDEN_VALIDATION_REFUSED
             and fake_vrt.command_format(GOLDEN_PROBE_80) == 0xA00000C3 and not fake_vrt.is_probe(GOLDEN_COMMAND_ALL)
             and fake_vrt.query_ack_packet(5, 2.44e9, 8e6, -1, 3) == GOLDEN_QUERY_ACK
             and fake_vrt.query_ack_packet(5, 2.412e9, 80e6, 12, 200) == GOLDEN_QUERY_ACK_80)
    print(f"probe for 80 MS/s and its validation acknowledges built as libvrt does: {probe}")
    four = four and probe
    return (four and ctx == GOLDEN_CONTEXT and p["sample_rate"] == 8e6 and p["rf_frequency"] == 2.44e9 and src.rate == 8e6
            and cmds == [GOLDEN_COMMAND_ALL, GOLDEN_COMMAND_AUTO, GOLDEN_COMMAND_FREQ] and len(src.buf) == 2 * SPP
            and fake_vrt.decode_command(GOLDEN_COMMAND_ALL) == (2.44e9, 30.0, 8e6)
            and acks == ((True, []), (False, ['rf frequency (out of range)', 'sample rate (out of range)']), (False, []))
            and refused == GOLDEN_ACK_REFUSED and fake_vrt.ack_packet(1, True) == GOLDEN_ACK_EXECUTED)


def evicted():
    """Another host takes the stream while the flowgraph runs: the renewal gets VRTB. Does top_block end?"""
    s = sender(port=PORT + 12, drop="", packets=4000, extra=["--evict", "100"])
    tb = gr.top_block()
    src = vrt_source("127.0.0.1", PORT + 12)
    tb.connect(src, blocks.null_sink(8))
    t = time.time()
    tb.start()
    done = threading.Thread(target=tb.wait, daemon=True)
    done.start()
    done.join(8)
    ended = not done.is_alive()
    print(f"evicted: flowgraph ended by itself after {time.time() - t:.1f} s: {ended}; error: {src.error}")
    s.kill()
    tb.stop()
    tb.wait()
    return ended and isinstance(src.error, VrtBusy)


def settings():
    """rate, freq and gain arguments: the command goes out after the subscription and the context changes."""
    s = sender(port=PORT + 6, drop="", packets=300)
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", PORT + 6, rate=RATE, freq=2.412e9, gain="auto"), blocks.vector_sink_c()
    tb.connect(src, snk)
    tb.start()
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    freqs = [pmt.to_double(t.value) for t in snk.tags() if pmt.symbol_to_string(t.key) == "rx_freq"]
    print(f"settings: acknowledged {src.acked}, rx_freq tags {freqs}")
    return src.acked and freqs == [2.44e9, 2.412e9]


def refusal():
    """A frequency and a rate the board refuses: the answer has no executed and carries the error words;
    the flowgraph must end with an error that names both settings. Without the check it would run on."""
    s = sender(port=PORT + 13, drop="", packets=3000)
    tb = gr.top_block()
    src = vrt_source("127.0.0.1", PORT + 13, rate=3e6, freq=3.5e9, gain="auto")
    tb.connect(src, blocks.null_sink(8))
    tb.start()
    done = threading.Thread(target=tb.wait, daemon=True)
    done.start()
    done.join(8)
    print(f"refusal: flowgraph ended: {not done.is_alive()}; error: {src.error}")
    s.kill()
    tb.stop()
    tb.wait()
    return not done.is_alive() and not src.acked and "rf frequency" in str(src.error) and "sample rate" in str(src.error)


def busy_and_takeover():
    """Another host holds the stream: VRTB must surface as VrtBusy, takeover=True must get the samples."""
    s = sender(port=PORT + 3, packets=100, drop="", other=True)
    src, raised = vrt_source("127.0.0.1", PORT + 3), False
    for _ in range(20):
        if src.work([], [np.zeros(1000, np.complex64)]) < 0:
            raised = isinstance(src.error, VrtBusy)
            print("busy:", src.error)
            break
    src.sock.close()
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", PORT + 3, takeover=True), blocks.vector_sink_c()
    tb.connect(src, snk)
    tb.start()
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    print(f"takeover: {len(snk.data())} samples (expected {100 * SPP})")
    return raised and len(snk.data()) == 100 * SPP


def clean_run():
    """No loss: the tone must be phase continuous (instantaneous frequency constant) through the block."""
    tb = gr.top_block()
    src, snk = vrt_source("127.0.0.1", PORT + 2), blocks.vector_sink_c()
    tb.connect(src, snk)
    s = sender(port=PORT + 2, drop="", packets=300)
    tb.start()
    s.wait()
    time.sleep(0.5)
    tb.stop()
    tb.wait()
    x = np.array(snk.data(), np.complex64)
    f = np.angle(x[1:] * np.conj(x[:-1])) * RATE / 2 / np.pi
    print(f"continuity: {len(x)} samples, instantaneous frequency {f.mean() / 1e3:.2f} kHz, std {f.std() / 1e3:.2f} kHz")
    return bool(len(x) == 300 * SPP and abs(f.mean() - TONE) < 1e3 and f.std() < 5e3)


if __name__ == "__main__":
    cases = [
        discontinuity("16+ lost packets", PORT + 7, [], "100-119", want=(300 * SPP, [(100, 20)], ["overflow", "rx_time"])),
        discontinuity("board drop, counter intact", PORT + 8, ["--jump", "100:3"], want=(303 * SPP, [(100, 3)], ["overflow", "rx_time"])),
        discontinuity("restart (+50 s)", PORT + 9, ["--restart", "150:50"], want=(300 * SPP, [], ["restart", "rx_time"])),
        discontinuity("swapped packets", PORT + 10, ["--swap", "150"], want=(300 * SPP, [], ["rx_time"])),
    ]
    results = [golden(), *cases, evicted(), refusal(), clean_run(), via_block(), via_pipe(), via_block_80(), via_pipe_80(),
               rate_change(), failed_start(), no_80(), probe_80(), busy_and_takeover(), settings()]
    print("PASS" if all(results) else "FAIL", results)
    sys.exit(not all(results))
