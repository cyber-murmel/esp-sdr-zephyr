#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive the lora app over its CDC-ACM shell: configure the SX1280, record it, fetch, decode.

  lora_cap.py show
  lora_cap.py level [--tune MHZ] [--gain G]
  lora_cap.py tx  --sx MHZ BW SF CR (--hex HEX | --count N --len L --gap MS)
  lora_cap.py cap --ms N [--sx MHZ BW SF CR --hex HEX] [--out BASE] [--decode]
  lora_cap.py decode BASE.json [--cfo HZ | --cfo-ppm PPM] [--cfo-search HZ]
  lora_cap.py run "slora show" ...        (lines that cannot transmit)

The port is the board's CDC-ACM shell (the USB OTG port; the S3 does not reset when it opens;
the tool never touches DTR or RTS beyond what opening does). Commands go out one short line at a
time and every line's echo is checked. Whatever transmits first reads the configuration back
(`slora show`) and aborts on any difference, or on an output power above --max-power.
A capture writes BASE.cs16 (int16 I/Q, the lora_ref.py input) and BASE.json (what was set, what
the board reported, the frame's header); --decode runs lora_ref.py (same directory) on it.

Decoding: the SX1280 setting iq=0 ("standard") sends falling chirps in the S3's baseband, which
lora_ref.py calls iq_inverted=True; iq=1 ("inverted") sends rising ones. The tool passes
iq_inverted = not iq and still tries the other sense if the first finds nothing. The S3 sees the
SX1280 about 52.7 ppm low (-130 kHz at 2475 MHz), beyond the modem's +-BW/4 at BW 203 and 406 kHz:
--cfo HZ (or --cfo-ppm PPM, default 0: nothing assumed) takes it out before detection, and
--cfo-search HZ tries offsets spaced BW/4 out to +-HZ until a frame decodes with a good CRC (slow).

Exit status: 0 good, 1 failed or aborted, 2 done but the capture has gaps, or the level clips.
"""

import argparse
import dataclasses
import datetime
import glob
import importlib.util
import json
import os
import re
import struct
import sys
import time
import zlib

MAGIC = b"LCAP"
VERSION = 1
HDR = struct.Struct("<4sHHIIIIhBBIIII")
HDR_LEN = HDR.size  # 44, the C side's DUMP_HDR_LEN
FMTS = {0: "s16", 1: "s8"}
NO_GAP = 0xFFFFFFFF
# The ring's box4 output full scale (esp_sdr_ring.h), what the app's samples are counted in.
FULL_SCALE = 8192
BW_HZ = {203: 203125.0, 406: 406250.0, 812: 812500.0, 1625: 1625000.0}
LINE_MAX = 200  # the app's shell takes 255; one short line
PROMPT = r"uart:~\$ $"
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
KV = re.compile(r"(\w+)=(\S+)")
# What puts something on air: our commands, and Zephyr's own `lora` shell (with its own power).
TRANSMITS = re.compile(r"^\s*(slora\s+sx\s+(send|sendn)\b|slora\s+cap\b.*\bsend\b|lora\s)")


class ToolError(Exception):
    """Something that stops the run: a bad frame, a timeout, a configuration mismatch."""


# ----------------------------------------------------------------------------------------------
# The dump frame
# ----------------------------------------------------------------------------------------------


@dataclasses.dataclass
class Frame:
    samples: int
    rate_hz: int
    freq_khz: int
    gain: int
    fmt: str
    flags: int
    gaps: int
    first_gap: object  # sample index of the first gap, None without one
    data: bytes
    offset: int = 0  # where the frame starts in what was read


def hdr_crc(head):
    return zlib.crc32(head[:HDR_LEN - 4]) & 0xFFFFFFFF


def parse_frame(buf):
    """The first valid frame in buf: a Frame, or None while it is incomplete.

    Text before it is skipped, and so is a magic whose header does not check out. A header that
    does, with a wrong version or a data CRC that does not match, raises ToolError.
    """
    pos = buf.find(MAGIC)
    while pos >= 0:
        if len(buf) - pos < HDR_LEN:
            return None
        head = buf[pos:pos + HDR_LEN]
        (_, ver, hlen, nbytes, samples, rate, freq, gain, fmt, flags, gaps, first_gap, crc,
         hcrc) = HDR.unpack(head)
        if hcrc == hdr_crc(head) and hlen == HDR_LEN:
            if ver != VERSION:
                raise ToolError("dump frame version %d, this tool reads %d" % (ver, VERSION))
            end = pos + HDR_LEN + nbytes
            if len(buf) < end:
                return None
            data = bytes(buf[pos + HDR_LEN:end])
            if zlib.crc32(data) & 0xFFFFFFFF != crc:
                raise ToolError("dump data CRC mismatch (%d bytes)" % nbytes)
            if fmt not in FMTS:
                raise ToolError("dump format %d unknown" % fmt)
            size = 4 if FMTS[fmt] == "s16" else 2
            if nbytes != samples * size:
                raise ToolError("dump says %d bytes for %d %s samples" % (nbytes, samples,
                                                                          FMTS[fmt]))
            return Frame(samples, rate, freq, gain, FMTS[fmt], flags, gaps,
                         None if first_gap == NO_GAP else first_gap, data, pos)
        pos = buf.find(MAGIC, pos + 1)
    return None


def to_cs16(frame):
    """The frame's samples as little endian int16 I, Q bytes (s8 scaled by 64, as the app does)."""
    if frame.fmt == "s16":
        return frame.data
    out = bytearray()
    for b in struct.unpack("<%db" % len(frame.data), frame.data):
        out += struct.pack("<h", b * 64)
    return bytes(out)


# ----------------------------------------------------------------------------------------------
# The shell
# ----------------------------------------------------------------------------------------------


def squash(s):
    return re.sub(r"\s+", "", s)


def parse_kv(lines, prefix):
    """key=value pairs of the lines that start with prefix (numbers as int), merged."""
    out = {}
    for line in lines:
        if line.startswith(prefix):
            for k, v in KV.findall(line):
                if re.fullmatch(r"0x[0-9a-fA-F]+", v):
                    out[k] = int(v, 16)
                elif re.fullmatch(r"-?\d+", v):
                    out[k] = int(v)
                else:
                    out[k] = v
    return out


class Shell:
    """The shell over a pyserial-like port (read, write, reset_input_buffer)."""

    def __init__(self, ser, prompt=PROMPT, log=None):
        self.ser = ser
        self.prompt = re.compile(prompt)
        self.log = log or (lambda s: None)
        self.verified = False

    def _read_to_prompt(self, timeout, need=None, pre=b""):
        """Read until the text ends in the prompt, and holds the echo (squashed) in need."""
        buf = pre
        end = time.monotonic() + timeout
        while True:
            text = ANSI.sub("", buf.decode(errors="replace")).replace("\r", "")
            if self.prompt.search(text) and (need is None or need in squash(text)):
                return buf
            if time.monotonic() >= end:
                break
            buf += self.ser.read(4096)
        raise ToolError("no prompt (after the echo of %r) within %g s; got %r" %
                        (need, timeout, buf[-200:]))

    def sync(self, timeout=5.0):
        """An empty line, to find the prompt and drop what came before."""
        self.ser.write(b"\r")
        self._read_to_prompt(timeout)

    def command(self, line, timeout=10.0, check_echo=True):
        """Send one line and return the output lines (the echo and the prompt left out)."""
        if len(line) > LINE_MAX or not line.isascii() or "\r" in line or "\n" in line:
            raise ToolError("not one short ASCII line: %r" % line[:60])
        if TRANSMITS.match(line) and not self.verified:
            raise ToolError("refusing to send before the configuration was read back: " + line)
        self.ser.reset_input_buffer()
        data = line.encode()
        for i in range(0, len(data), 32):
            self.ser.write(data[i:i + 32])
            time.sleep(0.002)
        self.ser.write(b"\r")
        raw = self._read_to_prompt(timeout, squash(line) if check_echo else None)
        text = ANSI.sub("", raw.decode(errors="replace")).replace("\r", "")
        lines = text.split("\n")
        want, acc, k = squash(line), "", 0
        while k < len(lines) and len(acc) < len(want):
            acc += squash(lines[k])
            k += 1
        if check_echo and not acc.endswith(want):
            raise ToolError("echo mismatch: sent %r, got %r" % (line, "".join(lines[:k])[:120]))
        out = [ln.strip() for ln in lines[k:]]
        if out and self.prompt.search(out[-1] + " "):
            out.pop()
        out = [ln for ln in out if ln]
        self.log("> %s" % line)
        for ln in out:
            self.log("  %s" % ln)
        return out

    def fetch_dump(self, timeout=90.0):
        """Run `slora dump` and return its Frame."""
        line = "slora dump"
        self.ser.reset_input_buffer()
        self.ser.write(line.encode() + b"\r")
        buf = bytearray()
        end = time.monotonic() + timeout
        frame = None
        while time.monotonic() < end and frame is None:
            buf += self.ser.read(65536)
            frame = parse_frame(buf)
        if frame is None:
            raise ToolError("no complete dump frame within %g s (%d bytes)" % (timeout, len(buf)))
        head = ANSI.sub("", bytes(buf[:frame.offset]).decode(errors="replace"))
        if squash(line) not in squash(head):
            raise ToolError("echo mismatch for %r: %r" % (line, head[:120]))
        # The line after the data, then the prompt (some of it may be read already).
        self._read_to_prompt(10.0, pre=bytes(buf[frame.offset + HDR_LEN + len(frame.data):]))
        return frame


def open_shell(port, prompt=PROMPT, log=None):
    import serial  # pyserial, only here so the framing code needs none

    ser = serial.Serial(port, 115200, timeout=0.1, rtscts=False, dsrdtr=False)
    sh = Shell(ser, prompt, log)
    sh.sync()
    return sh


def find_port(port=None):
    if port:
        return port
    ports = glob.glob("/dev/serial/by-id/*ESP-SDR_LoRa*")
    if len(ports) != 1:
        raise ToolError("%d ports match /dev/serial/by-id/*ESP-SDR_LoRa*: pass --port"
                        % len(ports))
    return ports[0]


# ----------------------------------------------------------------------------------------------
# Configuration with read-back
# ----------------------------------------------------------------------------------------------


def khz(mhz):
    return int(round(float(mhz) * 1000))


def mhz_arg(v):
    return ("%.3f" % float(v)).rstrip("0").rstrip(".")


def sx_lines(a):
    impl = a.implicit is not None
    return ["slora sx %s %d %d %d" % (mhz_arg(a.sx[0]), int(a.sx[1]), int(a.sx[2]),
                                      int(a.sx[3])),
            "slora sx ext %d %d %d %d 0x%04x" % (impl, a.implicit or 0, not a.no_crc,
                                                 a.iq_inv, a.sync)]


def sx_expected(a):
    return {"ready": 1, "f_khz": khz(a.sx[0]), "bw": int(a.sx[1]), "sf": int(a.sx[2]),
            "cr": int(a.sx[3]), "implicit": int(a.implicit is not None),
            "len": a.implicit or 0, "crc": int(not a.no_crc), "iq": int(a.iq_inv),
            "sync": a.sync}


def check_readback(got, want, what):
    bad = ["%s: set %s, board says %s" % (k, v, got.get(k, "missing"))
           for k, v in want.items() if got.get(k) != v]
    if bad:
        raise ToolError("%s read back differs: %s" % (what, "; ".join(bad)))


def configure_sx(sh, a):
    for line in sx_lines(a):
        sh.command(line)
    sh.verified = False
    out = sh.command("slora show")
    got = parse_kv(out, "sx:")
    check_readback(got, sx_expected(a), "SX1280 settings")
    if got.get("pwr_dbm", 99) > a.max_power:
        raise ToolError("SX1280 power %s dBm is above --max-power %d" %
                        (got.get("pwr_dbm"), a.max_power))
    sh.verified = True
    return got


def configure_rx(sh, a):
    centre = a.tune if a.tune is not None else (a.sx[0] if a.sx else None)
    if centre is None:
        raise ToolError("no receiver frequency: --tune or --sx")
    line = "slora tune %s" % mhz_arg(centre)
    if a.gain is not None:
        line += " %s" % a.gain
    sh.command(line)
    sh.command("slora fmt %s %d" % (a.fmt, a.rate))
    got = parse_kv(sh.command("slora show"), "rx:")
    want = {"up": 1, "centre_khz": khz(centre), "fmt": a.fmt, "rate": a.rate * 1000000}
    if a.gain is not None and a.gain != "auto":
        want["gain"] = min(int(a.gain), got.get("gain_max", int(a.gain)))
    check_readback(got, want, "receiver settings")
    return got


# ----------------------------------------------------------------------------------------------
# Decode
# ----------------------------------------------------------------------------------------------


def load_ref():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "lora_ref.py")
    spec = importlib.util.spec_from_file_location("lora_ref", path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules.setdefault("lora_ref", mod)
    spec.loader.exec_module(mod)
    return mod


def sync_byte(word):
    """The 8 bit sync word of lora_ref from the SX1280's 16 bit register (driver's layout)."""
    return ((word >> 8) & 0xF0) | ((word >> 4) & 0x0F)


def cfo_from_ppm(ppm, f_khz):
    """Carrier offset in Hz seen in the capture when the SX1280 runs `ppm` low against the S3
    (measured 52.7 ppm at every frequency from 2405 to 2480 MHz): negative."""
    return -ppm * 1e-6 * f_khz * 1000.0


def decode_file(cs16, meta, dc=True, ref=None, cfo_hz=0.0, cfo_search=0.0):
    """Decode the capture with lora_ref.py: a list of result lines, and the frames.

    cfo_hz     known carrier offset in Hz (the receiver alone reaches only +-BW/4)
    cfo_search try CFO hypotheses spaced BW/4 around cfo_hz up to +-cfo_search Hz (slow)

    IQ: the SX1280 setting "standard" (iq=0) sends FALLING chirps in the S3's baseband, which the
    modem calls iq_inverted=True; its "inverted" (iq=1) sends rising ones. So iq_inverted is the
    opposite of the register flag. decode_auto_iq still tries the other sense when the first fails.
    """
    lr = ref or load_ref()
    sx, rate = meta["sx"], meta["frame"]["rate_hz"]
    p = lr.Params(sf=sx["sf"], bw=BW_HZ[sx["bw"]], cr=sx["cr"], explicit=not sx["implicit"],
                  crc=bool(sx["crc"]), sync_word=sync_byte(sx["sync"]),
                  preamble=meta.get("preamble", 12), iq_inverted=not sx["iq"],
                  implicit_len=sx["len"])
    # The channel sits at the SX1280's frequency, the stream's centre is the tune.
    offset = (sx["f_khz"] - meta["frame"]["freq_khz"]) * 1000.0
    x = lr.read_iq(cs16, "cs16", fs=rate, offset_hz=offset, dc_removal=dc)
    frames, inv = lr.decode_auto_iq(x, p, rate, cfo_prior_hz=cfo_hz, cfo_search_hz=cfo_search)
    lines = []
    for i, f in enumerate(frames):
        lines.append("frame %d t=%.6f s header=%s crc=%s snr=%.1f dB cfo=%+.0f Hz iq_inverted=%s "
                     "data=%s" % (i, f.start / rate, "ok" if f.header_ok else "BAD",
                                  {True: "ok", False: "FAIL", None: "none"}[f.crc_ok],
                                  f.snr_est_db, f.cfo_hz, inv, f.payload.hex()))
    return lines or ["no frames"], frames


# ----------------------------------------------------------------------------------------------
# Commands
# ----------------------------------------------------------------------------------------------


def write_capture(base, frame, meta):
    cs16 = base + ".cs16"
    with open(cs16, "wb") as f:
        f.write(to_cs16(frame))
    meta = dict(meta, cs16=os.path.basename(cs16))
    with open(base + ".json", "w") as f:
        json.dump(meta, f, indent=2, sort_keys=True)
        f.write("\n")
    return cs16


def cmd_cap(sh, a):
    meta = {"tool": "lora_cap.py", "time": datetime.datetime.now().isoformat(timespec="seconds"),
            "preamble": a.preamble, "full_scale": FULL_SCALE}
    if a.sx:
        meta["sx"] = configure_sx(sh, a)
    elif a.hex:
        raise ToolError("--hex needs --sx")
    meta["rx"] = configure_rx(sh, a)
    line = "slora cap %d" % a.ms
    if a.hex:
        bytes.fromhex(a.hex)
        line += " send " + a.hex
    out = sh.command(line, timeout=a.ms / 1000 + 20)
    stats = parse_kv(out, "cap:")
    meta["cap"] = stats
    if stats.get("ret") != 0 or "crc" not in stats:
        raise ToolError("capture failed: " + " | ".join(out))
    if a.hex and (stats.get("triggered") != 1 or stats.get("send_ret") != 0):
        raise ToolError("the send did not happen: " + " | ".join(out))
    frame = sh.fetch_dump()
    if frame.samples != stats.get("samples") or stats["crc"] != zlib.crc32(frame.data):
        raise ToolError("the dump does not match the capture's report")
    meta["frame"] = {"samples": frame.samples, "rate_hz": frame.rate_hz,
                     "freq_khz": frame.freq_khz, "gain": frame.gain, "fmt": frame.fmt,
                     "gaps": frame.gaps, "first_gap": frame.first_gap}
    status = 0
    if frame.gaps or stats.get("abandoned") or stats.get("status"):
        print("WARNING: the capture is not gapless (gaps %d, ring abandoned %s, status %s)" %
              (frame.gaps, stats.get("abandoned"), stats.get("status")))
        status = 2
    base = a.out or time.strftime("lora_%Y%m%d_%H%M%S")
    cs16 = write_capture(base, frame, meta)
    print("%d samples at %d S/s, centre %d kHz, peak %s of %d: %s" %
          (frame.samples, frame.rate_hz, frame.freq_khz, stats.get("peak"), FULL_SCALE, cs16))
    if a.decode:
        if "sx" not in meta:
            raise ToolError("--decode needs --sx")
        lines, _ = decode_file(cs16, meta, dc=not a.no_dc, cfo_hz=cfo_arg(a, meta),
                               cfo_search=a.cfo_search)
        print("\n".join(lines))
    return status


def cmd_level(sh, a):
    configure_rx(sh, a)
    got = parse_kv(sh.command("slora level", timeout=15), "level:")
    print("mean %s dBFS, peak %s dBFS, max |I|,|Q| %s, DC %s,%s, gain %s%s" %
          (got.get("mean_dbfs"), got.get("peak_dbfs"), got.get("max_abs"), got.get("dc_i"),
           got.get("dc_q"), got.get("gain"), "  CLIPS" if got.get("clip") else ""))
    return 2 if got.get("clip") else 0


def cmd_tx(sh, a):
    configure_sx(sh, a)
    if a.hex:
        out = sh.command("slora sx send " + a.hex, timeout=30)
    else:
        out = sh.command("slora sx sendn %d %d %d" % (a.count, a.len, a.gap),
                         timeout=a.count * (a.gap + 2000) / 1000 + 20)
    print("\n".join(out))
    return 0 if any(" ret=0" in ln for ln in out) else 1


def cmd_decode(a):
    with open(a.json) as f:
        meta = json.load(f)
    lines, _ = decode_file(os.path.join(os.path.dirname(a.json), meta["cs16"]), meta,
                           dc=not a.no_dc, cfo_hz=cfo_arg(a, meta), cfo_search=a.cfo_search)
    print("\n".join(lines))
    return 0


def cmd_run(sh, a):
    for line in a.lines:
        if TRANSMITS.match(line):
            raise ToolError("`run` does not send: use `tx` or `cap` (they read the settings back)")
        print("\n".join(sh.command(line)))
    return 0


def cfo_arg(a, meta):
    """Known carrier offset in Hz from the command line: --cfo, else --cfo-ppm at the SX1280's
    frequency, else 0 (the receiver then reaches only +-BW/4)."""
    if a.cfo is not None:
        return a.cfo
    return cfo_from_ppm(a.cfo_ppm, meta["sx"]["f_khz"])


def add_cfo_args(p):
    p.add_argument("--cfo", type=float, metavar="HZ",
                   help="known carrier offset of the packet, Hz (default 0)")
    p.add_argument("--cfo-ppm", type=float, default=0.0, metavar="PPM",
                   help="SX1280 low against the S3 by this much (measured 52.7 on the T3-S3: the "
                        "offset is then -130 kHz at 2475 MHz); default 0, and --cfo wins")
    p.add_argument("--cfo-search", type=float, default=0.0, metavar="HZ",
                   help="slow: also try offsets spaced BW/4 around the above out to +-HZ "
                        "(e.g. 150000) until a header decodes; can false-alarm on noise")


def build_parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__)
    ap.add_argument("--port", help="the shell's port (default: the one /dev/serial/by-id match)")
    ap.add_argument("--prompt", default=PROMPT, help="shell prompt regex")
    ap.add_argument("--max-power", type=int, default=-10,
                    help="abort if the SX1280 reports more than this, dBm (default -10)")
    ap.add_argument("-v", "--verbose", action="store_true", help="print every line exchanged")
    sub = ap.add_subparsers(dest="cmd", required=True)

    def sx_args(p, need):
        p.add_argument("--sx", nargs=4, metavar=("MHZ", "BW", "SF", "CR"), required=need,
                       help="SX1280 channel: MHz, bandwidth 203|406|812|1625, SF 5..12, CR 1..4")
        p.add_argument("--implicit", type=int, metavar="LEN", help="implicit header, payload LEN")
        p.add_argument("--no-crc", action="store_true")
        p.add_argument("--iq-inv", action="store_true", help="inverted I and Q")
        p.add_argument("--sync", type=lambda s: int(s, 0), default=0x1424,
                       help="16 bit sync word (default 0x1424)")
        p.add_argument("--preamble", type=int, default=12,
                       help="preamble the app sends (APP_SX_PREAMBLE), for the decoder")

    def rx_args(p):
        p.add_argument("--tune", help="S3 centre MHz (default: the SX1280's)")
        p.add_argument("--gain", help="S3 gain index or auto (default: the app's)")
        p.add_argument("--fmt", choices=["s16", "s8"], default="s16")
        p.add_argument("--rate", type=int, choices=[4, 2], default=2,
                       help="MS/s (s16 at 4 outruns the 40 MHz quad PSRAM: use s8)")

    sub.add_parser("show", help="print the board's settings")
    p = sub.add_parser("run", help="send lines that do not transmit")
    p.add_argument("lines", nargs="+")
    p = sub.add_parser("level", help="burst level and clipping")
    rx_args(p)
    p.set_defaults(sx=None)
    p = sub.add_parser("tx", help="send from the SX1280 (settings read back first)")
    sx_args(p, True)
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument("--hex")
    g.add_argument("--count", type=int)
    p.add_argument("--len", type=int, default=16)
    p.add_argument("--gap", type=int, default=100, help="ms between sendn packets")
    p = sub.add_parser("cap", help="record, fetch, write BASE.cs16 and BASE.json")
    sx_args(p, False)
    rx_args(p)
    p.add_argument("--ms", type=int, required=True)
    p.add_argument("--hex", help="have the SX1280 send this during the capture")
    p.add_argument("--out", help="output base name (default lora_<date>_<time>)")
    p.add_argument("--decode", action="store_true")
    p.add_argument("--no-dc", action="store_true", help="decode without removing DC")
    add_cfo_args(p)
    p = sub.add_parser("decode", help="decode a saved capture from its .json")
    p.add_argument("json")
    p.add_argument("--no-dc", action="store_true")
    add_cfo_args(p)
    return ap


def main(argv=None):
    a = build_parser().parse_args(argv)
    try:
        if a.cmd == "decode":
            return cmd_decode(a)
        if a.cmd == "tx" and a.hex and len(a.hex) // 2 > 90:
            raise ToolError("payload over 90 bytes does not fit one short line")
        sh = open_shell(find_port(a.port), a.prompt, print if a.verbose else None)
        if a.cmd == "show":
            print("\n".join(sh.command("slora show")))
            return 0
        return {"run": cmd_run, "level": cmd_level, "tx": cmd_tx, "cap": cmd_cap}[a.cmd](sh, a)
    except ToolError as e:
        print("lora_cap: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
