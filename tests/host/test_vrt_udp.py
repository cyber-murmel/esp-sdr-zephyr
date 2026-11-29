# SPDX-License-Identifier: GPL-3.0-or-later
"""The S31 stream's Python receiver (apps/vrt_49_2/tools/vrt_udp.py) and its fake board (apps/vrt_49_2/gnuradio/fake_vrt.py):
the sample layouts of the data packets (8 bit items at every rate but 80 MS/s, where the board sends 4 bit items, one byte
a sample, I in the high nibble) decoded from the context's payload format, and the receiver run against the fake over the
loopback: the file is int8 I,Q pairs either way, --raw keeps the bytes, a lost packet is zeros of the samples' size."""

import socket
import struct
import subprocess
import sys
import time

import numpy as np
import pytest
from conftest import REPO, load

udp = load("apps/vrt_49_2/tools/vrt_udp.py")
fake = load("apps/vrt_49_2/gnuradio/fake_vrt.py")

FAKE = REPO / "apps/vrt_49_2/gnuradio/fake_vrt.py"
FORMAT_I8, FORMAT_I4 = 0xA00001C7, 0xA00000C3
TONE = 125e3


def nibble(v):
    """A 4 bit two's complement nibble as its value."""
    v &= 0xF
    return v - 16 if v >= 8 else v


def test_item_bits_of_the_payload_format():
    assert udp.item_bits(FORMAT_I8) == 8
    assert udp.item_bits(FORMAT_I4) == 4
    assert fake.FORMAT_I8 == FORMAT_I8 and fake.FORMAT_I4 == FORMAT_I4
    # link efficient (bit 31), complex cartesian (30..29 = 1), signed fixed point (28..24 = 0), sizes in 11..6 and 5..0
    for pm in range(2):
        for roc in range(4):
            for dif in (0, 1, 16):
                for size in (3, 7, 5, 15, 31):
                    for pack in (size, size + 1):
                        for tags in (0, 1 << 23, 1 << 20, 1 << 16):
                            word = pm << 31 | roc << 29 | dif << 24 | tags | pack << 6 | size
                            want = 0
                            if pm == 1 and roc == 1 and dif == 0 and pack == size and not tags:
                                want = {7: 8, 3: 4}.get(size, 0)
                            assert udp.item_bits(word) == want, hex(word)


def test_unpack4_is_the_sign_extended_nibbles_times_16():
    body = bytes(range(256))
    out = udp.unpack4(body)
    assert len(out) == 512
    pairs = np.frombuffer(out, np.int8)
    for b in range(256):
        # I is the high nibble, Q the low one, each as an int8 (times 16)
        assert pairs[2 * b] == nibble(b >> 4) * 16
        assert pairs[2 * b + 1] == nibble(b) * 16
    assert udp.unpack4(bytes([0x7F, 0x80, 0x08, 0xF1])) == bytes([0x70, 0xF0, 0x80, 0x00, 0x00, 0x80, 0xF0, 0x10])
    assert udp.unpack4(b"") == b""


def test_the_fakes_context_carries_the_item_size_of_the_rate():
    for rate, word in ((8e6, FORMAT_I8), (40e6, FORMAT_I8), (80e6, FORMAT_I4)):
        pkt = fake.context_packet(0, 2.44e9, rate)
        assert udp.parse(pkt)["payload_format"] >> 32 == word
        assert fake.context_bits(pkt) == udp.item_bits(word)


def unbound_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_bound(port, proc):
    """The fake has bound its port (it imports numpy first): binding it ourselves fails."""
    end = time.monotonic() + 20
    while time.monotonic() < end:
        assert proc.poll() is None, "the fake board ended"
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            try:
                s.bind(("127.0.0.1", port))
            except OSError:
                return
        time.sleep(0.05)
    raise AssertionError("the fake board did not bind")


def receive(run_main, tmp_path, rate, packets, *, drop="", raw=False, pps=2000, seconds=1.5, extra=()):
    """vrt_udp.py against fake_vrt.py serve on the loopback: its exit status, the file and the stderr text."""
    port = unbound_port()
    out = tmp_path / "out.cs8"
    board = subprocess.Popen([sys.executable, str(FAKE), "serve", "--port", str(port), "--rate", str(rate), "--tone", str(TONE),
                              "--packets", str(packets), "--pps", str(pps), "--drop", drop, *extra],
                             stderr=subprocess.DEVNULL)
    try:
        wait_bound(port, board)
        rc = run_main(udp, "127.0.0.1", "-p", port, "-t", seconds, "-o", out, *(["--raw"] if raw else []))
    finally:
        board.kill()
        board.wait()
    return rc, out.read_bytes()


def sent(rate, packets, drop=()):
    """What the fake sends: the tone's payload of every packet, as it is on the wire (the gaps of lost packets zero)."""
    bits = 4 if rate == fake.RATE_4BIT else 8
    spp = fake.SPP * (2 if bits == 4 else 1)
    blocks = []
    for i in range(packets):
        blocks.append(None if i in drop else fake.tone_block(i * spp, spp, TONE, rate, bits=bits))
    return bits, spp, blocks


@pytest.mark.parametrize("rate", [1e6, 80e6])
def test_a_clean_stream_is_int8_pairs(run_main, tmp_path, rate, capsys):
    packets = 300
    rc, data = receive(run_main, tmp_path, rate, packets)
    bits, spp, blocks = sent(rate, packets)
    want = b"".join(udp.unpack4(b) if bits == 4 else b for b in blocks)
    assert rc == 0, capsys.readouterr().err
    assert len(data) == packets * spp * 2
    assert data == want


def test_raw_keeps_the_bytes_of_the_4_bit_items(run_main, tmp_path, capsys):
    packets = 300
    rc, data = receive(run_main, tmp_path, 80e6, packets, raw=True)
    _, spp, blocks = sent(80e6, packets)
    assert rc == 0, capsys.readouterr().err
    assert len(data) == packets * spp  # one byte a sample
    assert data == b"".join(blocks)
    # the 8 bit items are the bytes of the packets in both modes
    rc, data = receive(run_main, tmp_path, 1e6, 100, raw=True)
    assert rc == 0 and data == b"".join(sent(1e6, 100)[2])


@pytest.mark.parametrize("rate", [1e6, 80e6])
def test_lost_packets_are_zeros_of_the_samples_size(run_main, tmp_path, rate, capsys):
    packets = 300
    rc, data = receive(run_main, tmp_path, rate, packets, drop="100-102,200")
    bits, spp, blocks = sent(rate, packets, drop={100, 101, 102, 200})
    err = capsys.readouterr().err
    want = b"".join(bytes(2 * spp) if b is None else (udp.unpack4(b) if bits == 4 else b) for b in blocks)
    assert rc == 1  # a counter gap is a loss
    assert "counter gaps 2," in err
    assert len(data) == packets * spp * 2
    assert data == want


# libvrt's bytes (apps/vrt_49_2/gnuradio/golden_gen.c) of the SoapySDR module's probe for 80 MS/s and its acknowledges
GOLDEN_PROBE_80 = bytes.fromhex("600000095d5d000100910000000000070020800000004c4b40000000a00000c300000000")
GOLDEN_VALIDATION_CLEAN = bytes.fromhex("640000045d5d00010010000000000007")
GOLDEN_VALIDATION_REFUSED = bytes.fromhex("640000075d5d00010011000000000007002080001000000010000000")


def test_the_fake_builds_the_probe_and_its_acknowledges_as_libvrt_does():
    assert fake.probe_packet(7) == GOLDEN_PROBE_80
    assert fake.is_probe(GOLDEN_PROBE_80)
    assert fake.command_format(GOLDEN_PROBE_80) == FORMAT_I4
    assert fake.ack_packet(7, False, None, validation=True) == GOLDEN_VALIDATION_CLEAN
    assert fake.ack_packet(7, False, {"rate": 80e6, "format": FORMAT_I4}, validation=True) == GOLDEN_VALIDATION_REFUSED
    # a command that executes is no probe
    assert not fake.is_probe(struct.pack(">IIIII", 6 << 28 | 5, fake.STREAM_ID, 2 << 23 | 1 << 19 | 1 << 16, 1, 0))


@pytest.mark.parametrize("extra,want", [([], "clean"), (["--no-80"], "refused"), (["--legacy"], "silent")])
def test_the_fake_answers_the_80_msps_probe_of_a_host_that_is_not_the_subscriber(extra, want):
    """Before any subscription: a board with the mode answers a validation acknowledge with no errors, one without it names the
    rate and the format as out of range, the board before the probe does not answer; nothing is applied."""
    port = unbound_port()
    board = subprocess.Popen([sys.executable, str(FAKE), "serve", "--port", str(port), "--packets", "10", *extra],
                             stderr=subprocess.DEVNULL)
    try:
        wait_bound(port, board)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.settimeout(0.4)
            got = []
            for _ in range(2):  # twice: a probe changes nothing
                s.sendto(fake.probe_packet(9), ("127.0.0.1", port))
                try:
                    got.append(s.recv(64))
                except socket.timeout:
                    got.append(None)
    finally:
        board.kill()
        board.wait()
    if want == "silent":
        assert got == [None, None]
        return
    for pkt in got:
        w = struct.unpack(f">{len(pkt) // 4}I", pkt)
        assert w[0] >> 28 == 6 and w[1] == fake.STREAM_ID and w[3] == 9
        assert w[2] >> 20 & 1 and not w[2] >> 19 & 1  # a validation acknowledge
        if want == "clean":
            assert not w[2] >> 16 & 1 and len(w) == 4
        else:
            assert w[2] >> 16 & 1 and w[4] == 1 << 21 | 1 << 15 and w[5:] == (fake.OUT_OF_RANGE, fake.OUT_OF_RANGE)


GOLDEN_QUERY_ACK = bytes.fromhex(
    "6400000d5d5d0001000400000000000508a18000000916f7200000000000ff80000007a12000000000000003a00001c700000000")
GOLDEN_QUERY_ACK_80 = bytes.fromhex(
    "6400000d5d5d0001000400000000000508a180000008fc43300000000000060000004c4b40000000000000c8a00000c300000000")


def query_packet(mid):
    """The module's query of the state alone (vrt_wire.h buildCommand without settings)."""
    return struct.pack(">IIIII", 6 << 28 | 5, fake.STREAM_ID, 0x01040000, mid, 0)


def test_the_fake_builds_the_query_acknowledge_as_libvrt_does():
    assert fake.query_ack_packet(5, 2.44e9, 8e6, -1, 3) == GOLDEN_QUERY_ACK
    assert fake.query_ack_packet(5, 2.412e9, 80e6, 12, 200) == GOLDEN_QUERY_ACK_80
    assert fake.is_query(query_packet(1)) and not fake.is_query(GOLDEN_PROBE_80)


def serve_for_budgets():
    port = unbound_port()
    board = subprocess.Popen([sys.executable, str(FAKE), "serve", "--port", str(port), "--packets", "10"],
                             stderr=subprocess.DEVNULL)
    wait_bound(port, board)
    return port, board


def burst(sock, port, pkts):
    """Send all of pkts at once (they reach the fake within a few milliseconds, one budget window), then count the answers."""
    for pkt in pkts:
        sock.sendto(pkt, ("127.0.0.1", port))
    sock.settimeout(1.0)
    n = 0
    try:
        while True:
            sock.recv(64)
            n += 1
            sock.settimeout(0.5)
    except socket.timeout:
        return n


def test_the_fakes_budgets_of_a_host_that_is_not_the_subscriber():
    """Queries and dry runs have a budget each, two a second from a source IP address (not its port) as the firmware's
    (ctlproto.c): of three of each two are answered, a socket on another port of the same host shares them. The asks of a burst
    reach the fake within the same second unless the machine stalls (it runs at a high load at times), so a burst that was
    split by a second boundary is tried again, after a second, up to three times."""
    port, board = serve_for_budgets()
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as b:
            got = None
            for _ in range(3):
                got = (burst(a, port, [fake.probe_packet(1), query_packet(2), fake.probe_packet(3), query_packet(4),
                                       fake.probe_packet(5), query_packet(6)]),
                       burst(b, port, [fake.probe_packet(7), query_packet(8)]))
                if got == (4, 0):
                    break
                time.sleep(1.3)
            assert got == (4, 0), got  # two of each from the host; the same IP on another port has none left
            time.sleep(1.3)
            assert burst(b, port, [fake.probe_packet(9), query_packet(10)]) == 2  # the next second brings new ones
    finally:
        board.kill()
        board.wait()


def test_the_fakes_budget_of_one_ip_does_not_use_up_that_of_another():
    """Ten asks of one source IP (eight of them refused by its own limit) do not count against the ten in all: a second IP
    (127.0.0.2, another address of the loopback) is still answered, as the firmware's src_limit() && limit() and vrt_sim have it."""
    port, board = serve_for_budgets()
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as a, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as other:
            other.bind(("127.0.0.2", 0))
            got = None
            for _ in range(3):
                got = (burst(a, port, [fake.probe_packet(k) for k in range(10)]), burst(other, port, [fake.probe_packet(99)]))
                if got == (2, 1):
                    break
                time.sleep(1.3)
            assert got == (2, 1), got
    finally:
        board.kill()
        board.wait()


# The firmware's golden bytes of the context of a run that does not start (vrt_cmd_context_failed(): the state and event word has
# the Valid Data indicator enabled, bit 30, and clear, bit 18): 80e6, 2440e6, gain -1, epoch 7, seconds 123, ps 456000000, changed,
# count 5; the same as a flowing run's context in that one word (0x40000007 against 0x00000007).
GOLDEN_FAILED_CONTEXT = bytes.fromhex(
    "42e500125d5d00010000007b000000001b2e0200a8a180020000000800004c4b40000000000916f7200000000000ff8000004c4b4000000040000007a00000c30000000000000004")


def test_the_fake_builds_the_context_of_a_failed_run_as_the_firmware_does():
    failed = fake.context_packet(5, 2.44e9, 80e6, -1, 123, 456000000, True, 7, failed=True)
    flowing = fake.context_packet(5, 2.44e9, 80e6, -1, 123, 456000000, True, 7)
    assert failed == GOLDEN_FAILED_CONTEXT
    assert [i for i, (a, b) in enumerate(zip(failed, flowing)) if a != b] == [4 * 14]
    assert udp.parse(failed)["state_event"] == 0x40000007 and udp.parse(flowing)["state_event"] == 7


def test_vrt_udp_py_warns_once_per_epoch_of_a_run_that_does_not_start(run_main, tmp_path, capsys):
    """The fake's run at 80 MS/s does not start: its failed context comes at the start and each second (three of them in the
    2.5 s), no data. The receiver warns once for the epoch, not each second, and writes nothing."""
    rc, data = receive(run_main, tmp_path, 80e6, 4000, seconds=2.5, pps=2000, extra=["--fail-rate", "80e6", "--no-end"])
    err = capsys.readouterr().err
    assert err.count("does not start") == 1 and "epoch 0" in err, err
    assert data == b"" and rc == 1


def test_vrt_udp_py_warns_for_each_epoch_of_failed_runs_with_no_good_context_between(run_main, tmp_path, capsys):
    """The fake's settings change 1.2 s in (--refail: another epoch) while the run still fails: two failed runs, two warnings,
    one for each epoch, and no context of a flowing run between them that would have reset the warning."""
    rc, data = receive(run_main, tmp_path, 80e6, 6000, seconds=3.2, pps=2000,
                       extra=["--fail-rate", "80e6", "--refail", "1.2", "--no-end"])
    err = capsys.readouterr().err
    assert err.count("does not start") == 2 and "epoch 0" in err and "epoch 1" in err, err
    assert data == b"" and rc == 1
