# SPDX-License-Identifier: GPL-3.0-or-later
"""The software reference modem for 2.4 GHz LoRa (apps/lora/tools/lora_ref.py).

Coding chain round trips and known answers, modulator properties, and modem round trips at the
sample rates and impairments the firmware has to cope with. Slow cases (SF12, long sweeps) run
with LORA_SLOW=1.

Known answers and where they come from:
  whitening   the 255 byte table of gr-lora_sdr lib/tables.h (GPL-3.0), checked against the LFSR
  header      the checksum equations of gr-lora_sdr lib/header_impl.cc, for all 4096 inputs
  CRC         CRC-16/XMODEM check value 0x31C3 (the standard "123456789" vector), and the 0, 1
              and 2 byte payload rules of jkadbear/LoRaPHY LoRaPHY.m calc_crc
  whole frame the decode example in the header comment of jkadbear/LoRaPHY LoRaPHY.m (MIT): SF12,
              BW 125 kHz, explicit header, 24 symbols (apparently from a real transmitter) that
              decode to the payload 01..09 with CRC 0x2EBA (BA 2E on air, as the comment says);
              the comment's own "CODE: 09 90 40 ..." line is not what the symbols decode to
No public captured SX1280 frames were found; the SX1280 known answers are real recordings of a
T3-S3 (SX1280, -18 dBm, 2475 MHz, 2026-11-24) in test_lora_cap.py (tests/host/data/lora). The
SF5/6 framing (full rate first block, 2 symbols between the SFD and the payload) and the IQ sense
come from them; see Quirks in the tool.
"""

import math
import os

import numpy as np
import pytest

from conftest import load

lr = load("apps/lora/tools/lora_ref.py", "lora_ref")

slow = pytest.mark.skipif(not os.environ.get("LORA_SLOW"), reason="set LORA_SLOW=1")

def _gr_whitening():
    """The 255 byte whitening_seq of gr-lora_sdr lib/tables.h, as printed there."""
    rows = """
    FF FE FC F8 F0 E1 C2 85 0B 17 2F 5E BC 78 F1 E3
    C6 8D 1A 34 68 D0 A0 40 80 01 02 04 08 11 23 47
    8E 1C 38 71 E2 C4 89 12 25 4B 97 2E 5C B8 70 E0
    C0 81 03 06 0C 19 32 64 C9 92 24 49 93 26 4D 9B
    37 6E DC B9 72 E4 C8 90 20 41 82 05 0A 15 2B 56
    AD 5B B6 6D DA B5 6B D6 AC 59 B2 65 CB 96 2C 58
    B0 61 C3 87 0F 1F 3E 7D FB F6 ED DB B7 6F DE BD
    7A F5 EB D7 AE 5D BA 74 E8 D1 A2 44 88 10 21 43
    86 0D 1B 36 6C D8 B1 63 C7 8F 1E 3C 79 F3 E7 CE
    9C 39 73 E6 CC 98 31 62 C5 8B 16 2D 5A B4 69 D2
    A4 48 91 22 45 8A 14 29 52 A5 4A 95 2A 54 A9 53
    A7 4E 9D 3B 77 EE DD BB 76 EC D9 B3 67 CF 9E 3D
    7B F7 EF DF BF 7E FD FA F4 E9 D3 A6 4C 99 33 66
    CD 9A 35 6A D4 A8 51 A3 46 8C 18 30 60 C1 83 07
    0E 1D 3A 75 EA D5 AA 55 AB 57 AF 5F BE 7C F9 F2
    E5 CA 94 28 50 A1 42 84 09 13 27 4F 9F 3F 7F
    """
    return bytes(int(v, 16) for v in rows.split())


SYNC_VECTORS = [(0x12, (8, 16)), (0x34, (24, 32)), (0x00, (0, 0)), (0xF1, (120, 8))]


def rand_payload(rng, n):
    return bytes(rng.integers(0, 256, n, dtype=np.uint8))


# ------------------------------------------------------------------------------------------------
# Known answers
# ------------------------------------------------------------------------------------------------


def test_whitening_sequence_matches_gr_lora_sdr_table():
    tab = _gr_whitening()
    assert len(tab) == 255
    assert bytes(lr.whitening_sequence(255)) == tab
    # period 255, and whiten() is its own inverse
    assert lr.whitening_sequence(300)[255:] == list(tab[:45])
    data = bytes(range(200))
    assert lr.whiten(lr.whiten(data)) == data
    assert lr.whiten(b"\x00" * 4) == tab[:4]
    assert lr.whiten(b"\x00" * 3, 10) == tab[10:13]


def gr_header_checksum(h0, h1, h2):
    """The equations of gr-lora_sdr lib/header_impl.cc, bit by bit."""
    def b(v, i):
        return (v >> i) & 1
    c4 = b(h0, 3) ^ b(h0, 2) ^ b(h0, 1) ^ b(h0, 0)
    c3 = b(h0, 3) ^ b(h1, 3) ^ b(h1, 2) ^ b(h1, 1) ^ b(h2, 0)
    c2 = b(h0, 2) ^ b(h1, 3) ^ b(h1, 0) ^ b(h2, 3) ^ b(h2, 1)
    c1 = b(h0, 1) ^ b(h1, 2) ^ b(h1, 0) ^ b(h2, 2) ^ b(h2, 1) ^ b(h2, 0)
    c0 = b(h0, 0) ^ b(h1, 1) ^ b(h2, 3) ^ b(h2, 2) ^ b(h2, 1) ^ b(h2, 0)
    return (c4 << 4) | (c3 << 3) | (c2 << 2) | (c1 << 1) | c0


def test_header_checksum_matches_gr_lora_sdr_equations_for_all_inputs():
    for v in range(4096):
        n0, n1, n2 = v >> 8, (v >> 4) & 15, v & 15
        assert lr.header_checksum(n0, n1, n2) == gr_header_checksum(n0, n1, n2)


def test_header_build_parse():
    for length in (0, 1, 15, 16, 127, 255):
        for cr in (1, 2, 3, 4):
            for crc in (False, True):
                nib = lr.build_header(length, cr, crc)
                assert len(nib) == 5 and nib[3] in (0, 1)
                h = lr.parse_header(nib)
                assert (h.length, h.cr, h.crc, h.checksum_ok) == (length, cr, crc, True)
                bad = list(nib)
                bad[0] ^= 1
                assert not lr.parse_header(bad).checksum_ok


def test_crc16_known_answers():
    assert lr.crc16_ccitt(b"123456789") == 0x31C3  # CRC-16/XMODEM check value
    # CRC field rules (LoRaPHY.m calc_crc): [0 0], [d0 0], [d1 d0] low byte first
    assert lr.payload_crc(b"") == 0
    assert lr.payload_crc(b"\xaa") == 0x00AA
    assert lr.payload_crc(b"\x12\x34") == 0x1234
    # last two bytes rule: CRC over all but the last two, xor the last two
    d = bytes([1, 2, 3, 4, 5])
    assert lr.payload_crc(d) == lr.crc16_ccitt(d[:3]) ^ 0x0405


LORAPHY_SYMBOLS = [2541, 1153, 673, 2397, 1189, 3509, 41, 3089, 3237, 3917, 2729, 2765, 1417,
                   2833, 1389, 801, 3197, 345, 961, 745, 3101, 297, 1893, 469]


def test_loraphy_published_example_decodes():
    p = lr.Params(sf=12, bw=125e3)
    assert p.ldro_on
    hdr, payload, crc_ok, errs = lr.decode_symbols(LORAPHY_SYMBOLS, p)
    assert (hdr.length, hdr.cr, hdr.crc, hdr.checksum_ok) == (9, 4, True, True)
    assert payload == bytes(range(1, 10))
    assert crc_ok and errs == 0
    assert lr.payload_crc(payload) == 0x2EBA  # BA 2E in the comment of LoRaPHY.m
    # and the encoder reproduces the first 16 symbols (header block and one payload block); in
    # the last block the example carries three pad nibbles (3, 8, D: whatever the transmitter left
    # there, not a pattern we know) where ours are zero, so only those symbols differ
    mine = lr.encode_symbols(payload, p.replace(cr=4))
    assert len(mine) == len(LORAPHY_SYMBOLS) and mine[:16] == LORAPHY_SYMBOLS[:16]
    assert mine[16:] != LORAPHY_SYMBOLS[16:]
    pf = p.replace(cr=4, quirks=lr.Quirks(pad_nibble=15))
    assert lr.encode_symbols(payload, pf)[:16] == LORAPHY_SYMBOLS[:16]


# ------------------------------------------------------------------------------------------------
# Coding chain
# ------------------------------------------------------------------------------------------------


def toa_symbols(sf, cr, crc, explicit, length, ldro):
    """Payload symbol count of the Semtech time on air formula (SX127x/SX126x datasheets, SF >= 7):
    8 + max(ceil((8 PL - 4 SF + 28 + 16 CRC - 20 IH) / (4 (SF - 2 DE))) * (CR + 4), 0)."""
    num = 8 * length - 4 * sf + 28 + 16 * crc - 20 * (0 if explicit else 1)
    return 8 + max(math.ceil(num / (4 * (sf - 2 * ldro))) * (cr + 4), 0)


@pytest.mark.parametrize("sf", range(5, 13))
@pytest.mark.parametrize("cr", [1, 2, 3, 4])
@pytest.mark.parametrize("explicit", [True, False])
@pytest.mark.parametrize("crc", [True, False])
def test_coding_round_trip(sf, cr, explicit, crc):
    rng = np.random.default_rng(sf * 100 + cr * 10 + explicit * 2 + crc)
    lengths = [0, 1, 2, 255] + [int(v) for v in rng.integers(3, 254, 2)]
    for ldro in (None, not lr.Params(sf=sf).ldro_on):
        for n in lengths:
            pay = rand_payload(rng, n)
            p = lr.Params(sf=sf, bw=812500, cr=cr, explicit=explicit, crc=crc,
                          implicit_len=n, ldro=ldro)
            syms = lr.encode_symbols(pay, p)
            assert all(0 <= s < p.N for s in syms)
            assert len(syms) == lr.payload_symbol_count(n, p)
            if sf >= 7:
                assert len(syms) == toa_symbols(sf, cr, crc, explicit, n, p.ldro_on)
            hdr, got, crc_ok, errs = lr.decode_symbols(syms, p)
            assert got == pay and errs == 0
            assert crc_ok == (True if crc else None)
            if explicit:
                assert (hdr.length, hdr.cr, hdr.crc) == (n, cr, crc)


def test_explicit_header_decides_cr_and_crc():
    pay = bytes(range(40))
    tx = lr.Params(sf=9, cr=3, crc=True)
    rx = lr.Params(sf=9, cr=1, crc=False)  # receiver guesses wrong, header wins
    hdr, got, crc_ok, _ = lr.decode_symbols(lr.encode_symbols(pay, tx), rx)
    assert got == pay and crc_ok and hdr.cr == 3


def test_ldro_default_follows_sx1280_rule():
    assert not lr.Params(sf=10).ldro_on
    assert lr.Params(sf=11, bw=1625000).ldro_on  # even at the widest bandwidth
    assert lr.Params(sf=12).ldro_on
    assert not lr.Params(sf=12, ldro=False).ldro_on
    assert lr.Params(sf=7, ldro=True).ldro_on


def test_reduced_rate_symbols_sit_on_the_4_grid():
    p = lr.Params(sf=9, cr=2)
    syms = lr.encode_symbols(bytes(range(20)), p)
    assert all(s % 4 == 1 for s in syms[:8])  # header block: gray(sf-2 bits) * 4 + 1
    p = lr.Params(sf=11, cr=2)
    assert all(s % 4 == 1 for s in lr.encode_symbols(bytes(range(20)), p))  # LDRO everywhere


def test_hamming_corrects_one_error_at_47_and_48_detects_at_45_46():
    for cr in (3, 4):
        for nib in range(16):
            cw = lr.hamming_encode(nib, cr)
            for bit in range(4 + cr):
                got, flag = lr.hamming_decode(cw ^ (1 << bit), cr)
                assert got == nib and flag
    for cr in (1, 2):
        for nib in range(16):
            cw = lr.hamming_encode(nib, cr)
            assert lr.hamming_decode(cw, cr) == (nib, False)
            for bit in range(4 + cr):
                assert lr.hamming_decode(cw ^ (1 << bit), cr)[1]  # detected
    # 4/8 detects two errors (does not claim a clean word)
    cw = lr.hamming_encode(5, 4)
    assert lr.hamming_decode(cw ^ 0b11, 4)[1]


def test_gray_and_interleaver_inverse():
    for v in range(4096):
        assert lr.gray_encode(lr.gray_decode(v)) == v
        assert lr.gray_decode(lr.gray_encode(v)) == v
    rng = np.random.default_rng(1)
    for sf_app in range(3, 13):
        for cw_len in range(5, 9):
            words = [int(v) for v in rng.integers(0, 1 << cw_len, sf_app)]
            syms = lr.interleave_block(words, cw_len, sf_app)
            assert all(0 <= s < (1 << sf_app) for s in syms)
            assert lr.deinterleave_block(syms, cw_len, sf_app) == words


def test_single_symbol_error_does_not_break_cr48_header_or_payload_block():
    # one wrong symbol corrupts one bit per codeword: 4/7 and 4/8 correct it
    pay = bytes(range(30))
    for cr in (3, 4):
        p = lr.Params(sf=8, cr=cr)
        syms = lr.encode_symbols(pay, p)
        for idx in (0, 3, 9, len(syms) - 1):
            bad = list(syms)
            bad[idx] = (bad[idx] + 4 * 17) % p.N  # a clean grid step, so reduced symbols differ too
            hdr, got, crc_ok, errs = lr.decode_symbols(bad, p)
            assert got == pay and crc_ok and errs > 0, (cr, idx)


def test_quirks_hooks_replace_functions():
    q = lr.Quirks(whiten_fn=lambda d, start, qq: bytes(d), crc_fn=lambda d: 0x1234,
                  header_checksum_fn=lambda a, b, c: 0)
    p = lr.Params(sf=7, quirks=q)
    n = next(n for n in range(1, 255) if lr.header_checksum(n >> 4, n & 15, 3) != 0)
    pay = bytes(range(n))
    hdr, got, crc_ok, _ = lr.decode_symbols(lr.encode_symbols(pay, p), p)
    assert got == pay and crc_ok and hdr.checksum_ok
    # the default chain does not accept that frame
    assert lr.decode_symbols(lr.encode_symbols(pay, p), lr.Params(sf=7))[0].checksum_ok is False
    # whitening of the CRC is a switch
    p2 = lr.Params(sf=7, quirks=lr.Quirks(whiten_crc=True))
    assert lr.decode_symbols(lr.encode_symbols(pay, p2), p2)[2]
    assert lr.encode_symbols(pay, p2) != lr.encode_symbols(pay, lr.Params(sf=7))


def test_sf56_first_block_layout_is_a_switch():
    pay = bytes(range(12))
    for sf in (5, 6):
        for full in (True, False):
            p = lr.Params(sf=sf, quirks=lr.Quirks(sf56_first_block_full_rate=full))
            if not full:
                continue  # 5 header nibbles do not fit SF-2 words at SF5/6: no defined layout
            syms = lr.encode_symbols(pay, p)
            assert lr.decode_symbols(syms, p)[1] == pay


@pytest.mark.parametrize("sw,expect", SYNC_VECTORS)
def test_sync_word_symbols(sw, expect):
    p = lr.Params(sf=9, sync_word=sw)
    ch = lr.frame_chirps([], p)
    ups = [c for c in ch if c[0] == "up"]
    assert (ups[p.preamble][1], ups[p.preamble + 1][1]) == expect
    assert [c[2] for c in ch[-3:]] == [p.N, p.N, p.N // 4]  # 2.25 downchirps
    assert [c[0] for c in ch[-3:]] == ["down"] * 3


# ------------------------------------------------------------------------------------------------
# Modulator
# ------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("fs", [4e6, 1625000.0, 3.3e6, 812500.0])
def test_modulator_constant_envelope_and_phase_continuous(fs):
    p = lr.Params(sf=7, bw=812500, preamble=4)
    x = lr.modulate([0, 1, 77, 127, 64], p, fs, lead=0.0, tail=0.0)
    n = len(x)
    assert n > 0
    assert np.allclose(np.abs(x[: int(0.99 * n)]), 1.0, atol=1e-9)
    # instantaneous frequency never jumps by more than the chirp slope allows, except at the
    # fold where it drops by BW (one sample step of the phase is at most BW / fs * tau)
    d = np.angle(x[1:] * np.conj(x[:-1])) * fs / lr.TAU
    big = np.abs(d) > p.bw * 0.6 + 2 * p.bw / p.N * (fs / p.bw)
    assert big.sum() <= 1 + 14  # a handful of fold samples at most, no phase glitches
    # the frame length is (preamble + 4.25 + symbols) chips * N
    assert abs(n - round((4 + 4.25 + 5) * p.N * fs / p.bw)) <= 4


@pytest.mark.parametrize("fs", [4e6, 3.3e6, 1625000.0])
def test_noise_free_dechirp_peaks_are_exact_for_non_integer_samples_per_chip(fs):
    """Every symbol value lands on its own FFT bin to well within 0.05 bin, with both receivers."""
    p = lr.Params(sf=7, bw=812500)
    N = p.N
    for mode in ("ideal", "fw"):
        d = lr.Demod(p, fs, mode)
        syms = list(range(0, N, 9)) + [N - 1]
        x = lr.modulate(syms, p, fs, lead=0.0, tail=0.0, timing=0.37)
        start = (p.preamble + 4.25) * N * fs / p.bw + 0.37
        for k, s in enumerate(syms):
            b = d.peak(d.spectrum(x, start + k * N * fs / p.bw, True))[0]
            assert abs(lr._wrap(b - s, N)) < 0.05, (mode, fs, s, b)


def test_fw_receiver_loss_and_ideal_receiver_match_theory_with_genie_timing():
    """Symbol error rate at SF7 with perfect timing: the ideal receiver follows the noncoherent
    M-ary theory, the firmware path (integrate into chip bins) is worse by a few dB at most."""
    p = lr.Params(sf=7, bw=812500)
    N, fs = p.N, 4e6
    rng = np.random.default_rng(3)
    ns = N * fs / p.bw
    res = {}
    for mode in ("ideal", "fw"):
        d = lr.Demod(p, fs, mode)
        errs = tot = 0
        for _ in range(4):
            syms = [int(v) for v in rng.integers(0, N, 150)]
            x = lr.modulate(syms, p, fs, lead=0.0, tail=0.0, snr_db=-10.0, rng=rng)
            start = (p.preamble + 4.25) * ns
            for k, s in enumerate(syms):
                b = d.peak(d.spectrum(x, start + k * ns, True))[0]
                errs += int(round(b)) % N != s
                tot += 1
        res[mode] = errs / tot
    th = lr.theory_ser(7, -10.0)
    th_loss = lr.theory_ser(7, -10.0 - 4.0)
    sigma = math.sqrt(th * (1 - th) / 600)
    assert abs(res["ideal"] - th) < 4 * sigma + 0.01, (res, th)
    assert th * 0.5 <= res["fw"] <= th_loss * 1.5 + 0.05, (res, th, th_loss)
    assert res["fw"] > res["ideal"]


def test_theory_ser_sanity():
    assert lr.theory_ser(7, 5.0) < 1e-9
    assert lr.theory_ser(7, -30.0) > 0.97
    assert lr.theory_ser(7, -10.0) > lr.theory_ser(7, -8.0) > lr.theory_ser(7, -6.0)
    # a bigger alphabet needs less SNR for the same error rate
    assert lr.theory_ser(12, -17.5) < lr.theory_ser(7, -17.5)


# ------------------------------------------------------------------------------------------------
# Modem round trips
# ------------------------------------------------------------------------------------------------


def roundtrip(p, fs, pay, mode="fw", **kw):
    x = lr.transmit(pay, p, fs, **kw)
    fr = lr.Demod(p, fs, mode).decode(x)
    good = [f for f in fr if f.header_ok]
    return fr, good


def assert_decoded(fr, good, pay, cfo=0.0, cfo_tol=None):
    assert len(good) == 1, [(f.header_ok, f.crc_ok) for f in fr]
    f = good[0]
    assert f.payload == pay and f.crc_ok and f.ok
    assert f.sync_ok and f.sync_word == 0x12
    if cfo_tol is not None:
        assert abs(f.cfo_hz - cfo) < cfo_tol, (f.cfo_hz, cfo)
    return f


@pytest.mark.parametrize("sf", [5, 7, 9])
@pytest.mark.parametrize("fsmode", ["4M", "2bw"])
@pytest.mark.parametrize("cfo", [-40e3, 40e3])
def test_modem_bw812_cfo_and_sample_clock_offset(sf, fsmode, cfo):
    bw = 812500
    fs = 4e6 if fsmode == "4M" else 2 * bw
    p = lr.Params(sf=sf, bw=bw, cr=2)
    rng = np.random.default_rng(sf + abs(int(cfo)) + (cfo < 0))
    pay = rand_payload(rng, 23)
    fr, good = roundtrip(p, fs, pay, cfo_hz=cfo, sfo_ppm=20.0, timing=float(rng.uniform(0, 40)))
    f = assert_decoded(fr, good, pay, cfo, cfo_tol=0.05 * bw / p.N * 2 + 100)
    assert abs(f.sfo_ppm - 20) < 60 + 1.0e5 / p.N / 20  # coarse: the loop estimate is noisy


@pytest.mark.parametrize("sf", [5, 7, 9])
@pytest.mark.parametrize("fsmode", ["4M", "2bw"])
@pytest.mark.parametrize("cfo", [-40e3, 0.0, 40e3])
def test_modem_bw203_cfo(sf, fsmode, cfo):
    bw = 203125
    fs = 4e6 if fsmode == "4M" else 2 * bw
    if sf == 9 and fsmode == "4M" and cfo == 0.0:
        pytest.skip("covered by the +-40 kHz cases, saves time")
    p = lr.Params(sf=sf, bw=bw, cr=1)
    rng = np.random.default_rng(sf + abs(int(cfo)) + (cfo < 0))
    pay = rand_payload(rng, 17)
    fr, good = roundtrip(p, fs, pay, cfo_hz=cfo, timing=float(rng.uniform(0, 200)))
    assert_decoded(fr, good, pay, cfo, cfo_tol=0.05 * bw / p.N * 2 + 100)


@slow
@pytest.mark.parametrize("bw,cfo,ppm", [(812500, 40e3, 20.0), (812500, -40e3, 20.0), (203125, 40e3, 0.0)])
@pytest.mark.parametrize("fsmode", ["4M", "2bw"])
def test_modem_sf12(bw, cfo, ppm, fsmode):
    fs = 4e6 if fsmode == "4M" else 2 * bw
    p = lr.Params(sf=12, bw=bw, cr=4)
    pay = bytes(range(60))
    fr, good = roundtrip(p, fs, pay, cfo_hz=cfo, sfo_ppm=ppm, timing=12.3)
    assert_decoded(fr, good, pay, cfo, cfo_tol=300)


@pytest.mark.parametrize("mode", ["fw", "ideal"])
def test_ideal_and_firmware_receivers_agree(mode):
    p = lr.Params(sf=7, bw=812500, cr=3)
    pay = bytes(range(31))
    fr, good = roundtrip(p, 4e6, pay, mode=mode, cfo_hz=-25e3, sfo_ppm=-15.0, timing=5.5)
    assert_decoded(fr, good, pay, -25e3, cfo_tol=300)


@pytest.mark.parametrize("fs", [3.3e6, 2.9e6, 4.1e6, 1.7e6, 2.5 * 812500, 5e6])
def test_off_nominal_sample_rates(fs):
    p = lr.Params(sf=7, bw=812500, cr=1)
    pay = bytes(range(10, 40))
    fr, good = roundtrip(p, fs, pay, cfo_hz=12e3, timing=3.14159)
    assert_decoded(fr, good, pay, 12e3, cfo_tol=300)


@pytest.mark.parametrize("sf", [5, 7, 9])
def test_noise_ten_db_above_the_demodulator_limit(sf):
    """SNR = datasheet limit + 10 dB (SF7: +2.5 dB in the bandwidth): all frames decode with CFO,
    sample clock offset and random timing."""
    bw, fs = 812500, 4e6
    p = lr.Params(sf=sf, bw=bw, cr=1)
    snr = lr.SNR_LIMIT_DB[sf] + 10.0
    rng = np.random.default_rng(100 + sf)
    n = 6
    ok = 0
    for i in range(n):
        pay = rand_payload(rng, 12)
        fr, good = roundtrip(p, fs, pay, snr_db=snr, rng=rng, cfo_hz=float(rng.uniform(-40e3, 40e3)),
                             sfo_ppm=float(rng.uniform(-20, 20)), timing=float(rng.uniform(0, 30)))
        ok += len(good) >= 1 and good[0].payload == pay and good[0].crc_ok is True
    assert ok == n, "PER %d/%d at %.1f dB" % (n - ok, n, snr)


def test_snr_estimate_tracks_the_true_snr():
    p = lr.Params(sf=7, bw=812500)
    rng = np.random.default_rng(5)
    est = []
    for snr in (0.0, 6.0):
        fr, good = roundtrip(p, 4e6, bytes(range(20)), snr_db=snr, rng=rng)
        assert len(good) == 1
        est.append(good[0].snr_est_db)
    # the firmware path loses signal (chip integration), so the estimate sits below the truth
    assert est[1] - est[0] > 3.0
    assert -6.0 < est[0] - 0.0 < 1.0 and -6.0 < est[1] - 6.0 < 1.0, est


def test_iq_inversion():
    pay = bytes(range(1, 21))
    p = lr.Params(sf=7, bw=812500, iq_inverted=True)
    x = lr.transmit(pay, p, 4e6, cfo_hz=15e3)
    # receiver set up for inverted IQ decodes and reports the CFO with the right sign
    fr = lr.Demod(p, 4e6).decode(x)
    f = [f for f in fr if f.header_ok][0]
    assert f.payload == pay and f.crc_ok and abs(f.cfo_hz - 15e3) < 300
    # a normal receiver sees nothing valid
    assert not [f for f in lr.Demod(p.replace(iq_inverted=False), 4e6).decode(x) if f.crc_ok]
    # automatic: tries both
    fr, inv = lr.decode_auto_iq(x, p.replace(iq_inverted=False), 4e6)
    assert inv is True and fr[0].payload == pay
    fr, inv = lr.decode_auto_iq(lr.transmit(pay, p.replace(iq_inverted=False), 4e6),
                                p.replace(iq_inverted=False), 4e6)
    assert inv is False and fr[0].payload == pay


def test_multiple_frames_in_one_capture_and_garbage_between():
    p = lr.Params(sf=7, bw=812500, cr=2)
    rng = np.random.default_rng(9)
    pays = [rand_payload(rng, n) for n in (5, 40, 1)]
    gap = np.zeros(int(2.7 * p.N * 4e6 / p.bw), dtype=complex)
    parts = [gap]
    for i, pay in enumerate(pays):
        parts += [lr.transmit(pay, p, 4e6, cfo_hz=(i - 1) * 20e3, timing=i * 7.7, lead=0.0, tail=0.0), gap]
    x = np.concatenate(parts)
    x = x + 0.05 * (rng.standard_normal(len(x)) + 1j * rng.standard_normal(len(x)))
    fr = [f for f in lr.Demod(p, 4e6).decode(x) if f.header_ok]
    assert [f.payload for f in fr] == pays
    assert all(a.end <= b.start for a, b in zip(fr, fr[1:]))


def test_wrong_sync_word_is_reported_not_hidden():
    p = lr.Params(sf=7, sync_word=0x34)
    x = lr.transmit(bytes(range(9)), p, 4e6)
    f = lr.Demod(lr.Params(sf=7, sync_word=0x12), 4e6).decode(x)[0]
    assert f.payload == bytes(range(9)) and not f.sync_ok and f.sync_word == 0x34


def test_implicit_header_modem():
    p = lr.Params(sf=8, bw=406250, cr=3, explicit=False, crc=True, implicit_len=11)
    pay = bytes(range(11))
    fr, good = roundtrip(p, 4e6, pay, cfo_hz=9e3, timing=2.5)
    assert len(good) == 1 and good[0].payload == pay and good[0].crc_ok and good[0].header is None


def test_truncated_capture_gives_no_crc_pass():
    p = lr.Params(sf=7)
    x = lr.transmit(bytes(range(30)), p, 4e6)
    fr = lr.Demod(p, 4e6).decode(x[: int(len(x) * 0.8)])
    assert not [f for f in fr if f.crc_ok]


def test_pure_noise_gives_no_frames():
    rng = np.random.default_rng(2)
    for sf in (5, 7, 9):
        p = lr.Params(sf=sf)
        n = int(30 * p.N * 4e6 / p.bw)
        x = rng.standard_normal(n) + 1j * rng.standard_normal(n)
        assert not [f for f in lr.Demod(p, 4e6).decode(x) if f.crc_ok]


# ------------------------------------------------------------------------------------------------
# Files and CLI
# ------------------------------------------------------------------------------------------------


def test_read_iq_formats_and_switches(tmp_path):
    rng = np.random.default_rng(4)
    x = (rng.uniform(-0.9, 0.9, 64) + 1j * rng.uniform(-0.9, 0.9, 64)).astype(np.complex64)
    # cs16
    raw = np.empty(128, dtype="<i2")
    raw[0::2], raw[1::2] = np.round(x.real * 32767), np.round(x.imag * 32767)
    (tmp_path / "a.cs16").write_bytes(raw.tobytes())
    y = lr.read_iq(tmp_path / "a.cs16")
    assert np.allclose(y, x, atol=2e-4)
    # cs8
    raw8 = np.empty(128, dtype="i1")
    raw8[0::2], raw8[1::2] = np.round(x.real * 127), np.round(x.imag * 127)
    (tmp_path / "a.cs8").write_bytes(raw8.tobytes())
    assert np.allclose(lr.read_iq(tmp_path / "a.cs8"), x, atol=0.02)
    # complex64, explicit format on an odd name
    x.tofile(tmp_path / "a.raw")
    assert np.array_equal(lr.read_iq(tmp_path / "a.raw", "complex64"), x)
    assert np.array_equal(lr.read_iq(tmp_path / "a.raw", "cf32", start=10, count=5), x[10:15])
    with pytest.raises(ValueError):
        lr.read_iq(tmp_path / "a.raw")  # no known extension
    # switches
    z = lr.read_iq(tmp_path / "a.raw", "cf32", swap_iq=True)
    assert np.allclose(z, x.imag + 1j * x.real)
    assert np.allclose(lr.read_iq(tmp_path / "a.raw", "cf32", conj=True), np.conj(x))
    dc = (x + (0.3 - 0.2j)).astype(np.complex64)
    dc.tofile(tmp_path / "dc.raw")
    z = lr.read_iq(tmp_path / "dc.raw", "cf32", dc_removal=True)
    assert abs(z.mean()) < 1e-6
    off = lr.read_iq(tmp_path / "a.raw", "cf32", fs=1e6, offset_hz=1e5)
    n = np.arange(64)
    assert np.allclose(off, x * np.exp(-1j * lr.TAU * 1e5 * n / 1e6), atol=1e-5)
    with pytest.raises(ValueError):
        lr.read_iq(tmp_path / "a.raw", "cf32", offset_hz=1e5)


def test_cli_gen_dec_through_files_with_dc_offset_and_swapped_iq(tmp_path, run_main, capsys):
    tool = lr
    out = tmp_path / "f.cs16"
    run_main(tool, "gen", out, "--sf", "7", "--bw", "812500", "--cr", "2", "--hex", "deadbeef0102",
             "--fs", "4e6", "--cfo", "9000", "--sto", "1.5", "--snr", "10", "--repeat", "2")
    assert "payload 6 bytes deadbeef0102" in capsys.readouterr().out
    assert out.stat().st_size % 4 == 0
    assert run_main(tool, "dec", out, "--sf", "7", "--bw", "812500", "--cr", "2", "--fs", "4e6") == 0
    lines = [ln for ln in capsys.readouterr().out.splitlines() if ln.startswith("frame")]
    assert len(lines) == 2
    for ln in lines:
        assert "crc=ok" in ln and "data=deadbeef0102" in ln and "len=6" in ln

    # DC offset and a mixer offset in the file, cs8, swapped I/Q
    x = lr.read_iq(out)
    n = np.arange(len(x))
    y = x * np.exp(1j * lr.TAU * 150e3 * n / 4e6) + (0.2 + 0.1j)
    z = (y.imag + 1j * y.real)  # swapped
    m = max(np.abs(z.real).max(), np.abs(z.imag).max())
    raw = np.empty(2 * len(z), dtype="i1")
    raw[0::2], raw[1::2] = np.round(z.real / m * 120), np.round(z.imag / m * 120)
    (tmp_path / "g.cs8").write_bytes(raw.tobytes())
    assert run_main(tool, "dec", tmp_path / "g.cs8", "--sf", "7", "--bw", "812500", "--cr", "2",
                    "--fs", "4e6", "--offset", "150000", "--dc", "--swap-iq") == 0
    lines = [ln for ln in capsys.readouterr().out.splitlines() if ln.startswith("frame")]
    assert len(lines) == 2 and all("data=deadbeef0102" in ln for ln in lines), lines

    assert run_main(tool, "dec", out, "--sf", "9", "--fs", "4e6") == 1  # wrong SF: nothing
    assert "no frames" in capsys.readouterr().out


def test_cli_sweep_prints_rows(run_main, capsys):
    run_main(lr, "sweep", "--sf", "5", "--bw", "812500", "--fs", "4e6", "--snr-from", "-4", "--snr-to",
             "6", "--step", "5", "--trials", "3", "--length", "4")
    rows = [ln for ln in capsys.readouterr().out.splitlines() if not ln.startswith("#")]
    assert len(rows) == 3
    per_at_6 = float(rows[-1].split()[1])
    assert per_at_6 == 0.0


@slow
def test_sweep_per_against_theory_sf7():
    """PER versus SNR for SF7 / BW 812.5 kHz at fs = 4 MS/s, random CFO, 20 ppm: the frame error
    rate follows the symbol error rate of the ideal theory shifted by the receiver's loss."""
    p = lr.Params(sf=7, bw=812500, cr=1)
    rows = lr.sweep(p, 4e6, [-8.0, -4.0, 0.0], trials=30, length=16, cfo_hz=30e3, sfo_ppm=20.0)
    per = {r[0]: r[1] for r in rows}
    assert per[0.0] <= 0.05
    assert per[-4.0] <= 0.5
    assert per[-8.0] >= per[-4.0] >= per[0.0]


# ------------------------------------------------------------------------------------------------
# SF5/6 gap after the SFD, time on air, carrier offset prior and search, chirp direction
# ------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("sf", [5, 6, 7, 8])
def test_sfd_gap_symbols_only_at_sf5_and_6(sf):
    p = lr.Params(sf=sf)
    ch = lr.frame_chirps([3, 4], p)
    gap = 2 if sf < 7 else 0
    assert p.sfd_gap == gap
    # preamble, 2 sync, 2.25 down, gap (upchirps of value 1, as the SX1280 sends), 2 payload symbols
    assert [c[0] for c in ch] == ["up"] * 14 + ["down"] * 3 + ["up"] * (gap + 2)
    assert [c[1] for c in ch[17:17 + gap]] == [1] * gap
    assert [c[1] for c in ch[-2:]] == [3, 4]
    assert lr.Params(sf=sf, quirks=lr.Quirks(sf56_sfd_gap=0)).sfd_gap == 0


@pytest.mark.parametrize("sf", [5, 6, 7, 9, 11])
@pytest.mark.parametrize("n", [0, 16, 100])
def test_time_on_air_counts_the_gap_and_matches_the_modulator(sf, n):
    p = lr.Params(sf=sf, bw=812500, cr=2)
    syms = lr.payload_symbol_count(n, p)
    gap = 2 if sf < 7 else 0
    assert lr.time_on_air(n, p) == pytest.approx((12 + 4.25 + gap + syms) * p.N / p.bw)
    x = lr.transmit(bytes(n), p, 1625000.0, lead=0.0, tail=0.0)
    assert abs(len(x) / 1625000.0 - lr.time_on_air(n, p)) < 3e-6 * 4
    off = lr.time_on_air(n, p.replace(quirks=lr.Quirks(sf56_sfd_gap=0)))
    assert lr.time_on_air(n, p) - off == pytest.approx(gap * p.N / p.bw)


@pytest.mark.parametrize("sf", [5, 6])
def test_sf56_round_trip_needs_both_sides_to_agree_on_the_gap(sf):
    pay = bytes(range(0x30, 0x40))
    p = lr.Params(sf=sf, bw=812500, cr=1, iq_inverted=True)
    x = lr.transmit(pay, p, 2e6, cfo_hz=-130e3)
    fr = lr.Demod(p, 2e6).decode(x)
    assert fr[0].crc_ok and fr[0].payload == pay
    for gap in (0, 1, 3):
        q = p.replace(quirks=lr.Quirks(sf56_sfd_gap=gap))
        assert not [f for f in lr.Demod(q, 2e6).decode(x) if f.crc_ok]
        y = lr.transmit(pay, q, 2e6)
        assert not [f for f in lr.Demod(p, 2e6).decode(y) if f.crc_ok]
        assert [f for f in lr.Demod(q, 2e6).decode(y) if f.crc_ok]


@pytest.mark.parametrize("inv", [False, True])
def test_cfo_prior_beyond_the_receiver_range(inv):
    pay = bytes(range(0x30, 0x40))
    p = lr.Params(sf=9, bw=203125, cr=1, iq_inverted=inv)
    for cfo in (-120e3, 120e3):
        x = lr.transmit(pay, p, 2e6, cfo_hz=cfo, snr_db=0.0, rng=np.random.default_rng(3))
        assert not [f for f in lr.Demod(p, 2e6).decode(x) if f.crc_ok]  # beyond BW/4 = 51 kHz
        fr = lr.Demod(p, 2e6, cfo_prior_hz=cfo).decode(x)
        assert fr[0].crc_ok and fr[0].payload == pay and abs(fr[0].cfo_hz - cfo) < 200
        # a prior that is a little off is made up by the receiver
        fr = lr.Demod(p, 2e6, cfo_prior_hz=cfo + 20e3).decode(x)
        assert fr[0].crc_ok and abs(fr[0].cfo_hz - cfo) < 200


def test_cfo_search_hypotheses_cover_the_range():
    p = lr.Params(sf=7, bw=203125)
    h = lr.Demod(p, 2e6, cfo_search_hz=150e3)._hypotheses()
    step = 203125 / 4.0
    assert h[0] == 0 and sorted(h) == pytest.approx([k * step for k in range(-3, 4)])
    assert max(h) >= 150e3 - step / 2 and min(h) <= -150e3 + step / 2
    assert lr.Demod(p, 2e6, cfo_prior_hz=5e3)._hypotheses() == [5e3]  # search off
    assert lr.Demod(p, 2e6, cfo_prior_hz=5e3, cfo_search_hz=60e3)._hypotheses()[0] == 5e3


@pytest.mark.parametrize("cfo", [-130.5e3, -75e3, 0.0, 99e3, 140e3])
def test_cfo_search_finds_a_packet_without_prior_knowledge(cfo):
    pay = bytes(range(0x30, 0x40))
    p = lr.Params(sf=8, bw=203125, cr=1, iq_inverted=True)
    x = lr.transmit(pay, p, 2e6, cfo_hz=cfo, snr_db=3.0, rng=np.random.default_rng(4))
    fr = lr.Demod(p, 2e6, cfo_search_hz=150e3).decode(x)
    assert fr and fr[0].header_ok and fr[0].crc_ok and fr[0].payload == pay
    assert abs(fr[0].cfo_hz - cfo) < 300


def test_cfo_search_on_noise_gives_no_frames():
    rng = np.random.default_rng(11)
    p = lr.Params(sf=7, bw=203125)
    for _ in range(3):
        x = rng.standard_normal(250000) + 1j * rng.standard_normal(250000)
        fr, _ = lr.decode_auto_iq(x, p, 2e6, cfo_search_hz=150e3)
        assert not [f for f in fr if f.header_ok]


def dechirp_ratio(x, fs, bw, sf, start, sgn):
    """Peak to mean power of the FFT of one symbol window, dechirped against a chirp that rises
    (sgn +1) or falls (sgn -1). The window is aligned to a symbol, so no unwrapping is needed."""
    n = int(round((1 << sf) / bw * fs))
    t = np.arange(n) / fs
    k = bw * bw / (1 << sf)  # chirp rate in Hz/s, instantaneous frequency sgn * k * (t - T/2)
    ref = np.exp(1j * lr.TAU * sgn * k * (t * t / 2.0 - t * (1 << sf) / bw / 2.0))
    F = np.abs(np.fft.fft(x[start:start + n] * np.conj(ref), 8 * n)) ** 2
    return F.max() / F.mean()


@pytest.mark.parametrize("sf", [5, 7, 9])
@pytest.mark.parametrize("inv", [False, True])
def test_preamble_direction_follows_iq_inverted(sf, inv):
    """iq_inverted False is standard LoRa (rising chirps), True falls. Decided by dechirping against
    both directions on symbol aligned windows, not by the slope of an unwrapped phase."""
    bw, fs = 812500.0, 1625000.0 * 2
    p = lr.Params(sf=sf, bw=bw, iq_inverted=inv)
    x = lr.transmit(b"\x30\x31", p, fs, lead=0.0, tail=0.0)
    n = int(round(p.N / bw * fs))
    for sym in (1, 4, 8):  # inside the 12 programmed upchirps
        up = dechirp_ratio(x, fs, bw, sf, sym * n, +1)
        down = dechirp_ratio(x, fs, bw, sf, sym * n, -1)
        hi, lo = (down, up) if inv else (up, down)
        assert hi > 20 and hi > 4 * lo, (sym, up, down)
    # the SFD runs the other way
    sfd = (12 + 2) * n
    up = dechirp_ratio(x, fs, bw, sf, sfd, +1)
    down = dechirp_ratio(x, fs, bw, sf, sfd, -1)
    hi, lo = (up, down) if inv else (down, up)
    assert hi > 20 and hi > 4 * lo, (up, down)
