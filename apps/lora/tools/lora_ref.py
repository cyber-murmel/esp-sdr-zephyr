#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Software reference modem for 2.4 GHz LoRa (Semtech SX1280 style), host Python with numpy.

A clean library plus a small CLI (gen, dec, sweep):

  coding chain   whitening, Hamming FEC, diagonal interleaver (with the reduced-rate layout of the
                 header block and of LDRO), Gray map, explicit header with checksum, CRC16
  modulator      symbols to phase-continuous complex baseband at any sample rate fs, with CFO,
                 sample clock offset, timing offset, noise (SNR in the bandwidth) and IQ inversion
  demodulator    the receive path the firmware is meant to use ("dechirp then decimate": multiply by
                 a phase-accumulator downchirp at fs, integrate into 2^SF chip bins with fractional
                 boundaries, FFT of size 2^SF, peak), plus an "ideal" variant that resamples to
                 exactly fs = BW first; preamble detection, CFO and STO estimation from the up and
                 down chirps, SFD search, sample clock tracking, header and payload decode
  I/Q files      .cs16, .cs8, complex64

Everything that is not certain for the SX1280 lives in `Quirks` (one place to patch once captures
exist). The whitening, the header checksum and the CRC are separate functions that `Quirks` can
override.

Sources the tables and algorithms were derived from (read as data, nothing copied verbatim, the
numeric tables are facts of the air interface):
  gr-lora_sdr (tapparelj, GPL-3.0) lib/tables.h (whitening sequence), lib/header_impl.cc (header
    nibbles and checksum equations), lib/add_crc_impl.cc and lib/crc_verif_impl.cc (CRC16 over
    N-2 bytes xor the last two bytes, CRC not whitened), lib/hamming_enc_impl.cc (parity
    equations), lib/interleaver_impl.cc and lib/deinterleaver_impl.cc (diagonal interleaver, the
    first block of SF-2 words at 4/8, the LDRO block size), lib/gray_demap_impl.cc and
    lib/gray_mapping_impl.cc (Gray map and the +1 symbol offset), lib/modulate_impl.cc (frame
    layout: preamble, two sync symbols of nibble << 3, 2.25 downchirps).
  jkadbear/LoRaPHY (MIT) LoRaPHY.m: header checksum matrix, the CRC rules for payloads of 0, 1 and 2
    bytes, the +1 / *4 + 1 symbol mapping, and the published decode example used as a known answer.
  discovery/hw-discovery/lora24.md of this workspace: SX1280 notes (LDRO from SF 11, sync word
    nibbles, SF5/6 extra symbols, IQ polarity).
"""

import argparse
import dataclasses
import math
import sys
from dataclasses import dataclass, field
from typing import Callable, List, Optional

import numpy as np

TAU = 2.0 * math.pi

BANDWIDTHS = (203125, 406250, 812500, 1625000)

# Semtech demodulator SNR limits (SX127x/SX126x datasheets) in dB, in the bandwidth.
SNR_LIMIT_DB = {5: -2.5, 6: -5.0, 7: -7.5, 8: -10.0, 9: -12.5, 10: -15.0, 11: -17.5, 12: -20.0}


# ----------------------------------------------------------------------------------------------
# Parameters and quirks
# ----------------------------------------------------------------------------------------------


@dataclass
class Quirks:
    """Assumptions about the air interface. Confirmed for the SX1280 on 38 recordings (SF5 to 12, BW
    203 to 1625 kHz, CR 4/5 and 4/8, explicit header, CRC, sync 0x12): whitening, header checksum,
    CRC, Gray and +1 offset, interleaver, Hamming, sync word, LDRO from SF11, the SF5/6 framing
    below. Not covered: implicit header, CRC off, other sync words, long interleaving.

    Each field says what it assumes and where the assumption comes from. The three callables, if
    set, replace the corresponding default function so a different algorithm can be patched in
    without touching the rest.
    """

    # Whitening: LFSR x^8 + x^6 + x^5 + x^4 + 1, seed 0xFF, one byte per step, restarted at the
    # first payload byte (the header is not whitened). Source: gr-lora_sdr tables.h, LoRaPHY.m.
    whiten_seed: int = 0xFF
    # gr-lora_sdr and LoRaPHY do not whiten the two CRC bytes. Confirmed on the SX1280 (CRC ok).
    whiten_crc: bool = False
    # Fill nibble for the last, partial interleaver block (gr-lora_sdr: 0; LoRaPHY pads 0xFF
    # bytes). Invisible to a receiver, visible on air only as chirp values.
    pad_nibble: int = 0
    # Sync word byte to the two sync symbols: nibble << 3 each (0x12 -> 8, 16). Source:
    # gr-lora_sdr modulate_impl.cc, LoRaPHY netid 24/32 for 0x34. SX1280 the same (confirmed for
    # 0x12; RadioLib writes the byte as 0x14 0x24 control nibbles to 0x944/0x945).
    sync_nibble_shift: int = 3
    # Gray mapping on TX: chirp value = (inverse_gray(word) + symbol_offset) mod 2^SF; header and
    # LDRO symbols carry SF-2 bits: chirp value = inverse_gray(word) * 4 + symbol_offset.
    symbol_offset: int = 1
    # SF5/6: the explicit header (5 nibbles) does not fit the SF-2 words of the first block, so the
    # first block holds SF words (full rate symbols), 8 symbols at 4/8. MEASURED on 12 SX1280
    # recordings (SF5 and SF6, BW 203 to 1625): full rate first block together with the 2 symbols
    # below decodes 12 of 12, an SF-2 first block 0 of 12.
    sf56_first_block_full_rate: bool = True
    # SF5/6: two extra symbols sit between the 2.25 symbol SFD and the first payload symbol (the
    # time on air has 6.25 instead of 4.25 symbols there, RadioLib). MEASURED: payload shift of +2
    # symbols decodes 12 of 12, any other shift 0 of 12. Their content (measured on 12 recordings,
    # all BW and CR): upchirps of value 1 (= symbol_offset), the same relative to the preamble
    # as in a payload symbol of data 0. The demodulator skips them. 0 turns them off (not for the
    # SX1280).
    sf56_sfd_gap: int = 2
    # gr-lora_sdr rejects a header with payload length 0; LoRaPHY accepts it. SX1280 errata 16.2
    # ("additional header checks required") hints that the chip checks more than the checksum.
    reject_zero_length: bool = False
    # Receiver: rounding of reduced-rate (SF-2 bit) symbols tolerates this many chips of error
    # (the chirp value is expected on the grid 4 * k + symbol_offset).
    reduced_round: int = 2
    # Overrides, each None for the default function.
    whiten_fn: Optional[Callable] = None  # (data: bytes, start_index: int, quirks) -> bytes
    header_checksum_fn: Optional[Callable] = None  # (n0, n1, n2) -> 5 bit checksum
    crc_fn: Optional[Callable] = None  # (payload: bytes) -> 16 bit value, sent low byte first


@dataclass
class Params:
    sf: int = 7
    bw: float = 812500.0
    cr: int = 1  # 1..4 for 4/5..4/8
    explicit: bool = True  # explicit header
    crc: bool = True
    sync_word: int = 0x12
    preamble: int = 12  # programmed upchirps (RadioLib, Meshtastic, MeshCore default 12)
    ldro: Optional[bool] = None  # None: SX1280 rule, on for SF >= 11
    iq_inverted: bool = False
    implicit_len: int = 0  # payload length, only for implicit header
    quirks: Quirks = field(default_factory=Quirks)

    def __post_init__(self):
        if not 5 <= self.sf <= 12:
            raise ValueError("sf must be 5..12")
        if not 1 <= self.cr <= 4:
            raise ValueError("cr must be 1..4 (4/5..4/8)")
        if self.bw <= 0:
            raise ValueError("bw must be positive")

    @property
    def N(self):
        return 1 << self.sf

    @property
    def ldro_on(self):
        if self.ldro is None:
            return self.sf >= 11
        return bool(self.ldro)

    @property
    def sfd_gap(self):
        """Symbols between the SFD and the payload: 2 at SF5/6 (Quirks.sf56_sfd_gap), else 0."""
        return self.quirks.sf56_sfd_gap if self.sf < 7 else 0

    @property
    def sf_payload(self):
        """Words per interleaver block after the first one."""
        return self.sf - 2 if self.ldro_on else self.sf

    @property
    def sf_first(self):
        """Words in the first (header) block, which is always sent at 4/8."""
        if self.sf < 7 and self.quirks.sf56_first_block_full_rate:
            return self.sf
        return self.sf - 2

    def replace(self, **kw):
        return dataclasses.replace(self, **kw)


# ----------------------------------------------------------------------------------------------
# Coding chain
# ----------------------------------------------------------------------------------------------

_WHITEN = {}


def whitening_sequence(n, seed=0xFF):
    """Whitening bytes: LFSR x^8+x^6+x^5+x^4+1, 255 byte period. The default seed reproduces the
    table in gr-lora_sdr tables.h and LoRaPHY.m (a test checks it)."""
    tab = _WHITEN.get(seed)
    if tab is None:
        tab = []
        s = seed
        for _ in range(255):
            tab.append(s)
            fb = ((s >> 7) ^ (s >> 5) ^ (s >> 4) ^ (s >> 3)) & 1
            s = ((s << 1) & 0xFF) | fb
        _WHITEN[seed] = tab
    return [tab[i % 255] for i in range(n)]


def whiten(data, start=0, quirks=None):
    """XOR `data` with the whitening sequence from index `start`. Self-inverse."""
    quirks = quirks or Quirks()
    if quirks.whiten_fn is not None:
        return bytes(quirks.whiten_fn(data, start, quirks))
    seq = whitening_sequence(start + len(data), quirks.whiten_seed)[start:]
    return bytes(b ^ s for b, s in zip(data, seq))


def crc16_ccitt(data, crc=0):
    """CRC-16, polynomial 0x1021, initial value 0, no reflection, no final xor."""
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def payload_crc(payload, quirks=None):
    """The 16 bit CRC field: CRC16 over all but the last two payload bytes, xor the last two bytes
    (second to last as the high byte). Sent low byte first. Payloads of 0, 1 and 2 bytes follow
    from the same rule with missing bytes as 0 (LoRaPHY.m calc_crc gives [0 0], [d0 0], [d1 d0])."""
    quirks = quirks or Quirks()
    if quirks.crc_fn is not None:
        return quirks.crc_fn(payload) & 0xFFFF
    n = len(payload)
    crc = crc16_ccitt(payload[: max(n - 2, 0)])
    hi = payload[n - 2] if n >= 2 else 0
    lo = payload[n - 1] if n >= 1 else 0
    return crc ^ (hi << 8) ^ lo


# Header checksum: 5 parity bits over the 12 bits of nibbles 0..2 (msb first). The matrix is the
# one of LoRaPHY.m (header_checksum_matrix), identical to the equations of gr-lora_sdr
# header_impl.cc. Row 0 is the single bit in nibble 3, rows 1..4 the bits of nibble 4.
_HDR_MATRIX = (
    (1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0),
    (1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1),
    (0, 1, 0, 0, 1, 0, 0, 1, 1, 0, 1, 0),
    (0, 0, 1, 0, 0, 1, 0, 1, 0, 1, 1, 1),
    (0, 0, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1),
)


def header_checksum(n0, n1, n2, quirks=None):
    quirks = quirks or Quirks()
    if quirks.header_checksum_fn is not None:
        return quirks.header_checksum_fn(n0, n1, n2) & 0x1F
    bits = [(n >> (3 - i)) & 1 for n in (n0, n1, n2) for i in range(4)]
    out = 0
    for row in _HDR_MATRIX:
        out = (out << 1) | (sum(r & b for r, b in zip(row, bits)) & 1)
    return out


@dataclass
class Header:
    length: int
    cr: int
    crc: bool
    checksum_ok: bool
    nibbles: tuple = ()

    @property
    def valid(self):
        return self.checksum_ok and 1 <= self.cr <= 4


def build_header(length, cr, crc, quirks=None):
    """Five header nibbles: length (2), cr << 1 | crc, checksum (1 bit + 4 bits)."""
    n0, n1, n2 = length >> 4, length & 15, (cr << 1) | int(bool(crc))
    chk = header_checksum(n0, n1, n2, quirks)
    return [n0, n1, n2, (chk >> 4) & 1, chk & 15]


def parse_header(nibbles, quirks=None):
    n0, n1, n2, n3, n4 = (int(v) & 15 for v in nibbles[:5])
    chk = ((n3 & 1) << 4) | n4
    ok = chk == header_checksum(n0, n1, n2, quirks)
    length = (n0 << 4) | n1
    if quirks is not None and quirks.reject_zero_length and length == 0:
        ok = False
    return Header(length, n2 >> 1, bool(n2 & 1), ok, (n0, n1, n2, n3, n4))


def _parity_bits(nib):
    b0, b1, b2, b3 = nib & 1, (nib >> 1) & 1, (nib >> 2) & 1, (nib >> 3) & 1
    return (b0 ^ b1 ^ b2, b1 ^ b2 ^ b3, b0 ^ b1 ^ b3, b0 ^ b2 ^ b3)  # columns 4..7 at 4/8


def hamming_encode(nib, cr):
    """Codeword as an int where bit i is column i of the interleaver: columns 0..3 the nibble
    (lsb first), then the parities. 4/5: one overall parity; 4/6..4/8: the first 2, 3, 4 of
    (b0^b1^b2, b1^b2^b3, b0^b1^b3, b0^b2^b3). Source: gr-lora_sdr hamming_enc_impl.cc."""
    if cr == 1:
        return nib | ((bin(nib).count("1") & 1) << 4)
    p = _parity_bits(nib)
    cw = nib
    for i in range(cr):
        cw |= p[i] << (4 + i)
    return cw


_HAM_LUT = {cr: [hamming_encode(n, cr) for n in range(16)] for cr in (1, 2, 3, 4)}


def hamming_decode(cw, cr):
    """Nearest codeword decode. Returns (nibble, error_flag). 4/7 and 4/8 correct one bit; 4/5
    and 4/6 only detect (the data bits are returned unchanged)."""
    lut = _HAM_LUT[cr]
    best, bd = cw & 15, None
    for n in range(16):
        d = bin(lut[n] ^ cw).count("1")
        if bd is None or d < bd or (d == bd and n == (cw & 15)):
            best, bd = n, d
    return best, bd != 0


def gray_encode(v):
    return v ^ (v >> 1)


def gray_decode(v):
    r = v
    v >>= 1
    while v:
        r ^= v
        v >>= 1
    return r


def interleave_block(words, cw_len, sf_app):
    """sf_app codewords of cw_len columns to cw_len symbols of sf_app bits.
    bit j (msb first) of symbol i = column i of word (i - j - 1) mod sf_app. Source: gr-lora_sdr
    interleaver_impl.cc."""
    out = []
    for i in range(cw_len):
        v = 0
        for j in range(sf_app):
            v = (v << 1) | ((words[(i - j - 1) % sf_app] >> i) & 1)
        out.append(v)
    return out


def deinterleave_block(syms, cw_len, sf_app):
    words = [0] * sf_app
    for i in range(cw_len):
        v = syms[i]
        for j in range(sf_app):
            bit = (v >> (sf_app - 1 - j)) & 1
            words[(i - j - 1) % sf_app] |= bit << i
    return words


def _nibble_stream(payload, p):
    q = p.quirks
    nib = []
    if p.explicit:
        nib += build_header(len(payload), p.cr, p.crc, q)
    body = whiten(payload, 0, q)
    if p.crc:
        c = payload_crc(payload, q)
        crcb = bytes([c & 255, c >> 8])
        if q.whiten_crc:
            both = whiten(payload + crcb, 0, q)
            body, crcb = both[: len(payload)], both[len(payload):]
        body += crcb
    for b in body:
        nib += [b & 15, b >> 4]
    return nib


def payload_symbol_count(length, p):
    """Number of chirp symbols after the SFD for a payload of `length` bytes."""
    total = 2 * length + (4 if p.crc else 0) + (5 if p.explicit else 0)
    rest = max(0, total - p.sf_first)
    return 8 + -(-rest // p.sf_payload) * (p.cr + 4)


def time_on_air(length, p):
    """Seconds on air of a frame with `length` payload bytes: preamble, 2 sync symbols, 2.25 SFD
    symbols, the SF5/6 gap and the header and payload symbols, each N / BW long."""
    return (p.preamble + 2 + 2.25 + p.sfd_gap + payload_symbol_count(length, p)) * p.N / p.bw


def encode_symbols(payload, p):
    """Payload bytes to the chirp values (0..2^SF-1) of the header and payload symbols."""
    payload = bytes(payload)
    if len(payload) > 255:
        raise ValueError("payload longer than 255 bytes")
    if not p.explicit and p.implicit_len != len(payload):
        raise ValueError("implicit header: params.implicit_len must equal the payload length")
    q, N = p.quirks, p.N
    nib = _nibble_stream(payload, p)
    syms = []
    pos = 0
    first = True
    while first or pos < len(nib):
        cr_blk = 4 if first else p.cr
        sf_app = p.sf_first if first else p.sf_payload
        blk = nib[pos: pos + sf_app]
        blk += [q.pad_nibble] * (sf_app - len(blk))
        pos += sf_app
        words = [hamming_encode(n, cr_blk) for n in blk]
        reduced = sf_app == p.sf - 2
        for v in interleave_block(words, 4 + cr_blk, sf_app):
            g = gray_decode(v)
            syms.append(((g << 2) + q.symbol_offset) % N if reduced else (g + q.symbol_offset) % N)
        first = False
    return syms


def decode_header(syms, p):
    """Header of an explicit-header frame from its first 8 symbols (None if too short)."""
    try:
        return decode_symbols(syms[:8], p, header_only=True)[0]
    except ValueError:
        return None


def decode_symbols(syms, p, header_only=False):
    """Chirp values back to bytes. Returns (Header or None, payload bytes, crc_ok or None,
    nibble_errors). In explicit mode the header decides length, cr and crc; implicit mode takes
    them from `p`. `syms` may be longer than needed. Raises ValueError if too short."""
    q, N = p.quirks, p.N

    def block_vals(chunk, sf_app):
        reduced = sf_app == p.sf - 2
        out = []
        for s in chunk:
            n = (int(s) - q.symbol_offset) % N
            if reduced:
                n = ((n + q.reduced_round) >> 2) % (N >> 2)
            out.append(gray_encode(n))
        return out

    if len(syms) < 8:
        raise ValueError("fewer than 8 symbols")
    errs = 0
    words = deinterleave_block(block_vals(syms[:8], p.sf_first), 8, p.sf_first)
    nib = []
    for w in words:
        n, e = hamming_decode(w, 4)
        nib.append(n)
        errs += e
    hdr = None
    if p.explicit:
        hdr = parse_header(nib, q)
        if not hdr.valid or header_only:
            return hdr, b"", None, errs
        length, cr, crc = hdr.length, hdr.cr, hdr.crc
        nib = nib[5:]
    else:
        length, cr, crc = p.implicit_len, p.cr, p.crc
    need = 2 * length + (4 if crc else 0)
    pos = 8
    sf_app = p.sf_payload
    while len(nib) < need:
        if pos + 4 + cr > len(syms):
            raise ValueError("not enough symbols")
        words = deinterleave_block(block_vals(syms[pos: pos + 4 + cr], sf_app), 4 + cr, sf_app)
        for w in words:
            n, e = hamming_decode(w, cr)
            nib.append(n)
            errs += e
        pos += 4 + cr
    by = bytes(nib[2 * i] | (nib[2 * i + 1] << 4) for i in range(length + (2 if crc else 0)))
    if crc and q.whiten_crc:
        by = whiten(by, 0, q)
        payload, got = by[:length], by[length:]
    elif crc:
        payload, got = whiten(by[:length], 0, q), by[length:]
    else:
        payload, got = whiten(by, 0, q), b""
    crc_ok = None
    if crc:
        crc_ok = payload_crc(payload, q) == (got[0] | (got[1] << 8))
    return hdr, payload, crc_ok, errs


# ----------------------------------------------------------------------------------------------
# Modulator
# ----------------------------------------------------------------------------------------------


def up_phase(t, s, N):
    """Phase in cycles of an upchirp with initial value s at chip time t (0 <= t < N): frequency
    from (s/N - 1/2) BW rising at BW/N per chip, folded down by BW at t = N - s. The phase at the
    fold is continuous because N - s is an integer, and the phase at t = N is an integer."""
    ph = (s / N - 0.5) * t + t * t / (2.0 * N)
    return ph - np.where(t >= N - s, t, 0.0)


def frame_chirps(symbols, p):
    """List of (kind, value, length in chips): preamble, sync, 2.25 downchirps, payload."""
    N = p.N
    q = p.quirks
    hi, lo = (p.sync_word >> 4) & 15, p.sync_word & 15
    sync = [(hi << q.sync_nibble_shift) % N, (lo << q.sync_nibble_shift) % N]
    ch = [("up", 0, N)] * p.preamble
    ch += [("up", sync[0], N), ("up", sync[1], N), ("down", 0, N), ("down", 0, N),
           ("down", 0, N // 4)]
    ch += [("up", q.symbol_offset % N, N)] * p.sfd_gap  # SF5/6 only, SX1280 sends value 1
    ch += [("up", int(s) % N, N) for s in symbols]
    return ch


def modulate(symbols, p, fs, *, cfo_hz=0.0, sfo_ppm=0.0, timing=0.0, snr_db=None, lead=2.5,
             tail=2.5, rng=None):
    """Complex baseband of one frame at sample rate fs.

    symbols  chirp values of the header and payload (encode_symbols)
    cfo_hz   carrier offset of the receiver view (applied after the IQ inversion)
    sfo_ppm  the sampler runs at fs * (1 + ppm 1e-6) relative to the symbol clock
    timing   extra frame delay in samples, fractional
    snr_db   noise added, SNR in the bandwidth (signal power 1, noise power fs/BW * 10^(-snr/10));
             None for no noise
    lead     silence before and after the frame, in symbols
    Phase continuous: every chirp is evaluated at its exact chip time, so a non integer number of
    samples per chip is fine.
    """
    rng = rng if rng is not None else np.random.default_rng()
    N = p.N
    spc = fs / p.bw
    fs_true = fs * (1.0 + sfo_ppm * 1e-6)
    chips_per_sample = p.bw / fs_true
    chirps = frame_chirps(symbols, p)
    total = sum(c[2] for c in chirps)
    lead_n = int(round(lead * N * spc))
    n_tot = lead_n + int(math.ceil(total / chips_per_sample + abs(timing))) + int(
        round(tail * N * spc)) + 2
    n = np.arange(n_tot)
    t = (n - lead_n - timing) * chips_per_sample
    sig = np.zeros(n_tot, dtype=np.complex128)
    t0 = 0
    for kind, s, ln in chirps:
        i0 = int(np.searchsorted(t, t0, "left"))
        i1 = int(np.searchsorted(t, t0 + ln, "left"))
        tl = t[i0:i1] - t0
        ph = up_phase(tl, s, N) if kind == "up" else -up_phase(tl, 0, N)
        sig[i0:i1] = np.exp(1j * TAU * ph)
        t0 += ln
    if p.iq_inverted:
        sig = np.conj(sig)
    if cfo_hz:
        sig *= np.exp(1j * TAU * cfo_hz * n / fs_true)
    if snr_db is not None:
        sigma = math.sqrt(10.0 ** (-snr_db / 10.0) * fs / p.bw / 2.0)
        sig = sig + sigma * (rng.standard_normal(n_tot) + 1j * rng.standard_normal(n_tot))
    return sig


def transmit(payload, p, fs, **kw):
    """encode_symbols + modulate."""
    return modulate(encode_symbols(payload, p), p, fs, **kw)


# ----------------------------------------------------------------------------------------------
# Demodulator
# ----------------------------------------------------------------------------------------------


@dataclass
class Result:
    payload: bytes = b""
    header: Optional[Header] = None
    crc_ok: Optional[bool] = None  # None: no CRC in the frame or no payload decoded
    header_ok: bool = False
    snr_est_db: float = float("nan")
    cfo_hz: float = 0.0
    sto: float = 0.0  # window offset of the detection grid in chips, (-N/2, N/2]
    sfo_ppm: float = 0.0
    sync_word: Optional[int] = None  # measured from the two sync symbols (lossy at SF5/6)
    sync_ok: bool = False
    symbols: List[int] = field(default_factory=list)  # raw chirp values of header + payload
    nibble_errors: int = 0
    start: float = 0.0  # sample index of the first SFD downchirp
    end: float = 0.0  # sample index after the last payload symbol, 0 if the capture ended
    ok: bool = False  # header valid and, if there is a CRC, the CRC matches


def _wrap(x, N):
    return (x + N / 2.0) % N - N / 2.0


class Demod:
    """Receiver. mode 'fw' is the firmware path (integrate into chip bins at fs, FFT 2^SF),
    mode 'ideal' resamples to exactly fs = BW with a windowed sinc first.

    The loss of the firmware path: the dechirped signal is a tone at s/N cycles per chip before the
    fold and (s/N - 1) after it; integrating over one chip attenuates it by sinc(f). Averaged over
    the symbol this costs up to 3.9 dB (at s = N/2), nothing at s = 0. The noise is not attenuated.
    CFO range: |CFO| < BW / 4 (the up/down chirp pair fixes it modulo BW / 2). A known larger
    offset goes in as cfo_prior_hz (mixed out before detection, the reported cfo_hz stays the true
    total). Without prior knowledge cfo_search_hz > 0 tries the hypotheses 0, +-BW/4, +-BW/2, ...
    up to that range one after the other (decode) until a frame decodes: slow, and every
    hypothesis is one more chance for a false header (see decode).
    """

    def __init__(self, p, fs, mode="fw", iq_inverted=None, alpha=0.1, beta=0.004,
                 detect_runs=4, det_margin=1.0, ideal_halfwidth=8.0, ideal_cutoff=0.5, cfo_prior_hz=0.0, cfo_search_hz=0.0):
        if mode not in ("fw", "ideal"):
            raise ValueError("mode must be fw or ideal")
        self.p, self.fs, self.mode = p, float(fs), mode
        self.N = p.N
        self.spc = self.fs / p.bw
        self.iq_inverted = p.iq_inverted if iq_inverted is None else iq_inverted
        self.alpha, self.beta, self.runs = alpha, beta, detect_runs
        self.det_margin = det_margin  # peak-to-mean threshold is ln(N) + margin
        self.tol = min(3.0, max(1.5, p.N / 32.0))  # bins a preamble peak may wander in noise
        self.hw, self.cut = ideal_halfwidth, ideal_cutoff
        self.cfo_prior_hz, self.cfo_search_hz = float(cfo_prior_hz), float(cfo_search_hz)
        if self.spc < 1.0:
            raise ValueError("fs below the bandwidth")

    # -- spectra ---------------------------------------------------------------------------------

    def _bins_fw(self, x, p0, up, cfo_hz):
        N, spc = self.N, self.spc
        lo = int(math.floor(p0 - 0.5 * spc)) - 1
        hi = int(math.ceil(p0 + (N - 0.5) * spc)) + 2
        idx = np.arange(lo, hi)
        xs = np.zeros(len(idx), dtype=np.complex128)
        ok = (idx >= 0) & (idx < len(x))
        xs[ok] = x[idx[ok]]
        t = (idx - p0) / spc
        ph = -0.5 * t + t * t / (2.0 * N)  # phase of upchirp 0
        ang = (-ph if up else ph) - cfo_hz * idx / self.fs
        d = xs * np.exp(1j * TAU * ang)
        # integral of the piecewise linear interpolation of d (sample n at coordinate n)
        dp = np.concatenate((d, [0.0, 0.0]))
        cum = np.concatenate(([0.0], np.cumsum(0.5 * (dp[:-1] + dp[1:]))))
        # Chip k is integrated over [k - 1/2, k + 1/2) around the chip instant t = k, not over
        # [k, k + 1): the dechirped tone is s/N cycles per chip before the fold and s/N - 1 after
        # it, and only a window centred on the integer chip instant keeps both parts in phase
        # (centred on k + 1/2 the second part flips sign and the peak vanishes near s = N/2).
        u = p0 + (np.arange(N + 1) - 0.5) * spc - lo
        i = np.floor(u).astype(np.int64)
        fr = u - i
        c = cum[i] + fr * dp[i] + 0.5 * fr * fr * (dp[i + 1] - dp[i])
        return np.diff(c) / spc

    def _bins_ideal(self, x, p0, up, cfo_hz):
        N, spc, hw, fc = self.N, self.spc, self.hw, self.cut
        k = np.arange(N)
        uk = p0 + k * spc  # chip instants t = k (integer, see _bins_fw)
        nt = int(math.ceil(2 * hw * spc)) + 2
        base = np.floor(uk - hw * spc).astype(np.int64)
        idx = base[:, None] + np.arange(nt)[None, :]
        tt = (idx - uk[:, None]) / spc  # chips
        w = np.where(np.abs(tt) < hw, np.i0(8.0 * np.sqrt(np.clip(1 - (tt / hw) ** 2, 0, 1))) /
                     np.i0(8.0), 0.0)
        h = 2 * fc * np.sinc(2 * fc * tt) * w / spc
        ok = (idx >= 0) & (idx < len(x))
        xv = np.where(ok, x[np.clip(idx, 0, len(x) - 1)], 0.0)
        y = np.sum(xv * h, axis=1)
        t = k.astype(np.float64)
        ph = -0.5 * t + t * t / (2.0 * N)
        ang = (-ph if up else ph) - cfo_hz * uk / self.fs
        return y * np.exp(1j * TAU * ang)

    def spectrum(self, x, p0, up=True, cfo_hz=0.0):
        f = self._bins_fw if self.mode == "fw" else self._bins_ideal
        return np.fft.fft(f(x, p0, up, cfo_hz))

    @staticmethod
    def peak(X):
        """(bin as float in [0, N), peak power, noise power per bin estimate)."""
        N = len(X)
        P = X.real ** 2 + X.imag ** 2
        k = int(np.argmax(P))
        km, kp = X[(k - 1) % N], X[(k + 1) % N]
        den = 2 * X[k] - km - kp
        delta = 0.0
        if abs(den) > 0:
            delta = float(np.real((km - kp) / den))
            delta = max(-0.5, min(0.5, delta))
        mask = np.ones(N, dtype=bool)
        for o in (-2, -1, 0, 1, 2):
            mask[(k + o) % N] = False
        noise = float(P[mask].mean()) if mask.any() else float(P.mean())
        return (k + delta) % N, float(P[k]), noise

    @staticmethod
    def timing_err(X):
        """Window timing error in chips from the peak bin and its two neighbours.

        A timing error eps moves the dechirped upchirp peak by cos(2 pi s / N) eps only: the part
        of the window after the fold gets a phase step of 2 pi eps against the part before it, so
        the gain of the frequency estimate runs from +1 (s = 0) through 0 (s = N/4) to -1 (s = N/2)
        and averages to zero over random symbols; a tracker fed with it does not hold lock. The
        neighbour sum has the complementary response Im((X[k-1] + X[k+1]) / X[k]) = -2 sin(2 pi s /
        N) eps. Both are linear in eps, so their inverse variance weighted combination is unbiased
        for every s (gain 1.00 to 1.14 at |eps| up to 0.4 chip, any s)."""
        N = len(X)
        k = int(np.argmax(X.real ** 2 + X.imag ** 2))
        km, kp, x0 = X[(k - 1) % N], X[(k + 1) % N], X[k]
        if abs(x0) == 0:
            return 0.0
        u = float(np.real((km - kp) / (2 * x0)))
        v = float(np.imag((km + kp) / x0))
        phi = TAU * k / N
        return (math.cos(phi) * u - math.sin(phi) * v) / (1.0 + math.sin(phi) ** 2)

    def _snr_lin(self, pk, noise):
        if noise <= 0:
            return float("inf")
        return max((pk / noise - 1.0) / self.N, 1e-9)

    # -- detection and synchronisation ----------------------------------------------------------

    def _detect(self, x, pos):
        """Find a run of `runs` windows (hop one symbol) with the same upchirp peak bin. Returns
        (start of the first window in samples, mean bin, run) or (None, next position, None)."""
        N, spc = self.N, self.spc
        ns = N * spc
        thr = math.log(N) + self.det_margin
        p0 = float(pos)
        run = []
        while p0 + ns + 2 < len(x):
            b, pk, noise = self.peak(self.spectrum(x, p0, True))
            good = noise > 0 and pk / noise >= thr
            if good and run and abs(_wrap(b - run[-1][1], N)) <= self.tol:
                run.append((p0, b))
            elif good:
                run = [(p0, b)]
            else:
                run = []
            if len(run) >= self.runs:
                rel = [_wrap(r[1] - run[0][1], N) for r in run]
                return run[0][0], (run[0][1] + float(np.mean(rel))) % N, run
            p0 += ns
        return None, p0, None

    def _signed_bin(self, x, start, up, cfo_hz):
        b, pk, noise = self.peak(self.spectrum(x, start, up, cfo_hz))
        return _wrap(b, self.N), pk, noise

    def _is_down(self, pd, nd, pu, nu):
        """Downchirp dechirp has a clearly sharper peak than the upchirp dechirp."""
        rd = pd / max(nd, 1e-30)
        return rd > pu / max(nu, 1e-30) + 2.0 and rd > math.log(self.N) + self.det_margin

    def find_frame(self, x, pos=0.0):
        """Look for one frame from sample `pos`. Returns (Result or None, next position)."""
        N, spc, p = self.N, self.spc, self.p
        ns = N * spc
        Pu, ubin, run = self._detect(x, pos)
        if Pu is None:
            return None, ubin
        resume = run[-1][0] + ns
        # SFD: walk on while the windows still show the preamble peak; the windows after the last
        # of those (sync symbols, straddling windows, the SFD, then payload) are candidates and the
        # one with the sharpest downchirp peak wins. Of it and the next window the stronger one is
        # taken (a window that straddles the sync symbols is weak).
        w = resume
        found = None
        limit = len(x) - ns - 2
        tail = []
        thr = math.log(N) + self.det_margin
        for _ in range(70000):
            if w >= limit:
                break
            bu, pu, nu = self.peak(self.spectrum(x, w, True))
            consistent = abs(_wrap(bu - ubin, N)) <= self.tol and pu / max(nu, 1e-30) > thr
            if consistent and not any(self._is_down(*t[1:5]) for t in tail):
                tail = []  # still the preamble (or noise made a window look like it)
            else:
                bd, pd, nd = self.peak(self.spectrum(x, w, False))
                tail.append((pd / max(nd, 1e-30) - pu / max(nu, 1e-30), pd, nd, pu, nu, w, bd))
                first = next((i for i, t in enumerate(tail) if self._is_down(*t[1:5])), None)
                if len(tail) >= 7 or (first is not None and len(tail) - first >= 3):
                    break
            w += ns
        if tail:
            best = max(tail)
            if self._is_down(best[1], best[2], best[3], best[4]):
                cand = [(best[1], best[5], best[6])]
                if best[5] + ns < limit:
                    b2, pd2, nd2 = self.peak(self.spectrum(x, best[5] + ns, False))
                    cand.append((pd2, best[5] + ns, b2))
                found = max(cand)
        if found is None:
            return None, w if tail else resume
        _, Pd, dbin = found
        # integer plus fraction CFO and STO from the up and down peaks (chips)
        xx = (ubin + dbin - (Pu - Pd) / spc) / 2.0
        c = (xx + N / 4.0) % (N / 2.0) - N / 4.0
        tau = (ubin - c) % N
        T0 = Pu - tau * spc
        q = T0 + math.floor((Pd - T0) / ns) * ns
        cfo_hz = c * p.bw / N
        # the detected window may start a little before or after the SFD: the first aligned cell
        # among q - N, q, q + N that is a downchirp (and follows the preamble) is its start
        S = q + ns
        for m in (-1, 0, 1):
            cell = q + m * ns
            if cell <= Pu:
                continue
            pq, nq = self.peak(self.spectrum(x, cell, False, cfo_hz))[1:]
            pqu, nqu = self.peak(self.spectrum(x, cell, True, cfo_hz))[1:]
            if self._is_down(pq, nq, pqu, nqu):
                S = cell
                break
        # refine with aligned cells: preamble cells before the two sync symbols, two SFD cells
        rho0 = 0.0
        for it in range(2):
            eu, ed = [], []
            for j in range(3, 11 if it else 8):
                st = S - j * ns
                if st < Pu - 1e-6:
                    break
                eu.append(self._signed_bin(x, st, True, cfo_hz)[0])
            for j in range(2):
                st = S + j * ns
                if st + ns + 2 < len(x):
                    ed.append(self._signed_bin(x, st, False, cfo_hz)[0])
            if not eu or not ed:
                break
            if it == 1 and len(eu) >= 5:
                # residual of the aligned preamble cells over their index: the sample clock drift
                # in chips per symbol (cell j lies j symbols before the SFD)
                # shrunk towards 0 with a prior of 40 ppm, so that noise does not make a ramp
                jj = np.arange(3, 3 + len(eu))
                slope, icpt = np.polyfit(jj, eu, 1)
                resid = float(np.std(np.asarray(eu) - (slope * jj + icpt), ddof=2))
                meas = max(resid, 0.02) / math.sqrt(float(np.sum((jj - jj.mean()) ** 2)))
                prior = 40e-6 * N
                rho0 = float(slope) * prior ** 2 / (prior ** 2 + meas ** 2)
            e_u, e_d = float(np.mean(eu[:5])), float(np.mean(ed))
            c += (e_u + e_d) / 2.0
            cfo_hz = c * p.bw / N
            S -= (e_u - e_d) / 2.0 * spc
        res = Result(cfo_hz=cfo_hz, sto=_wrap(tau, N), start=S)
        sh = p.quirks.sync_nibble_shift
        exp_hi = ((p.sync_word >> 4) << sh) % N
        exp_lo = ((p.sync_word & 15) << sh) % N
        b1 = self._signed_bin(x, S - 2 * ns, True, cfo_hz)[0] % N
        b2 = self._signed_bin(x, S - ns, True, cfo_hz)[0] % N
        res.sync_word = ((int(round(b1 / (1 << sh))) & 15) << 4) | (int(round(b2 / (1 << sh))) & 15)
        res.sync_ok = abs(_wrap(b1 - exp_hi, N)) <= 2.0 and abs(_wrap(b2 - exp_lo, N)) <= 2.0
        self._decode_payload(x, S + (2.25 + p.sfd_gap) * ns, cfo_hz, res, ns, rho0)
        if self.iq_inverted:
            res.cfo_hz = -res.cfo_hz
        return res, (res.end if res.end > 0 else resume)

    def _decode_payload(self, x, Ps, cfo_hz, res, ns, rho0=0.0):
        N, spc, p = self.N, self.spc, self.p
        e, rho = 0.0, rho0
        syms, snrs = [], []
        total = 8
        k = 0
        pp = p
        off = p.quirks.symbol_offset
        while k < total:
            st = Ps + (k * N + e) * spc
            if st + ns + 2 > len(x):
                res.symbols = syms
                return
            X = self.spectrum(x, st, True, cfo_hz)
            b, pk, noise = self.peak(X)
            if (k < 8 and pp.sf_first == pp.sf - 2) or (k >= 8 and pp.ldro_on):
                grid = (4 * round((b - off) / 4.0) + off) % N
            else:
                grid = round(b) % N
            syms.append(int(grid))
            r = _wrap(b - grid, N) if self.mode == "fw" else self.timing_err(X)
            snrs.append(self._snr_lin(pk, noise))
            rc = max(-0.4, min(0.4, r))
            e -= self.alpha * rc
            rho -= self.beta * rc
            e += rho
            k += 1
            if k == 8:
                hdr = decode_header(syms, p)
                res.header = hdr
                if p.explicit:
                    if hdr is None or not hdr.valid:
                        res.symbols = syms
                        res.end = Ps + 8 * ns
                        return
                    pp = p.replace(cr=hdr.cr, crc=hdr.crc, implicit_len=hdr.length)
                res.header_ok = True
                total = payload_symbol_count(pp.implicit_len, pp)
        res.symbols = syms
        res.end = Ps + (total * N + e) * spc  # e is in chips
        res.sfo_ppm = rho / N * 1e6
        res.snr_est_db = 10 * math.log10(float(np.median(snrs)))
        try:
            hdr, pay, crc_ok, errs = decode_symbols(syms, p)
        except ValueError:
            return
        res.header = hdr if hdr is not None else res.header
        res.payload, res.crc_ok, res.nibble_errors = pay, crc_ok, errs
        res.ok = res.header_ok and crc_ok is not False

    def _hypotheses(self):
        """Carrier offsets to try, in the order of their distance from the prior."""
        if self.cfo_search_hz <= 0:
            return [self.cfo_prior_hz]
        step = self.p.bw / 4.0
        n = int(math.ceil(self.cfo_search_hz / step))
        ks = sorted(range(-n, n + 1), key=lambda k: (abs(k), -k))
        return [self.cfo_prior_hz + k * step for k in ks]

    def decode(self, x, start=0.0):
        """All frames in x (complex array at fs), the carrier offset taken out first (cfo_prior_hz,
        or with cfo_search_hz each hypothesis in turn until one yields a frame with a good header
        and a good CRC (Result.ok); then the frames of that hypothesis are returned, else those of
        the first. A header alone is not enough: a hypothesis off by a few BW/4 can still pass
        the header checksum and then fail the payload). If the receiver
        is configured for IQ inversion the input is conjugated (and the reported CFO sign flipped
        back).

        False alarm risk of the search: a hypothesis that is off by more than BW / 4 sees the
        offset modulo BW / 2 and mostly fails on the header checksum (5 bits) or the CRC (16 bits),
        but every extra hypothesis, and every extra IQ sense, is one more draw of the noise
        detector (a run of consistent preamble peaks) and of those checks. With a CRC the stop
        criterion is header and CRC (about 2^-21 per detected false frame); a packet without CRC
        has only the 5 bit header checksum and the search then multiplies that risk by the number
        of hypotheses (7 at BW 203 kHz, 3 at BW 812 kHz and above). Measured on 40 noise
        captures of 125 ms each: 0 false headers with and without the search.
        """
        x0 = np.asarray(x, dtype=np.complex128)
        first = None
        for prior in self._hypotheses():
            out = self._decode_at(x0, start, prior)
            if first is None:
                first = out
            if any(r.ok for r in out):
                return out
        return first

    def _decode_at(self, x, start, prior):
        if prior:
            x = x * np.exp(-1j * TAU * prior * np.arange(len(x)) / self.fs)
        if self.iq_inverted:
            x = np.conj(x)
        out = []
        pos = float(start)
        while pos + self.N * self.spc < len(x):
            res, nxt = self.find_frame(x, pos)
            if res is not None:
                res.cfo_hz += prior
                out.append(res)
            if nxt <= pos:
                break
            pos = nxt
        return out


def decode_auto_iq(x, p, fs, mode="fw", **kw):
    """Try the configured then the opposite IQ sense, return (frames, iq_inverted used). kw goes to
    Demod (cfo_prior_hz, cfo_search_hz)."""
    for inv in (p.iq_inverted, not p.iq_inverted):
        fr = Demod(p, fs, mode, iq_inverted=inv, **kw).decode(x)
        if any(f.header_ok for f in fr):
            return fr, inv
    return [], p.iq_inverted


# ----------------------------------------------------------------------------------------------
# Theory
# ----------------------------------------------------------------------------------------------


def theory_ser(sf, snr_db):
    """Symbol error rate of noncoherent detection of M = 2^SF orthogonal symbols at the given SNR
    in the bandwidth (Es/N0 = 2^SF * SNR), AWGN, perfect sync, no loss."""
    M = 1 << sf
    g = M * 10.0 ** (snr_db / 10.0)
    a = math.sqrt(2.0 * g)
    r = np.linspace(0.0, a + 12.0, 40001)
    pdf = r * _i0e(a * r) * np.exp(-0.5 * (r - a) ** 2)
    cdf = 1.0 - np.exp(-0.5 * r * r)
    pc = np.trapezoid(pdf * cdf ** (M - 1), r)
    return float(max(0.0, 1.0 - pc))


def _i0e(x):
    """Exponentially scaled modified Bessel function I0(x) exp(-x), x >= 0, no scipy."""
    x = np.asarray(x, dtype=np.float64)
    out = np.empty_like(x)
    small = x < 20.0
    out[small] = np.i0(x[small]) * np.exp(-x[small])
    xl = x[~small]
    # asymptotic series, good to 1e-9 for x >= 20
    out[~small] = (1.0 / np.sqrt(TAU * xl)) * (1 + 1 / (8 * xl) + 9 / (128 * xl ** 2)
                                                + 225 / (3072 * xl ** 3))
    return out


# ----------------------------------------------------------------------------------------------
# I/Q files
# ----------------------------------------------------------------------------------------------

FORMATS = {"cs16": "cs16", "cs8": "cs8", "cf32": "cf32", "cfile": "cf32", "complex64": "cf32",
           "c64": "cf32", "fc32": "cf32"}


def read_iq(path, fmt=None, *, fs=None, offset_hz=0.0, dc_removal=False, swap_iq=False,
            conj=False, start=0, count=-1):
    """Read an I/Q file as complex64 scaled to about +-1.

    fmt          cs16 (int16 interleaved little endian), cs8 (int8), cf32 / complex64; default from
                 the file extension
    offset_hz    the wanted signal sits this far above the file's center frequency; it is mixed
                 down (needs fs)
    dc_removal   subtract the mean of every block of 65536 samples
    swap_iq      exchange I and Q (equals j * conj(x))
    conj         conjugate (mirror the spectrum)
    start, count in samples
    """
    if fmt is None:
        ext = str(path).rsplit(".", 1)[-1].lower()
        fmt = FORMATS.get(ext)
        if fmt is None:
            raise ValueError("cannot tell the format from the extension, pass fmt")
    fmt = FORMATS.get(fmt, fmt)
    if fmt == "cs16":
        raw = np.fromfile(path, dtype="<i2", count=-1 if count < 0 else 2 * count,
                          offset=4 * start)
        raw = raw[: len(raw) // 2 * 2].astype(np.float32) / 32768.0
        x = raw[0::2] + 1j * raw[1::2]
    elif fmt == "cs8":
        raw = np.fromfile(path, dtype="i1", count=-1 if count < 0 else 2 * count, offset=2 * start)
        raw = raw[: len(raw) // 2 * 2].astype(np.float32) / 128.0
        x = raw[0::2] + 1j * raw[1::2]
    elif fmt == "cf32":
        x = np.fromfile(path, dtype="<c8", count=count, offset=8 * start)
    else:
        raise ValueError("unknown format " + fmt)
    x = x.astype(np.complex64)
    if dc_removal:
        blk = 1 << 16
        for i in range(0, len(x), blk):
            x[i: i + blk] -= x[i: i + blk].mean()
    if swap_iq:
        x = (x.imag + 1j * x.real).astype(np.complex64)
    if conj:
        x = np.conj(x)
    if offset_hz:
        if not fs:
            raise ValueError("offset_hz needs fs")
        n = np.arange(len(x), dtype=np.float64) + start
        x = (x * np.exp(-1j * TAU * offset_hz * n / fs)).astype(np.complex64)
    return x


def write_cs16(path, x, headroom=0.95):
    """Write complex samples as interleaved little endian int16, scaled so the largest I or Q
    value is `headroom` of full scale. Returns the factor the samples were multiplied by."""
    m = float(max(np.max(np.abs(x.real)), np.max(np.abs(x.imag)), 1e-30))
    scale = headroom * 32767.0 / m
    out = np.empty(2 * len(x), dtype="<i2")
    out[0::2] = np.round(x.real * scale)
    out[1::2] = np.round(x.imag * scale)
    out.tofile(path)
    return scale


# ----------------------------------------------------------------------------------------------
# Sweep
# ----------------------------------------------------------------------------------------------


def symbol_errors(tx, rx, p):
    """Number of differing symbols; reduced rate symbols compare on the 4 chip grid."""
    n = 0
    N = p.N
    for i, (a, b) in enumerate(zip(tx, rx)):
        if (i < 8 and p.sf_first == p.sf - 2) or (i >= 8 and p.ldro_on):
            a = ((a - 1 + 2) >> 2) % (N >> 2)
            b = ((b - 1 + 2) >> 2) % (N >> 2)
        n += a != b
    return n + abs(len(tx) - len(rx))


def sweep(p, fs, snrs, trials=20, length=16, mode="fw", cfo_hz=0.0, sfo_ppm=0.0, seed=1):
    """PER and symbol error rate versus SNR. Random payload, random fractional timing, random sign
    of the CFO. Returns rows (snr, per, ser, theory_ser, found): ser is over the frames whose
    header decoded, found the fraction of those frames."""
    rng = np.random.default_rng(seed)
    rows = []
    for snr in snrs:
        bad = found = 0
        serr = stot = 0
        for _ in range(trials):
            pay = bytes(rng.integers(0, 256, length, dtype=np.uint8))
            syms = encode_symbols(pay, p)
            cfo = cfo_hz * rng.choice([-1.0, 1.0]) if cfo_hz else 0.0
            x = modulate(syms, p, fs, cfo_hz=cfo, sfo_ppm=sfo_ppm, timing=rng.uniform(0, 3.0),
                         snr_db=snr, rng=rng)
            fr = [f for f in Demod(p, fs, mode).decode(x) if f.header_ok]
            if not fr or fr[0].payload != pay or fr[0].crc_ok is False:
                bad += 1
            if fr:
                found += 1
                serr += symbol_errors(syms, fr[0].symbols, p)
                stot += len(syms)
        rows.append((float(snr), bad / trials, serr / stot if stot else float("nan"),
                     theory_ser(p.sf, snr), found / trials))
    return rows


# ----------------------------------------------------------------------------------------------
# CLI
# ----------------------------------------------------------------------------------------------


def _add_phy_args(ap):
    ap.add_argument("--sf", type=int, default=7)
    ap.add_argument("--bw", type=float, default=812500.0,
                    help="Hz (203125, 406250, 812500, 1625000)")
    ap.add_argument("--cr", type=int, default=1, help="1..4 for 4/5..4/8")
    ap.add_argument("--implicit", type=int, default=None, metavar="LEN",
                    help="implicit header with this payload length")
    ap.add_argument("--no-crc", action="store_true")
    ap.add_argument("--sync", type=lambda s: int(s, 0), default=0x12)
    ap.add_argument("--preamble", type=int, default=12)
    ap.add_argument("--ldro", choices=["auto", "on", "off"], default="auto")
    ap.add_argument("--iq-inverted", action="store_true")


def _params(a):
    return Params(sf=a.sf, bw=a.bw, cr=a.cr, explicit=a.implicit is None, crc=not a.no_crc,
                  sync_word=a.sync, preamble=a.preamble,
                  ldro={"auto": None, "on": True, "off": False}[a.ldro],
                  iq_inverted=a.iq_inverted, implicit_len=a.implicit or 0)


def _cmd_gen(a):
    p = _params(a)
    rng = np.random.default_rng(a.seed)
    if a.hex is not None:
        pay = bytes.fromhex(a.hex)
    elif a.text is not None:
        pay = a.text.encode()
    else:
        pay = bytes(rng.integers(0, 256, a.random, dtype=np.uint8))
    if not p.explicit:
        p = p.replace(implicit_len=len(pay))
    sym_n = int(round(p.N * a.fs / p.bw))
    parts = [np.zeros(int(a.lead * sym_n), dtype=np.complex128)]
    for _ in range(a.repeat):
        parts.append(transmit(pay, p, a.fs, cfo_hz=a.cfo, sfo_ppm=a.ppm, timing=a.sto,
                              rng=rng, lead=0.0, tail=0.0))
        parts.append(np.zeros(int(a.gap * sym_n), dtype=np.complex128))
    x = np.concatenate(parts)
    if a.snr is not None:  # noise over everything, signal power 1
        sigma = math.sqrt(10.0 ** (-a.snr / 10.0) * a.fs / p.bw / 2.0)
        x = x + sigma * (rng.standard_normal(len(x)) + 1j * rng.standard_normal(len(x)))
    write_cs16(a.out, x)
    print("wrote %s: %d samples at %g Hz, %d frame(s), payload %d bytes %s"
          % (a.out, len(x), a.fs, a.repeat, len(pay), pay.hex()))
    return 0


def _cmd_dec(a):
    p = _params(a)
    x = read_iq(a.file, a.fmt, fs=a.fs, offset_hz=a.offset, dc_removal=a.dc, swap_iq=a.swap_iq,
                conj=a.conj, start=a.skip, count=a.count)
    mode = "ideal" if a.ideal else "fw"
    if a.iq_auto:
        frames, _ = decode_auto_iq(x, p, a.fs, mode)
    else:
        frames = Demod(p, a.fs, mode).decode(x)
    if not frames:
        print("no frames")
        return 1
    for i, f in enumerate(frames):
        h = f.header
        print("frame %d t=%.6fs hdr=%s len=%s cr=%s crc=%s snr=%.1fdB cfo=%+.0fHz sto=%+.2f "
              "sfo=%+.1fppm sync=%s%s data=%s"
              % (i, (a.skip + f.start) / a.fs, "ok" if f.header_ok else "BAD",
                 h.length if h else "-", h.cr if h else "-",
                 {True: "ok", False: "FAIL", None: "none"}[f.crc_ok], f.snr_est_db, f.cfo_hz,
                 f.sto, f.sfo_ppm, "0x%02x" % f.sync_word if f.sync_word is not None else "-",
                 "" if f.sync_ok else "(mismatch)", f.payload.hex()))
    return 0


def _cmd_sweep(a):
    p = _params(a)
    snrs = np.arange(a.snr_from, a.snr_to + 1e-9, a.step)
    print("# sf=%d bw=%g cr=%d fs=%g mode=%s trials=%d len=%d (datasheet limit %.1f dB)"
          % (p.sf, p.bw, p.cr, a.fs, "ideal" if a.ideal else "fw", a.trials, a.length,
             SNR_LIMIT_DB[p.sf]))
    print("# snr_db   PER     SER   theory_SER  header_found")
    for snr, per, ser, th, fnd in sweep(p, a.fs, snrs, a.trials, a.length,
                                      "ideal" if a.ideal else "fw", a.cfo, a.ppm, a.seed):
        print("%7.2f  %5.3f  %6.4f  %8.5f  %5.2f" % (snr, per, ser, th, fnd))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    g = sub.add_parser("gen", help="write a frame as .cs16")
    _add_phy_args(g)
    g.add_argument("out")
    g.add_argument("--fs", type=float, default=4e6)
    src = g.add_mutually_exclusive_group()
    src.add_argument("--hex")
    src.add_argument("--text")
    src.add_argument("--random", type=int, default=16, metavar="N")
    g.add_argument("--snr", type=float, default=None, help="dB in the bandwidth")
    g.add_argument("--cfo", type=float, default=0.0, help="Hz")
    g.add_argument("--ppm", type=float, default=0.0, help="sample clock offset")
    g.add_argument("--sto", type=float, default=0.0, help="extra delay in samples")
    g.add_argument("--repeat", type=int, default=1)
    g.add_argument("--gap", type=float, default=3.0, help="symbols between frames")
    g.add_argument("--lead", type=float, default=2.5, help="symbols of silence first")
    g.add_argument("--seed", type=int, default=1)
    g.set_defaults(fn=_cmd_gen)

    d = sub.add_parser("dec", help="decode a file, one line per frame")
    _add_phy_args(d)
    d.add_argument("file")
    d.add_argument("--fs", type=float, required=True)
    d.add_argument("--fmt", choices=sorted(FORMATS))
    d.add_argument("--offset", type=float, default=0.0, help="signal center above file center, Hz")
    d.add_argument("--dc", action="store_true", help="remove DC per block")
    d.add_argument("--swap-iq", action="store_true")
    d.add_argument("--conj", action="store_true")
    d.add_argument("--iq-auto", action="store_true", help="try both IQ senses")
    d.add_argument("--ideal", action="store_true", help="resample to fs = BW first")
    d.add_argument("--skip", type=int, default=0, help="samples to skip")
    d.add_argument("--count", type=int, default=-1, help="samples to read")
    d.set_defaults(fn=_cmd_dec)

    s = sub.add_parser("sweep", help="PER and SER versus SNR")
    _add_phy_args(s)
    s.add_argument("--fs", type=float, default=4e6)
    s.add_argument("--snr-from", type=float, default=-20.0)
    s.add_argument("--snr-to", type=float, default=0.0)
    s.add_argument("--step", type=float, default=1.0)
    s.add_argument("--trials", type=int, default=20)
    s.add_argument("--length", type=int, default=16)
    s.add_argument("--cfo", type=float, default=0.0)
    s.add_argument("--ppm", type=float, default=0.0)
    s.add_argument("--ideal", action="store_true")
    s.add_argument("--seed", type=int, default=1)
    s.set_defaults(fn=_cmd_sweep)

    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
