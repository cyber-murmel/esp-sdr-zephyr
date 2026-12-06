#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive the lora app over its CDC-ACM shell: configure the SX1280, record it, fetch, decode.

  lora_cap.py show
  lora_cap.py level [--tune MHZ] [--gain G]
  lora_cap.py tx  --sx MHZ BW SF CR (--hex HEX | --count N --len L --gap MS)
  lora_cap.py cap --ms N [--sx MHZ BW SF CR --hex HEX] [--out BASE] [--decode]
  lora_cap.py --tx-port P1 --rx-port P2 [--switch P3] cap --ms N --sx MHZ BW SF CR --hex HEX
                                                      [--tx-delay MS] [--out BASE] [--decode]
  lora_cap.py --tx-port P1 --rx-port P2 [--switch P3] per --sx MHZ BW SF CR [--n N] [--len L]
                                                      [--hex HEX] [--csv FILE]
  lora_cap.py --tx-port P1 --rx-port P2 [--switch P3] per --matrix [--csv FILE]
  lora_cap.py --tx-port P1 --rx-port P2 [--switch P3] txper --freq MHZ --sf SF.. --bw BW.. [--cr CR]
                                                      [--n N] [--len L] [--gap MS] [--cfo HZ]
                                                      [--tx-inv 0|1] [--sx-iq 0|1] [--csv FILE]
  lora_cap.py --tx-port P1 --rx-port P2 [--switch P3] txcal --freq MHZ [--sf SF] [--bw BW] [--n N] [--store] [--cfo HZ]
  lora_cap.py decode BASE.json [--cfo HZ | --cfo-ppm PPM] [--cfo-search HZ]
  lora_cap.py run "slora show" ...        (lines that cannot transmit)

The port is the board's CDC-ACM shell (the USB OTG port; the S3 does not reset when it opens;
the tool never touches DTR or RTS beyond what opening does). Commands go out one short line at a
time and every line's echo is checked. Whatever transmits first reads the configuration back
(`slora show`) and aborts on any difference, or on an output power above --max-power.
A capture writes BASE.cs16 (int16 I/Q, the lora_ref.py input) and BASE.json (what was set, what
the board reported, the frame's header); --decode runs lora_ref.py (same directory) on it.

Two boards (the T3-S3 only sends, a DevKitC records): --tx-port is the T3-S3's shell (configured
and read back as above, with the power guard), --rx-port the receiver's. The receiver's capture is
armed for --ms first, the SX1280 sends --tx-delay ms later (default 30), then the report and the dump
come from the receiver; --ms must exceed the delay plus the airtime (a warning and exit 2 if not).
--switch is the coordinator C5's MicroPython REPL: `rfswitch.select(dut="lora", load=5)` is sent
before anything else and the path read back (6, 5) twice, else abort. That port is opened with
DTR and RTS low so that the USB-Serial-JTAG chip is not reset.

Decoding: the SX1280 setting iq=0 ("standard") sends falling chirps in the S3's baseband, which
lora_ref.py calls iq_inverted=True; iq=1 ("inverted") sends rising ones. The tool passes
iq_inverted = not iq and still tries the other sense if the first finds nothing. The S3 sees the
SX1280 about 52.7 ppm low (-130 kHz at 2475 MHz), beyond the modem's +-BW/4 at BW 203 and 406 kHz:
--cfo HZ (or --cfo-ppm PPM, default 0: nothing assumed) takes it out before detection, and
--cfo-search HZ tries offsets spaced BW/4 out to +-HZ until a frame decodes with a good CRC (slow).

`per` measures the packet error rate of the S3's live receiver (`slora rx start`, lib/lora) with the
T3-S3 as the sender: per configuration the receiver is armed, the SX1280 sends N frames (`slora sx
sendn`: a big endian sequence number first, then a counting fill; or --hex: the same fixed payload N
times), `slora frames` and `slora stats` are read back, and one row is printed: SF, BW, fs, sent, ok,
CRC fail, PER, mean CFO, mean SNR, cycles per input sample, percent of real time. --matrix runs
the reduced matrix (SF5, 7, 9, 12 at every bandwidth, SF6 and SF11 at 812 kHz) and writes a CSV.

`txper` is the reverse: the S3's soft transmitter (--tx-port, `slora tx`, gain always 0) sends N
frames (`slora tx sendn`: byte 0 is the sequence number mod 256, byte k the value k) to the SX1280
(--rx-port, `slora sx rx`, which only receives). Both configurations are read back before anything
is sent, and the run is refused on any difference or a gain other than 0. Per configuration: sent,
CRC ok, CRC bad, header bad, missing, wrong payloads (counted as errors), PER, RSSI and SNR.

`txcal` calibrates the S3's crystal from the host: like `txper` for one configuration (gain 0, cfo 0),
it takes the SX1280's frequency error of each good frame (`SXFEI`), averages it, and adds it, as ppb of
the carrier, to the S3's applied ppb (`slora cal show`). `slora cal set` is sent only with --store, and
only with enough frames and a small spread; the stored value is read back (source=stored). It
replaces any temperature model. The S3's PLL residual (`residual_hz` of `slora tx show`) is removed.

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
# The ring's box4 output full scale (zsdr_ring.h), what the app's samples are counted in.
FULL_SCALE = 8192
BW_HZ = {203: 203125.0, 406: 406250.0, 812: 812500.0, 1625: 1625000.0}
LINE_MAX = 200  # the app's shell takes 255; one short line
PROMPT = r"uart:~\$ $"
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
KV = re.compile(r"(\w+)=(\S+)")
# What puts something on air: our commands, and Zephyr's own `lora` shell (with its own power).
TRANSMITS = re.compile(r"^\s*(slora\s+(sx|tx)\s+(send|sendn)\b|slora\s+cap\b.*\bsend\b|lora\s)")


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
        self._held = b""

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
        """Send one line and return the output lines (the echo and the prompt left out).

        A line that does not transmit is sent once more after a resync (an empty line, read to
        the prompt) when the echo or the prompt did not come: the shell can lose a character or
        be busy with the line before. A line that transmits is never repeated.
        """
        try:
            self.start(line)
            return self.finish(line, timeout, check_echo)
        except ToolError as e:
            if TRANSMITS.match(line) or str(e).startswith(("not one short", "refusing")):
                raise
            self.log("resync after: %s" % e)
            self._held = b""
            time.sleep(0.3)
            self.ser.reset_input_buffer()
            self.sync()
            self.start(line)
            return self.finish(line, timeout, check_echo)

    def start(self, line):
        """Send one line without waiting for its output; finish() collects it."""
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

    def wait_for(self, text, timeout):
        """Read until text appears in the output of the line start() sent; the bytes read are
        kept for finish(). Raises ToolError on timeout."""
        buf = self._held
        end = time.monotonic() + timeout
        while text not in ANSI.sub("", buf.decode(errors="replace")):
            if time.monotonic() >= end:
                self._held = buf
                raise ToolError("no %r within %g s; got %r" % (text, timeout, buf[-200:]))
            # Return as soon as anything arrives: read(4096) waits out the whole port timeout
            # (0.1 s) and the send would follow the capture start that much late.
            buf += self.ser.read(max(1, self.ser.in_waiting))
        self._held = buf

    def finish(self, line, timeout=10.0, check_echo=True):
        """The output lines of the line start() sent (the echo and the prompt left out)."""
        raw = self._read_to_prompt(timeout, squash(line) if check_echo else None, self._held)
        self._held = b""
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


SWITCH_DUT = 6  # the port `lora` is on the DUT board, see rfswitch.py on the C5
SWITCH_LOADS = (5, 6)  # load ports with an S3 behind them: XIAO (5), DevKitC 975c (6)


def switch_lines(load):
    return ["import rfswitch",
            'print("PATH", rfswitch.select(dut="lora", load=%d))' % load,
            'print("PATH", rfswitch.path())']
PATH_RE = re.compile(r"PATH \((\d+), (\d+)\)")


def open_serial_quiet(port):
    """A serial port opened without DTR and RTS: built unopened, both set low, then opened, so
    that a USB-Serial-JTAG chip sees no DTR-low/RTS-high glitch and is not reset."""
    import serial  # pyserial

    ser = serial.Serial()
    ser.port, ser.baudrate, ser.timeout = port, 115200, 0.1
    ser.rtscts = ser.dsrdtr = False
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def _read_until_prompt(ser, wait):
    """Bytes read until they end in the REPL prompt (">>>"), at most wait s: (bytes, found)."""
    buf = b""
    end = time.monotonic() + wait
    while time.monotonic() < end:
        buf += ser.read(4096)
        if ANSI.sub("", buf.decode(errors="replace")).rstrip().endswith(">>>"):
            return buf, True
    return buf, False


def select_switch(ser, timeout=5.0, log=None, prompt_wait=0.5, boot_wait=3.0, load=5):
    """Put the RF switch on the SX1280 (DUT) and an S3 (load port `load`) through the C5's
    MicroPython REPL on ser, read the path back with a second call, and return it.

    A bare CR first: the REPL answers with a prompt within prompt_wait s. Only without one a
    Ctrl-C goes out, and if the chip had printed anything meanwhile (boot text) it gets up to
    boot_wait s to reach the prompt. Then plain REPL lines, one at a time (no raw REPL). Raises
    ToolError if there is no prompt, if either answer is not (6, load) or the REPL does not
    answer.
    """
    if load not in SWITCH_LOADS:
        raise ToolError("RF switch load %r: only %s" % (load, SWITCH_LOADS))
    want_path = (SWITCH_DUT, load)
    log = log or (lambda s: None)
    ser.write(b"\r\n")
    buf, ok = _read_until_prompt(ser, prompt_wait)
    if not ok:
        ser.write(b"\x03")
        more, ok = _read_until_prompt(ser, boot_wait if buf else prompt_wait)
        buf += more
        if not ok:
            raise ToolError("RF switch REPL: no prompt (CR, then Ctrl-C); got %r" % buf[-200:])
    ser.reset_input_buffer()
    seen = []
    for line in switch_lines(load):
        ser.write(line.encode() + b"\r\n")
        buf = b""
        end = time.monotonic() + timeout
        want = line.startswith("print")
        while time.monotonic() < end:
            buf += ser.read(4096)
            text = ANSI.sub("", buf.decode(errors="replace"))
            m = PATH_RE.search(text)
            if (want and m) or (not want and text.rstrip().endswith(">>>")):
                break
        else:
            raise ToolError("RF switch REPL: no answer to %r within %g s; got %r" %
                            (line, timeout, buf[-200:]))
        log("switch> %s" % line)
        if want:
            seen.append((int(m.group(1)), int(m.group(2))))
    if seen != [want_path, want_path]:
        raise ToolError("RF switch path is %s after select and read-back, wanted %s twice" %
                        (seen, want_path))
    return seen[-1]


def find_port(port=None):
    if port:
        return port
    # ESP-SDR_LoRa: firmware from before the rename.
    ports = glob.glob("/dev/serial/by-id/*zsdr_LoRa*") + glob.glob("/dev/serial/by-id/*ESP-SDR_LoRa*")
    if len(ports) != 1:
        raise ToolError("%d ports match /dev/serial/by-id/*zsdr_LoRa* or *ESP-SDR_LoRa*: pass --port, or "
                        "--rx-port or --tx-port" % len(ports))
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
    rate = a.rate or 2
    sh.command("slora fmt %s %d" % (a.fmt, rate))
    got = parse_kv(sh.command("slora show"), "rx:")
    want = {"up": 1, "centre_khz": khz(centre), "fmt": a.fmt, "rate": rate * 1000000}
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
    return capture_result(sh, a, meta, stats)


def capture_result(sh, a, meta, stats):
    """Fetch the dump of the capture whose report is stats, check, write and decode it."""
    if stats.get("ret") != 0 or "crc" not in stats:
        raise ToolError("capture failed: %r" % stats)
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


MARGIN_MS = 20


def airtime_ms(a, length):
    """Airtime in ms of a `length` byte payload with the --sx settings (lora_ref's formula:
    preamble, sync, SFD, the SF5/6 gap, LDRO from SF 11, header, payload, CRC)."""
    lr = load_ref()
    p = lr.Params(sf=int(a.sx[2]), bw=BW_HZ[int(a.sx[1])], cr=int(a.sx[3]),
                  explicit=a.implicit is None, crc=not a.no_crc, preamble=a.preamble,
                  implicit_len=a.implicit or 0)
    return lr.time_on_air(length, p) * 1000.0


def pick_port(a):
    """The one shell of `show` and `run`: --port, or --rx-port, or --tx-port (not two)."""
    given = [x for x in (a.port, a.rx_port, a.tx_port) if x]
    if len(given) > 1:
        raise ToolError("`%s` talks to one board: pass only one of --port, --rx-port, --tx-port"
                        % a.cmd)
    return find_port(given[0] if given else None)


def two_board(a):
    return bool(a.tx_port or a.rx_port or a.switch)


def cmd_cap_two(tx, rx, a, switch=None):
    """The SX1280 on the tx board (T3-S3), the S3 receiver on the rx board (DevKitC).

    The receiver's capture is armed first (it runs for --ms), then after --tx-delay the tx board
    sends, then the capture's report and the dump are fetched from the rx board. The SX1280 is
    configured and read back (power guard) before anything is sent, as in the single-board mode.
    """
    if not a.sx or not a.hex:
        raise ToolError("two-board capture needs --sx and --hex")
    payload = bytes.fromhex(a.hex)
    need = a.tx_delay + airtime_ms(a, len(payload)) + MARGIN_MS
    if a.ms < need:
        print("lora_cap: refusing: --ms %d is below tx-delay %g + airtime %.1f + margin %d = %.1f "
              "ms; nothing sent" % (a.ms, a.tx_delay, airtime_ms(a, len(payload)), MARGIN_MS,
                                    need), file=sys.stderr)
        return 2
    meta = {"tool": "lora_cap.py", "time": datetime.datetime.now().isoformat(timespec="seconds"),
            "preamble": a.preamble, "full_scale": FULL_SCALE, "two_board": True}
    if switch is not None:
        meta["switch"] = list(select_switch(switch, load=a.switch_load))
    if a.rate is None:
        a.rate = 4
    meta["sx"] = configure_sx(tx, a)
    meta["rx"] = configure_rx(rx, a)
    rx_line = "slora cap %d" % a.ms
    rx.start(rx_line)
    # Closed loop: the app prints this when the first ring samples arrive.
    rx.wait_for("cap: running", 5.0)
    time.sleep(a.tx_delay / 1000.0)
    out = tx.command("slora sx send " + a.hex, timeout=30)
    sent = parse_kv(out, "send:")
    meta["send"] = sent
    stats = parse_kv(rx.finish(rx_line, timeout=a.ms / 1000 + 20), "cap:")
    meta["cap"] = stats
    if " ".join(out).find(" ret=0") < 0:
        raise ToolError("the send failed: " + " | ".join(out))
    return capture_result(rx, a, meta, stats)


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


# ----------------------------------------------------------------------------------------------
# Packet error rate of the live receiver
# ----------------------------------------------------------------------------------------------

# The reduced matrix of tmp/lora/matrix3.sh: SF 5, 7, 9, 12 at every bandwidth, SF 6 and 11 at 812.
MATRIX = [(5, 203), (5, 406), (5, 812), (5, 1625), (6, 812), (7, 203), (7, 406), (7, 812),
          (7, 1625), (9, 203), (9, 406), (9, 812), (9, 1625), (11, 812), (12, 203), (12, 406),
          (12, 812), (12, 1625)]
QUEUE_FRAMES = 128  # CONFIG_APP_LORA_FRAMES: the frames the receiver holds for `slora frames`
SETTLE_S = 0.15  # after `slora rx start`: the DC remover and the first stream samples
COLUMNS = ["sf", "bw", "fs", "sent", "ok", "crc_fail", "per", "cfo_hz", "snr_db", "cyc_per_sample",
           "rt_pct"]
CSV_EXTRA = ["bad_header", "bad_sync", "overrun", "gaps", "lost", "lapped", "q_drop", "gain_q8",
             "ring_abandoned", "ring_lost_pairs", "ring_late_max", "feed_max"]
RX_LINE = re.compile(r"^RX\s+(.*)$")


def parse_rx_frames(lines):
    """The `slora frames` lines ("RX n= len= crc= sf= cr= cfo= snr= data=") as dicts, payload as
    bytes (key `payload`); anything else in the lines is skipped."""
    out = []
    for line in lines:
        m = RX_LINE.match(line.strip())
        if not m:
            continue
        kv = {}
        for k, v in KV.findall(m.group(1)):
            if k == "data":
                kv[k] = v
            else:
                try:
                    kv[k] = int(v)
                except ValueError:
                    kv[k] = float(v)
        if "data" not in kv or "len" not in kv:
            continue
        kv["payload"] = bytes.fromhex(kv["data"])
        if len(kv["payload"]) != kv["len"]:
            continue
        out.append(kv)
    return out


def seq_payload(seq, length):
    """The payload `slora sx sendn` sends: a big endian sequence number, then k for byte k."""
    return bytes([seq >> 8 & 0xFF, seq & 0xFF]) + bytes(k & 0xFF for k in range(2, length))


def rx_start_line(sf, bw, fs, a, cr=None):
    """`slora rx start` for a configuration: SF, BW kHz, fs 2 or 4, and the options of args a."""
    line = "slora rx start %d %d" % (sf, bw)
    if cr:
        line += " %d" % cr
    line += " --fs %d" % fs
    line += " --gain %s" % (a.phy_gain or "auto")
    if a.cfo is not None:
        line += " --cfo %d" % int(round(a.cfo))
    line += " --sync 0x%02x" % sync_byte(a.sync)
    # The SX1280's standard IQ (iq=0) is iq_inverted in the S3's baseband.
    line += " --inv %d" % (0 if a.iq_inv else 1)
    if getattr(a, "rx_opts", None):
        line += " " + a.rx_opts
    return line


def per_row(sf, bw, fs, sent, frames, stats, fixed=None, length=16):
    """The result of one configuration.

    A frame counts as ok when its CRC held and its payload is one that was sent (a sequence
    number below `sent` with the counting fill, or the fixed payload); each sequence number
    counts once. With the fixed payload every ok frame counts, up to `sent`. CRC failures are the
    frames the receiver delivered with a bad CRC.
    """
    seen = set()
    ok = crc_fail = 0
    cfo, snr = [], []
    for f in frames:
        if not f.get("crc"):
            crc_fail += 1
            continue
        if fixed is not None:
            good = f["payload"] == fixed and ok < sent
        else:
            seq = int.from_bytes(f["payload"][:2], "big")
            good = seq < sent and seq not in seen and f["payload"] == seq_payload(seq, f["len"])
            seen.add(seq)
        if good:
            ok += 1
            cfo.append(f["cfo"])
            snr.append(f["snr"])
    cps = stats.get("cyc_per_sample_x100", 0) / 100.0
    row = {"sf": sf, "bw": bw, "fs": fs, "sent": sent, "ok": ok, "crc_fail": crc_fail,
           "per": (1.0 - ok / sent) if sent else 1.0,
           "cfo_hz": sum(cfo) / len(cfo) if cfo else None,
           "snr_db": sum(snr) / len(snr) if snr else None,
           "cyc_per_sample": cps, "rt_pct": stats.get("rt_pct_x10", 0) / 10.0}
    for k in CSV_EXTRA:
        row[k] = stats.get(k)
    return row


def format_row(r, header=False):
    def num(v, spec):
        return "-" if v is None else spec % v
    if header:
        return "%3s %5s %3s %5s %5s %8s %6s %9s %7s %8s %6s" % (
            "SF", "BW", "fs", "sent", "ok", "CRCfail", "PER", "cfo_Hz", "snr_dB", "cyc/smp", "%RT")
    return "%3d %5d %3d %5d %5d %8d %5.1f%% %9s %7s %8.1f %6.1f" % (
        r["sf"], r["bw"], r["fs"], r["sent"], r["ok"], r["crc_fail"], 100.0 * r["per"],
        num(r["cfo_hz"], "%.0f"), num(r["snr_db"], "%.1f"), r["cyc_per_sample"], r["rt_pct"])


def write_csv(path, rows):
    import csv
    with open(path, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=COLUMNS + CSV_EXTRA)
        w.writeheader()
        for r in rows:
            w.writerow({k: ("" if r.get(k) is None else r[k]) for k in COLUMNS + CSV_EXTRA})


def default_fs(bw):
    """2 MS/s up to 812 kHz (cheaper), 4 above: the design points of lib/lora."""
    return 4 if bw > 812 else 2


def per_one(tx, rx, a, sf, bw, log=print):
    """One configuration: arm the receiver, send, collect. Returns the row."""
    cfg = argparse.Namespace(**{**vars(a), "sx": [a.freq, str(bw), str(sf), str(a.cr)]})
    fs = a.fs or default_fs(bw)
    fixed = bytes.fromhex(a.hex) if a.hex else None
    length = len(fixed) if fixed else a.len
    if a.n > QUEUE_FRAMES:
        raise ToolError("--n %d is more than the receiver's queue (%d frames)" %
                        (a.n, QUEUE_FRAMES))
    configure_sx(tx, cfg)
    rx.command("slora tune %s %s" % (mhz_arg(a.freq), a.gain))
    rx.command("slora rx stop")
    start = rx.command(rx_start_line(sf, bw, fs, a, a.cr), timeout=15)
    got = parse_kv(start, "rx:")
    if "running" not in " ".join(start):
        raise ToolError("the receiver did not start: " + " | ".join(start))
    time.sleep(SETTLE_S)
    air = airtime_ms(cfg, length)
    if fixed:
        for i in range(a.n):
            out = tx.command("slora sx send " + a.hex, timeout=30 + air / 1000.0)
            if " ret=0" not in " ".join(out):
                raise ToolError("the send failed: " + " | ".join(out))
            time.sleep(a.gap / 1000.0)
    else:
        out = tx.command("slora sx sendn %d %d %d" % (a.n, length, a.gap),
                         timeout=a.n * (a.gap + air + 100) / 1000.0 + 20)
        if not any(" ret=0" in ln for ln in out):
            raise ToolError("the send failed: " + " | ".join(out))
    time.sleep(a.gap / 1000.0 + 0.2)
    frames = []
    for _ in range(QUEUE_FRAMES // 8 + 2):
        out = rx.command("slora frames 8")
        frames += parse_rx_frames(out)
        left = parse_kv(out, "frames:").get("left", 0)
        if left == 0:
            break
    stats = parse_kv(rx.command("slora stats"), "stats:")
    rx.command("slora rx stop")
    # The ring's counters are added up when its run ends: read them after the stop.
    after = parse_kv(rx.command("slora stats"), "stats:")
    for k in ("ring_abandoned", "ring_lost_pairs", "ring_late_max"):
        if k in after:
            stats[k] = after[k]
    row = per_row(sf, bw, fs, a.n, frames, stats, fixed, length)
    row["gain_q8"] = got.get("gain_q8", stats.get("gain_q8"))
    return row


def cmd_per(tx, rx, a, switch=None):
    """PER of the live receiver: one --sx configuration or the --matrix."""
    if a.matrix:
        configs = list(MATRIX)
    elif a.sf and a.bw:
        configs = [(a.sf, a.bw)]
    else:
        raise ToolError("per needs --sf and --bw, or --matrix")
    if any(bw not in BW_HZ for _, bw in configs):
        raise ToolError("bandwidth: 203, 406, 812 or 1625")
    if switch is not None:
        select_switch(switch, load=a.switch_load)
    print(format_row(None, header=True))
    rows = []
    for sf, bw in configs:
        row = per_one(tx, rx, a, sf, bw)
        rows.append(row)
        print(format_row(row), flush=True)
    path = a.csv or (time.strftime("lora_per_%Y%m%d_%H%M%S.csv") if a.matrix else None)
    if path:
        write_csv(path, rows)
        print("wrote %s" % path)
    return 0


# ----------------------------------------------------------------------------------------------
# Packet error rate of the soft transmitter (S3 `slora tx` to the SX1280 `slora sx rx`)
# ----------------------------------------------------------------------------------------------

TXPER_MARGIN_MS = 150  # per frame on top of airtime and gap: render, claim, shell
TXPER_LEAD_MS = 3000  # once, on top: the SX1280 arming and the first frame's start
TXPER_ARM_S = 0.5  # after `slora sx rx` is sent, before the transmitter starts
TXPER_MAX_N = 256  # byte 0 is the sequence number mod 256: unique only up to this
TX_BAND_KHZ = (2400000, 2483500)
SXRX_LINE = re.compile(r"^SXRX\s+(\d+)\s+len=(\d+)\s+crc=(ok|bad)\s+rssi=(-?\d+)\s+snr=(-?\d+)"
                       r"\s+data=([0-9a-fA-F]*)$")
SXRX_DONE = re.compile(r"^SXRX\s+done\s+(.*)$")
TXPER_COLUMNS = ["sf", "bw", "n", "tx_sent", "ok", "crc_bad", "hdr_bad", "missing", "wrong", "per",
                 "rssi_mean", "rssi_min", "rssi_max", "snr_mean", "snr_min", "snr_max",
                 "tx_late"]


def parse_sxrx(lines):
    """The `slora sx rx` output: (frames, done). A frame is a dict idx, len, crc (bool), rssi,
    snr, payload (bytes); done is the dict of the `SXRX done` line (rx, crc_bad, hdr_bad,
    timeout) or None when it is missing. Other lines are skipped."""
    frames, done = [], None
    for line in lines:
        line = line.strip()
        m = SXRX_LINE.match(line)
        if m and len(m.group(6)) % 2 == 0:
            frames.append({"idx": int(m.group(1)), "len": int(m.group(2)),
                           "crc": m.group(3) == "ok", "rssi": int(m.group(4)),
                           "snr": int(m.group(5)), "payload": bytes.fromhex(m.group(6))})
            continue
        m = SXRX_DONE.match(line)
        if m:
            done = {k: int(v) for k, v in KV.findall(m.group(1)) if re.fullmatch(r"-?\d+", v)}
    return frames, done


def parse_tx_show(lines):
    """The `slora tx show` lines as one dict (ints; sync=0x.. as int)."""
    return parse_kv(lines, "tx:")


def parse_txn(lines):
    """The `TXN sent=.. of N len=.. late_or_dropped=.. ret=..` line as a dict (sent, of, len,
    late_or_dropped, ret), None without one."""
    for line in lines:
        m = re.match(r"^TXN\s+sent=(\d+)\s+of\s+(\d+)\s+(.*)$", line.strip())
        if m:
            out = {"sent": int(m.group(1)), "of": int(m.group(2))}
            out.update({k: int(v) for k, v in KV.findall(m.group(3)) if re.fullmatch(r"-?\d+", v)})
            return out
    return None


def tx_seq_payload(seq, length):
    """The payload of `slora tx sendn`: byte 0 the sequence number (mod 256), byte k the value k."""
    return bytes([seq & 0xFF]) + bytes(k & 0xFF for k in range(1, length))


def tx_expected(a, sf, bw):
    """What `slora tx show` must say for the configuration, the --tx-gain step included."""
    return {"ch_khz": khz(a.freq), "sf": sf, "bw": bw, "cr": a.cr, "sync": sync_byte(a.sync),
            "inv": a.tx_inv, "cfo": int(a.cfo), "gain": tx_gain(a)}


def tx_gain(a):
    """The S3 transmit step asked for: 0 (weakest) unless --tx-gain says otherwise."""
    return int(getattr(a, "tx_gain", 0) or 0)


def check_tx_band(freq):
    if not TX_BAND_KHZ[0] <= khz(freq) <= TX_BAND_KHZ[1]:
        raise ToolError("channel %s MHz is outside 2400 to 2483.5 MHz" % freq)


def txper_row(sf, bw, n, frames, tx_sent=None, tx_late=0, hdr_bad=0, length=16):
    """The result of one configuration of `txper`.

    ok: a frame with a good CRC whose payload is what `sendn` sends for its sequence number (below
    n, first copy). wrong: good CRC but another payload or a repeated sequence number (errors).
    crc_bad: frames the receiver delivered with a bad CRC. missing: sent frames not accounted for.
    """
    seen = set()
    ok = wrong = crc_bad = 0
    rssi, snr = [], []
    for f in frames:
        if not f["crc"]:
            crc_bad += 1
            continue
        rssi.append(f["rssi"])
        snr.append(f["snr"])
        seq = f["payload"][0] if f["payload"] else -1
        good = (0 <= seq < n and seq not in seen and f["len"] == length and
                f["payload"] == tx_seq_payload(seq, length))
        if good:
            seen.add(seq)
            ok += 1
        else:
            wrong += 1

    def stat(v, fn):
        return fn(v) if v else None
    return {"sf": sf, "bw": bw, "n": n, "tx_sent": n if tx_sent is None else tx_sent, "ok": ok,
            "crc_bad": crc_bad, "hdr_bad": hdr_bad, "missing": max(0, n - ok - wrong - crc_bad),
            "wrong": wrong, "per": (1.0 - ok / n) if n else 1.0,
            "rssi_mean": stat(rssi, lambda v: sum(v) / len(v)), "rssi_min": stat(rssi, min),
            "rssi_max": stat(rssi, max), "snr_mean": stat(snr, lambda v: sum(v) / len(v)),
            "snr_min": stat(snr, min), "snr_max": stat(snr, max), "tx_late": tx_late}


def format_txper_row(r, header=False):
    def num(v, spec):
        return "-" if v is None else spec % v
    if header:
        return "%3s %5s %4s %5s %4s %7s %7s %7s %5s %6s %7s %7s %7s %6s" % (
            "SF", "BW", "n", "txok", "ok", "CRCbad", "hdrbad", "missing", "wrong", "PER",
            "rssi", "rssi_mm", "snr", "late")
    return "%3d %5d %4d %5d %4d %7d %7d %7d %5d %5.1f%% %7s %7s %7s %6d" % (
        r["sf"], r["bw"], r["n"], r["tx_sent"], r["ok"], r["crc_bad"], r["hdr_bad"],
        r["missing"], r["wrong"], 100.0 * r["per"], num(r["rssi_mean"], "%.1f"),
        "-" if r["rssi_min"] is None else "%d/%d" % (r["rssi_min"], r["rssi_max"]),
        num(r["snr_mean"], "%.1f"), r["tx_late"])


def write_txper_csv(path, rows):
    import csv
    with open(path, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=TXPER_COLUMNS)
        w.writeheader()
        for r in rows:
            w.writerow({k: ("" if r.get(k) is None else r[k]) for k in TXPER_COLUMNS})


def txper_sx_args(a, sf, bw):
    """The args namespace configure_sx and airtime_ms take, for the SX1280 side of `txper`."""
    return argparse.Namespace(sx=[getattr(a, "sx_freq", None) or a.freq, str(bw), str(sf), str(a.cr)], implicit=None,
                              no_crc=False, iq_inv=bool(a.sx_iq), sync=a.sync,
                              preamble=a.preamble, max_power=a.max_power)


def configure_tx(tx, a, sf, bw):
    """Set the soft transmitter (gain 0) and read it back; ToolError on any difference."""
    tx.command("slora tx cfg %s %d %d %d" % (mhz_arg(a.freq), sf, bw, a.cr))
    tx.command("slora tx opt %d %d %d %d %d" % (tx_gain(a), a.tx_inv, int(a.cfo),
                                                 sync_byte(a.sync), a.amp))
    tx.verified = False
    got = parse_tx_show(tx.command("slora tx show"))
    check_readback(got, tx_expected(a, sf, bw), "soft transmitter settings")
    tx.verified = True
    return got


def send_and_collect(tx, rx, a, cfg, sf, bw):
    """Arm the SX1280, send `slora tx sendn`, read both sides: (frames, done, txn, rx_out)."""
    air = airtime_ms(cfg, a.len)
    per_frame = air + a.gap + TXPER_MARGIN_MS
    rx_ms = int(a.n * per_frame + TXPER_LEAD_MS)
    rx_line = "slora sx rx %d %d" % (min(1000, a.n + 10), min(600000, rx_ms))
    tx_line = "slora tx sendn %d %d %d" % (a.n, a.len, a.gap)
    # `slora sx rx` blocks the receiver's shell until it is done: send it, drive the transmitter,
    # then read the receiver's lines up to its prompt. The sendn line is never repeated.
    rx.start(rx_line)
    time.sleep(TXPER_ARM_S)
    tx.start(tx_line)
    tx_out = tx.finish(tx_line, timeout=a.n * per_frame / 1000.0 + 20)
    rx_out = rx.finish(rx_line, timeout=max(5.0, rx_ms / 1000.0 + 10))
    frames, done = parse_sxrx(rx_out)
    txn = parse_txn(tx_out)
    if txn is None:
        raise ToolError("no TXN line from the transmitter: " + " | ".join(tx_out[-3:]))
    if done is None:
        raise ToolError("no `SXRX done` line from the SX1280: " + " | ".join(rx_out[-3:]))
    return frames, done, txn, rx_out


def txper_one(tx, rx, a, sf, bw, log=print):
    """One configuration: configure and read back both boards, arm the SX1280, send, collect."""
    cfg = txper_sx_args(a, sf, bw)
    configure_tx(tx, a, sf, bw)
    configure_sx(rx, cfg)
    frames, done, txn, _ = send_and_collect(tx, rx, a, cfg, sf, bw)
    return txper_row(sf, bw, a.n, frames, txn["sent"], txn.get("late_or_dropped", 0),
                     done.get("hdr_bad", 0), a.len)


def cmd_txper(tx, rx, a, switch=None):
    """PER of the soft transmitter at the SX1280: --sf x --bw configurations."""
    if not a.sf or not a.bw:
        raise ToolError("txper needs --sf and --bw")
    if any(bw not in BW_HZ for bw in a.bw):
        raise ToolError("bandwidth: 203, 406, 812 or 1625")
    if not 1 <= a.n <= TXPER_MAX_N:
        raise ToolError("--n must be 1 to %d (byte 0 is the sequence number)" % TXPER_MAX_N)
    if not 1 <= a.len <= 255:
        raise ToolError("--len must be 1 to 255")
    check_tx_band(a.freq)
    if a.sx_freq:
        check_tx_band(a.sx_freq)
    if switch is not None:
        select_switch(switch, load=a.switch_load)
    print(format_txper_row(None, header=True))
    rows = []
    for sf in a.sf:
        for bw in a.bw:
            row = txper_one(tx, rx, a, sf, bw)
            rows.append(row)
            print(format_txper_row(row), flush=True)
    if a.csv:
        write_txper_csv(a.csv, rows)
        print("wrote %s" % a.csv)
    return 0


# ---- txcal: crystal calibration of the S3 from the SX1280's frequency error ----
#
# Sign. `slora sx rx` prints `SXFEI seq=N hz=F` after each frame, F the SX1280's FEI register
# (0x954..0x956) scaled to Hz as RadioLib does. The datasheet does not say which way it points,
# so the convention is a named constant, measured on air (2026-12-09, DevKitC TX at 2475 MHz,
# SF7/BW203, gain 0, SX1280 RX with --sx-iq 1): applied 21600 ppb gave a mean FEI of +292 Hz
# (n=30), applied 26600 ppb (5000 ppb more, so the S3 carrier about 12.4 kHz LOWER) gave +13232
# Hz. A carrier below the SX1280 gives a POSITIVE FEI: FEI_SIGN = -1. Valid only for --sx-iq 1
# (the polarity that receives the S3); with --sx-iq 0 the sign is not established, --store then
# needs --fei-sign given explicitly.
# ppb. zsdr_tune asks the PLL for f / (1 + ppb) (include/zsdr/zsdr_cal.h, apps/lora/src/
# cal.c), so the LO sits at f (1 + e - ppb) for a crystal error e: the carrier error that remains
# is e - ppb, and a ppb change by +remaining zeroes it: new_ppb = old_ppb + err_hz / f * 1e9.
# PLL residual. The PLL takes whole kHz: the LO sits residual_hz (the TX LO's, zsdr_get_lo_residual_hz(),
# `residual_hz=` of `slora tx show`, LO minus asked, latched at the start of the last transmission,
# `none` before the first) above where
# it was asked, so the measured carrier error is the crystal's plus residual_hz:
# crystal part = FEI_SIGN * mean_fei - residual_hz.
FEI_SIGN = -1
TXCAL_MIN_FRAMES = 10
TXCAL_SD_MAX_PPB = 1000  # LORA_CAL_SD_MAX_PPB of apps/lora/src/cal_math.h
SXFEI_LINE = re.compile(r"^SXFEI\s+seq=(\d+)\s+hz=(-?\d+)$")
CAL_APPLIED = re.compile(r"^cal:\s+applied_ppb=(-?\d+)\b")


def parse_sxfei(lines):
    """The `SXFEI seq=N hz=F` lines as {seq: hz}."""
    out = {}
    for line in lines:
        m = SXFEI_LINE.match(line.strip())
        if m:
            out[int(m.group(1))] = int(m.group(2))
    return out


def parse_cal_applied(lines):
    """ppb of the `cal: applied_ppb=N ...` line of `slora cal show`, None without one."""
    for line in lines:
        m = CAL_APPLIED.match(line.strip())
        if m:
            return int(m.group(1))
    return None


def txcal_new_ppb(old_ppb, mean_fei_hz, freq_mhz, sign=FEI_SIGN, residual_hz=0):
    """The ppb to store: old_ppb plus the crystal's carrier error, in ppb of the carrier.

    The carrier error is sign * mean_fei_hz; the PLL's residual_hz (LO minus asked) is part of it
    and not the crystal's, so it is taken off. Worked example: old 0, the carrier 53.5 kHz high
    (FEI about -53500 with FEI_SIGN -1) at 2475 MHz: new about +21616."""
    err_hz = sign * mean_fei_hz - residual_hz
    return int(round(old_ppb + err_hz / (float(freq_mhz) * 1e6) * 1e9))


def txcal_stats(fei, freq_mhz):
    """(n, mean_hz, sd_hz, sd_ppb) of the FEI values (sample sd, 0 for one value)."""
    n = len(fei)
    mean = sum(fei) / n
    sd = (sum((v - mean) ** 2 for v in fei) / (n - 1)) ** 0.5 if n > 1 else 0.0
    return n, mean, sd, sd / (float(freq_mhz) * 1e6) * 1e9


def txcal_fei(frames, fei, n, length):
    """FEI values of the frames with a good CRC and the payload `sendn` sends for their index."""
    out, seen = [], set()
    for f in frames:
        seq = f["payload"][0] if f["payload"] else -1
        if (f["crc"] and f["idx"] in fei and 0 <= seq < n and seq not in seen and
                f["len"] == length and f["payload"] == tx_seq_payload(seq, length)):
            seen.add(seq)
            out.append(fei[f["idx"]])
    return out


CAL_ERROR = re.compile(r"^cal:\s")
CAL_SOURCE = re.compile(r"^cal:\s+applied_ppb=-?\d+\s+source=(\w+)")


def txcal_measure(tx, rx, a, switch=None):
    """Send --n frames and measure: dict of fei (list), old (applied ppb) and residual (Hz)."""
    if a.sf is None or a.bw not in BW_HZ:
        raise ToolError("txcal needs --sf and --bw (203, 406, 812 or 1625)")
    if not TXCAL_MIN_FRAMES <= a.n <= TXPER_MAX_N:
        raise ToolError("--n must be %d to %d" % (TXCAL_MIN_FRAMES, TXPER_MAX_N))
    if not 1 <= a.len <= 255:
        raise ToolError("--len must be 1 to 255")
    check_tx_band(a.freq)
    if switch is not None:
        select_switch(switch, load=a.switch_load)
    cfg = txper_sx_args(a, a.sf, a.bw)
    configure_tx(tx, a, a.sf, a.bw)  # reads back gain 0 and the cfo (0 unless --cfo) or raises
    configure_sx(rx, cfg)
    frames, done, txn, rx_out = send_and_collect(tx, rx, a, cfg, a.sf, a.bw)
    fei = txcal_fei(frames, parse_sxfei(rx_out), a.n, a.len)
    # after the frames: the radio ran, so these are the ppb and the PLL residual of the transmissions
    old = parse_cal_applied(tx.command("slora cal show"))
    if old is None:
        raise ToolError("no `cal: applied_ppb=` line from `slora cal show` (S3 image without cal?)")
    residual = parse_tx_show(tx.command("slora tx show")).get("residual_hz")
    if residual is None:
        raise ToolError("no `residual_hz=` in `slora tx show` (S3 image too old)")
    if not isinstance(residual, int):
        raise ToolError("`slora tx show` says residual_hz=%s: no frame was transmitted" % residual)
    print("txcal: sent=%d received=%d with FEI=%d, applied_ppb=%d residual_hz=%d" %
          (txn["sent"], len(frames), len(fei), old, residual))
    if len(fei) < TXCAL_MIN_FRAMES:
        raise ToolError("only %d usable frames, %d needed: nothing changed" %
                        (len(fei), TXCAL_MIN_FRAMES))
    return {"fei": fei, "old": old, "residual": residual}


def txcal_store(tx, new):
    """`slora cal set`, then read `slora cal show` back: ToolError on any `cal:` error line, a
    source other than stored or another value. (Replaces any temperature model: points=0.)"""
    saved = False
    for line in tx.command("slora cal set %d" % new):
        line = line.strip()
        if line.startswith("cal: saved "):
            saved = True
        elif CAL_ERROR.match(line):
            raise ToolError("`slora cal set %d` failed: %s" % (new, line))
    if not saved:
        raise ToolError("`slora cal set %d` gave no `cal: saved` line" % new)
    lines = tx.command("slora cal show")
    got = parse_cal_applied(lines)
    m = next((CAL_SOURCE.match(x.strip()) for x in lines if CAL_SOURCE.match(x.strip())), None)
    if got != new or m is None or m.group(1) != "stored":
        raise ToolError("`slora cal set %d` read back applied_ppb=%s source=%s, not stored" %
                        (new, got, m.group(1) if m else None))


def cmd_txcal(tx, rx, a, switch=None):
    """Measure the S3 carrier error at the SX1280 and (with --store) store the corrected ppb."""
    if a.cfo != 0 and a.store:
        raise ToolError("--store needs --cfo 0 (--cfo is for the sign test only)")
    if a.store and a.sx_iq != 1 and a.fei_sign is None:
        raise ToolError("--store with --sx-iq %d: FEI_SIGN is established for --sx-iq 1 only, "
                        "give --fei-sign" % a.sx_iq)
    sign = FEI_SIGN if a.fei_sign is None else a.fei_sign
    m = txcal_measure(tx, rx, a, switch)
    fei, old, residual = m["fei"], m["old"], m["residual"]
    n, mean, sd, sd_ppb = txcal_stats(fei, a.freq)
    new = txcal_new_ppb(old, mean, a.freq, sign, residual)
    print("txcal: n=%d mean_hz=%.0f sd_hz=%.0f (%.0f ppb) min_hz=%d max_hz=%d residual_hz=%d "
          "old_ppb=%d new_ppb=%d" % (n, mean, sd, sd_ppb, min(fei), max(fei), residual, old, new))
    if sd_ppb > TXCAL_SD_MAX_PPB:
        raise ToolError("spread %.0f ppb is beyond %d: one transmitter, steady? nothing changed" %
                        (sd_ppb, TXCAL_SD_MAX_PPB))
    if not a.store:
        if a.cfo != 0 or (a.sx_iq != 1 and a.fei_sign is None):
            print("txcal: not stored; new_ppb is not a calibration (--cfo %d, --sx-iq %d%s)" %
                  (a.cfo, a.sx_iq, "" if a.fei_sign is not None else ", no --fei-sign"))
        else:
            print("txcal: not stored (--store stores %d ppb)" % new)
        return 0
    txcal_store(tx, new)
    print("txcal: stored %d ppb, read back with source=stored (any temperature model is replaced:"
          " points=0)" % new)
    return 0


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
    ap.add_argument("--tx-port", help="two-board `cap`: the shell of the board with the SX1280 "
                                      "(T3-S3); it only sends")
    ap.add_argument("--rx-port", help="two-board `cap` and `level`: the shell of the receiving "
                                      "S3 (DevKitC)")
    ap.add_argument("--switch", metavar="PORT",
                    help="the RF switch coordinator's MicroPython REPL (C5): select DUT lora and "
                         "load 5 first and read the path back")
    ap.add_argument("--switch-load", type=int, default=5, choices=SWITCH_LOADS,
                    help="the load port of the S3 board: 5 XIAO, 6 DevKitC 975c (default 5)")
    ap.add_argument("--tx-delay", type=float, default=30.0, metavar="MS",
                    help="two-board `cap`: send this long after the receiver was armed "
                         "(default 30)")
    ap.add_argument("--prompt", default=PROMPT, help="shell prompt regex")
    ap.add_argument("--max-power", type=int, default=-18,
                    help="abort if the SX1280 reports more than this, dBm (default -18, the T3-S3 overlay cap)")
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
        p.add_argument("--rate", type=int, choices=[4, 2], default=None,
                       help="MS/s (default 2, or 4 in two-board mode; s16 at 4 outruns the "
                            "T3-S3's 40 MHz quad PSRAM: use s8 there)")

    sub.add_parser("show", help="print the board's settings")
    p = sub.add_parser("per", help="packet error rate of the live receiver (two boards)")
    p.set_defaults(implicit=None, no_crc=False)
    p.add_argument("--rx-opts", help="extra options for `slora rx start`, e.g. \"--dec 0 --fe 1\"")
    p.add_argument("--sf", type=int, choices=range(5, 13), metavar="SF")
    p.add_argument("--bw", type=int, choices=sorted(BW_HZ), help="kHz")
    p.add_argument("--cr", type=int, default=1, choices=range(1, 5))
    p.add_argument("--freq", default="2450", help="MHz, the SX1280's channel and the S3's tune")
    p.add_argument("--matrix", action="store_true", help="the reduced matrix, CSV at the end")
    p.add_argument("--csv", help="write the rows here (--matrix: lora_per_<date>.csv)")
    p.add_argument("--n", type=int, default=50, help="frames per configuration (at most 128)")
    p.add_argument("--len", type=int, default=16, help="payload bytes of the numbered frames")
    p.add_argument("--hex", help="send this payload n times instead of numbered frames")
    p.add_argument("--gap", type=int, default=50, help="ms between frames (default 50)")
    p.add_argument("--gain", default="8", help="S3 radio gain index or auto (default 8)")
    p.add_argument("--phy-gain", help="receiver digital gain: Q8 number or auto (default auto)")
    p.add_argument("--fs", type=int, choices=[2, 4], help="MS/s (default 2 up to BW 812, else 4)")
    p.add_argument("--cfo", type=float, metavar="HZ", help="carrier offset prior (the app's default)")
    p.add_argument("--sync", type=lambda s: int(s, 0), default=0x1424,
                   help="the SX1280's 16 bit sync word (default 0x1424)")
    p.add_argument("--iq-inv", action="store_true", help="inverted I and Q")
    p.add_argument("--preamble", type=int, default=12,
                   help="preamble the app sends (APP_SX_PREAMBLE), for the airtime")
    p = sub.add_parser("txper", help="packet error rate of the S3 soft transmitter at the SX1280")
    p.add_argument("--freq", default="2450", help="MHz, 2400 to 2483.5 (default 2450)")
    p.add_argument("--tx-gain", type=int, default=0, choices=range(0, 18), metavar="STEP",
                   help="S3 transmit step, 0 (weakest, default) to 17; the firmware's "
                   "APP_LORA_TX_GAIN_MAX must allow it")
    p.add_argument("--sx-freq", help="MHz the SX1280 listens on, if not --freq (offset and "
                   "image tests)")
    p.add_argument("--sf", type=int, nargs="+", choices=range(5, 13), metavar="SF")
    p.add_argument("--bw", type=int, nargs="+", choices=sorted(BW_HZ), metavar="KHZ")
    p.add_argument("--cr", type=int, default=1, choices=range(1, 5))
    p.add_argument("--n", type=int, default=50, help="frames per configuration (1 to 256)")
    p.add_argument("--len", type=int, default=16, help="payload bytes (default 16)")
    p.add_argument("--gap", type=int, default=100, help="ms between frames (default 100)")
    p.add_argument("--cfo", type=int, default=0, metavar="HZ", help="`slora tx opt` cfo (default 0)")
    p.add_argument("--tx-inv", type=int, choices=[0, 1], default=0, help="`slora tx opt` inv")
    p.add_argument("--sx-iq", type=int, choices=[0, 1], default=1, help="SX1280 iq (1 inverted, the polarity that receives the S3 soft TX)")
    p.add_argument("--amp", type=int, default=100, help="`slora tx opt` amp (default 100)")
    p.add_argument("--sync", type=lambda s: int(s, 0), default=0x1424,
                   help="the SX1280's 16 bit sync word (default 0x1424), the 8 bit one is derived")
    p.add_argument("--preamble", type=int, default=12, help="preamble, for the airtime")
    p.add_argument("--csv", help="write the rows here")
    p = sub.add_parser("txcal", help="calibrate the S3 crystal (ppb) from the SX1280's FEI")
    p.add_argument("--freq", default="2450", help="MHz, 2400 to 2483.5 (default 2450)")
    p.add_argument("--sf", type=int, default=7, choices=range(5, 13), metavar="SF")
    p.add_argument("--bw", type=int, default=812, choices=sorted(BW_HZ), metavar="KHZ")
    p.add_argument("--cr", type=int, default=1, choices=range(1, 5))
    p.add_argument("--n", type=int, default=30, help="frames (%d to 256, default 30)" % TXCAL_MIN_FRAMES)
    p.add_argument("--len", type=int, default=16, help="payload bytes (default 16)")
    p.add_argument("--gap", type=int, default=100, help="ms between frames (default 100)")
    p.add_argument("--sx-iq", type=int, choices=[0, 1], default=1, help="SX1280 iq (default 1)")
    p.add_argument("--sync", type=lambda s: int(s, 0), default=0x1424)
    p.add_argument("--preamble", type=int, default=12, help="preamble, for the airtime")
    p.add_argument("--fei-sign", type=int, choices=[-1, 1], default=None,
                   help="-1: a positive FEI means the S3 carrier is low (default %d, measured with "
                        "--sx-iq 1; --store with --sx-iq 0 needs it given)" % FEI_SIGN)
    p.add_argument("--cfo", type=int, default=0,
                   help="Hz added to the S3 carrier, for the sign test only (--store needs 0)")
    p.add_argument("--store", action="store_true",
                   help="send `slora cal set` with the result (replaces any temperature model)")
    p.set_defaults(tx_inv=0, amp=100, sx_freq=None)  # the carrier is measured as it is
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
        log = print if a.verbose else None
        if a.cmd == "cap" and two_board(a):
            if not (a.tx_port and a.rx_port) or a.port:
                raise ToolError("two-board mode needs --tx-port and --rx-port (and no --port)")
            sw = open_serial_quiet(a.switch) if a.switch else None
            tx = open_shell(a.tx_port, a.prompt, log)
            rx = open_shell(a.rx_port, a.prompt, log)
            return cmd_cap_two(tx, rx, a, sw)
        if a.cmd == "per":
            if not (a.tx_port and a.rx_port) or a.port:
                raise ToolError("per needs --tx-port and --rx-port (and no --port)")
            sw = open_serial_quiet(a.switch) if a.switch else None
            return cmd_per(open_shell(a.tx_port, a.prompt, log), open_shell(a.rx_port, a.prompt, log),
                           a, sw)
        if a.cmd == "txper":
            if not (a.tx_port and a.rx_port) or a.port:
                raise ToolError("txper needs --tx-port (S3) and --rx-port (SX1280) (and no --port)")
            sw = open_serial_quiet(a.switch) if a.switch else None
            return cmd_txper(open_shell(a.tx_port, a.prompt, log),
                             open_shell(a.rx_port, a.prompt, log), a, sw)
        if a.cmd == "txcal":
            if not (a.tx_port and a.rx_port) or a.port:
                raise ToolError("txcal needs --tx-port (S3) and --rx-port (SX1280) (and no --port)")
            sw = open_serial_quiet(a.switch) if a.switch else None
            return cmd_txcal(open_shell(a.tx_port, a.prompt, log),
                             open_shell(a.rx_port, a.prompt, log), a, sw)
        if a.cmd == "level" and a.rx_port:
            return cmd_level(open_shell(a.rx_port, a.prompt, log), a)
        if a.cmd == "tx" and a.tx_port:
            return cmd_tx(open_shell(a.tx_port, a.prompt, log), a)
        if a.switch or (a.cmd not in ("show", "run") and (a.tx_port or a.rx_port)):
            raise ToolError("--switch is for two-board `cap`; --tx-port is for `cap` and `tx`, "
                            "--rx-port for `cap` and `level`, either for `show` and `run`")
        sh = open_shell(pick_port(a), a.prompt, log)
        if a.cmd == "show":
            print("\n".join(sh.command("slora show")))
            return 0
        return {"run": cmd_run, "level": cmd_level, "tx": cmd_tx, "cap": cmd_cap}[a.cmd](sh, a)
    except ToolError as e:
        print("lora_cap: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
