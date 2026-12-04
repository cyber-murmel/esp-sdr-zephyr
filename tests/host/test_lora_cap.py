# SPDX-License-Identifier: GPL-3.0-or-later
"""Host tool of the lora app (apps/lora/tools/lora_cap.py), no hardware.

The dump frame is built here from the layout comment above cmd_dump() in apps/lora/src/main.c
(offsets, little endian), not with the tool's own struct, so the two sides are compared. The
shell is a fake port that echoes like the Zephyr shell.
"""

import json
import os
import re
import struct
import zlib

import numpy as np
import pytest

from conftest import load

lc = load("apps/lora/tools/lora_cap.py", "lora_cap")


def crc(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def make_frame(data, samples, fmt=0, rate=4000000, freq=2425000, gain=8, gaps=0,
               first_gap=0xFFFFFFFF, version=1):
    h = bytearray(44)
    h[0:4] = b"LCAP"
    h[4:6] = version.to_bytes(2, "little")
    h[6:8] = (44).to_bytes(2, "little")
    h[8:12] = len(data).to_bytes(4, "little")
    h[12:16] = samples.to_bytes(4, "little")
    h[16:20] = rate.to_bytes(4, "little")
    h[20:24] = freq.to_bytes(4, "little")
    h[24:26] = gain.to_bytes(2, "little", signed=True)
    h[26] = fmt
    h[27] = 1 if gaps else 0
    h[28:32] = gaps.to_bytes(4, "little")
    h[32:36] = first_gap.to_bytes(4, "little")
    h[36:40] = crc(data).to_bytes(4, "little")
    h[40:44] = crc(bytes(h[:40])).to_bytes(4, "little")
    return bytes(h) + data


S16 = struct.pack("<8h", 1, -2, 3, -4, 8191, -8192, 0, 7)


def test_header_size_matches_c():
    assert lc.HDR_LEN == 44


def test_roundtrip_with_text_around():
    buf = b"slora dump\r\ndump: bytes=16\r\n" + make_frame(S16, 4) + b"\r\ndump: end\r\nuart:~$ "
    f = lc.parse_frame(buf)
    assert (f.samples, f.rate_hz, f.freq_khz, f.gain, f.fmt) == (4, 4000000, 2425000, 8, "s16")
    assert f.data == S16 and f.gaps == 0 and f.first_gap is None
    assert f.offset == buf.find(b"LCAP")
    assert lc.to_cs16(f) == S16


def test_negative_gain_and_gap_fields():
    f = lc.parse_frame(make_frame(S16, 4, gain=-1, gaps=3, first_gap=2))
    assert f.gain == -1 and f.gaps == 3 and f.first_gap == 2 and f.flags == 1


def test_s8_expands_to_cs16():
    data = struct.pack("<4b", 1, -2, 127, -128)
    f = lc.parse_frame(make_frame(data, 2, fmt=1, rate=2000000))
    assert f.fmt == "s8" and f.rate_hz == 2000000
    assert struct.unpack("<4h", lc.to_cs16(f)) == (64, -128, 127 * 64, -128 * 64)


def test_incomplete_until_whole():
    frame = make_frame(S16, 4)
    for n in (3, 4, 20, 43, 44, 50, len(frame) - 1):
        assert lc.parse_frame(frame[:n]) is None
    assert lc.parse_frame(frame) is not None


def test_magic_in_text_is_skipped():
    buf = b"noise LCAP not a header at all\r\n" + b"LCAP" + bytes(40) + make_frame(S16, 4)
    f = lc.parse_frame(buf)
    assert f is not None and f.data == S16


def test_data_that_holds_the_magic():
    data = b"LCAP" + bytes(12)
    f = lc.parse_frame(b"x" + make_frame(data, 4))
    assert f.data == data


def test_bad_header_crc_is_not_a_frame():
    frame = bytearray(make_frame(S16, 4))
    frame[12] ^= 1
    assert lc.parse_frame(bytes(frame)) is None


def test_bad_data_crc_raises():
    frame = bytearray(make_frame(S16, 4))
    frame[-1] ^= 0x10
    with pytest.raises(lc.ToolError, match="CRC"):
        lc.parse_frame(bytes(frame))


def test_version_and_length_checks():
    with pytest.raises(lc.ToolError, match="version"):
        lc.parse_frame(make_frame(S16, 4, version=2))
    with pytest.raises(lc.ToolError, match="bytes for"):
        lc.parse_frame(make_frame(S16, 5))
    with pytest.raises(lc.ToolError, match="format"):
        lc.parse_frame(make_frame(S16, 4, fmt=2))


def test_bytearray_input():
    f = lc.parse_frame(bytearray(b"hi" + make_frame(S16, 4)))
    assert f.samples == 4


def test_write_capture(tmp_path):
    f = lc.parse_frame(make_frame(S16, 4))
    base = str(tmp_path / "cap")
    path = lc.write_capture(base, f, {"x": 1})
    assert open(path, "rb").read() == S16
    meta = json.load(open(base + ".json"))
    assert meta == {"x": 1, "cs16": "cap.cs16"}


def test_sync_byte():
    assert lc.sync_byte(0x1424) == 0x12
    assert lc.sync_byte(0x3444) == 0x34


def test_parse_kv():
    lines = ["sx: ready=1 f_khz=2425000 sync=0x1424 pwr_dbm=-18", "rx: fmt=s16 gain=-1",
             "cap: crc=0x00a1b2c3 mean_dbfs=-31.5"]
    assert lc.parse_kv(lines, "sx:") == {"ready": 1, "f_khz": 2425000, "sync": 0x1424,
                                         "pwr_dbm": -18}
    assert lc.parse_kv(lines, "rx:") == {"fmt": "s16", "gain": -1}
    assert lc.parse_kv(lines, "cap:") == {"crc": 0xA1B2C3, "mean_dbfs": "-31.5"}


def test_mhz_arg_and_khz():
    assert lc.mhz_arg("2425") == "2425" and lc.mhz_arg(2425.5) == "2425.5"
    assert lc.mhz_arg("2400.0") == "2400"
    assert lc.khz("2425.5") == 2425500


# ---- The shell, against a fake port ----

PROMPT = "uart:~$ "


class FakeShell:
    """Echoes what it is sent, answers lines from a table, and wraps long echoes like a terminal."""

    def __init__(self, answers, echo=True):
        self.answers = answers
        self.echo = echo
        self.rx = b""
        self.tx = b""
        self.lines = []

    def write(self, data):
        self.tx += data
        while b"\r" in self.tx:
            line, self.tx = self.tx.split(b"\r", 1)
            text = line.decode()
            self.lines.append(text)
            out = (text if self.echo else "") + "\r\n"
            if text:
                out += self.answers.get(text, "")
            self.rx += (out + PROMPT).encode()

    def read(self, n):
        out, self.rx = self.rx[:n], self.rx[n:]
        return out

    @property
    def in_waiting(self):
        return len(self.rx)

    def reset_input_buffer(self):
        self.rx = b""


SX = "sx: ready=1 f_khz=2425000 bw=812 sf=7 cr=1 implicit=0 len=0 crc=1 iq=0 sync=0x1424 " \
     "pre=12 pwr_dbm=-18\r\n"
RX = "rx: up=1 centre_khz=2425000 lo_khz=2421000 gain=8 gain_max=30 fmt=s16 rate=4000000 " \
     "cap_bytes=1572864\r\n"


def args(*extra):
    return lc.build_parser().parse_args(["cap", "--ms", "20", *extra])


def test_command_checks_echo_and_returns_output():
    port = FakeShell({"slora show": SX + RX})
    sh = lc.Shell(port)
    out = sh.command("slora show")
    assert out[0].startswith("sx: ready=1") and out[1].startswith("rx: up=1")
    assert len(out) == 2 and port.lines == ["slora show"]


class Lossy(FakeShell):
    """Loses the first line sent (a character eaten: no matching echo)."""

    def __init__(self, answers):
        super().__init__(answers)
        self.dropped = False

    def write(self, data):
        if not self.dropped and data.startswith(b"slora"):
            self.dropped = True
            data = data.replace(b"slora", b"slor", 1)
        super().write(data)


def test_command_resyncs_and_retries_once_after_a_mangled_echo():
    port = Lossy({"slora show": SX + RX})
    sh = lc.Shell(port)
    out = sh.command("slora show", timeout=0.3)
    assert out[0].startswith("sx: ready=1")
    assert port.lines.count("slora show") == 1 and "" in port.lines


def test_command_never_repeats_a_transmitting_line():
    port = Lossy({})
    sh = lc.Shell(port)
    sh.verified = True
    with pytest.raises(lc.ToolError):
        sh.command("slora sx sendn 5 16 50", timeout=0.3)
    assert [ln for ln in port.lines if "sendn" in ln] == ["slor sx sendn 5 16 50"]


def test_command_echo_missing_times_out():
    sh = lc.Shell(FakeShell({}, echo=False))
    with pytest.raises(lc.ToolError, match="no prompt"):
        sh.command("slora show", timeout=0.3)


def test_command_long_line_wrapped_echo():
    class Wrap(FakeShell):
        def write(self, data):
            super().write(data)
            self.rx = self.rx.replace(b"slora sx send ", b"slora sx\x1b[1D send\r\n ")
    port = Wrap({})
    sh = lc.Shell(port)
    sh.verified = True
    assert sh.command("slora sx send aabb") == []


def test_command_rejects_long_or_multiline():
    sh = lc.Shell(FakeShell({}))
    with pytest.raises(lc.ToolError, match="short"):
        sh.command("x" * 300)
    with pytest.raises(lc.ToolError, match="short"):
        sh.command("a\rb")


@pytest.mark.parametrize("line", ["slora sx send 00", "slora sx sendn 3 16 100",
                                  "slora cap 20 send 00", "lora send 00"])
def test_transmit_refused_before_readback(line):
    port = FakeShell({})
    sh = lc.Shell(port)
    with pytest.raises(lc.ToolError, match="read back"):
        sh.command(line)
    assert port.lines == []


@pytest.mark.parametrize("line", ["slora show", "slora sx 2425 812 7 1", "slora sx ext 0 0 1 0 0x1424",
                                  "slora cap 20", "slora tune 2425"])
def test_non_transmitting_lines_pass(line):
    sh = lc.Shell(FakeShell({}))
    assert sh.command(line) == []


def test_configure_sx_reads_back_and_enables_sending():
    port = FakeShell({"slora show": SX})
    sh = lc.Shell(port)
    a = args("--sx", "2425", "812", "7", "1")
    got = lc.configure_sx(sh, a)
    assert got["sf"] == 7 and sh.verified
    assert port.lines == ["slora sx 2425 812 7 1", "slora sx ext 0 0 1 0 0x1424", "slora show"]
    assert sh.command("slora sx send 00") == []


@pytest.mark.parametrize("extra,field", [(["--sx", "2425", "812", "8", "1"], "sf"),
                                         (["--sx", "2426", "812", "7", "1"], "f_khz"),
                                         (["--sx", "2425", "812", "7", "1", "--no-crc"], "crc"),
                                         (["--sx", "2425", "812", "7", "1", "--iq-inv"], "iq"),
                                         (["--sx", "2425", "812", "7", "1", "--implicit", "5"],
                                          "implicit"),
                                         (["--sx", "2425", "812", "7", "1", "--sync", "0x3444"],
                                          "sync")])
def test_configure_sx_mismatch_aborts_and_blocks_sending(extra, field):
    port = FakeShell({"slora show": SX})
    sh = lc.Shell(port)
    with pytest.raises(lc.ToolError, match=field):
        lc.configure_sx(sh, args(*extra))
    assert not sh.verified
    with pytest.raises(lc.ToolError, match="read back"):
        sh.command("slora sx send 00")


def test_power_above_limit_aborts():
    port = FakeShell({"slora show": SX.replace("pwr_dbm=-18", "pwr_dbm=3")})
    sh = lc.Shell(port)
    with pytest.raises(lc.ToolError, match="max-power"):
        lc.configure_sx(sh, args("--sx", "2425", "812", "7", "1"))
    assert not sh.verified
    sh2 = lc.Shell(FakeShell({"slora show": SX.replace("pwr_dbm=-18", "pwr_dbm=3")}))
    a = lc.build_parser().parse_args(["--max-power", "3", "cap", "--ms", "1", "--sx", "2425",
                                      "812", "7", "1"])
    lc.configure_sx(sh2, a)
    assert sh2.verified


def test_configure_rx_checks_clamped_gain():
    port = FakeShell({"slora show": RX})
    sh = lc.Shell(port)
    got = lc.configure_rx(sh, args("--tune", "2425", "--gain", "8", "--rate", "4"))
    assert got["gain"] == 8
    with pytest.raises(lc.ToolError, match="gain"):
        lc.configure_rx(sh, args("--tune", "2425", "--gain", "5"))
    with pytest.raises(lc.ToolError, match="centre_khz"):
        lc.configure_rx(sh, args("--tune", "2426"))


def test_fetch_dump_reads_frame_then_prompt():
    frame = make_frame(S16, 4)

    class Port(FakeShell):
        def write(self, data):
            self.lines.append(data.decode().strip())
            self.rx += b"slora dump\r\ndump: bytes=16\r\n" + frame + b"\r\ndump: end\r\n" + \
                PROMPT.encode()

    sh = lc.Shell(Port({}))
    f = sh.fetch_dump(timeout=2)
    assert f.data == S16
    assert sh.ser.rx == b""


def test_fetch_dump_echo_missing():
    class Port(FakeShell):
        def write(self, data):
            self.rx += make_frame(S16, 4) + PROMPT.encode()

    with pytest.raises(lc.ToolError, match="echo"):
        lc.Shell(Port({})).fetch_dump(timeout=2)


def test_fetch_dump_times_out_on_truncated_frame():
    class Port(FakeShell):
        def write(self, data):
            self.rx += b"slora dump\r\n" + make_frame(S16, 4)[:30]

    with pytest.raises(lc.ToolError, match="no complete"):
        lc.Shell(Port({})).fetch_dump(timeout=0.3)


def test_run_refuses_transmitting_lines():
    a = lc.build_parser().parse_args(["run", "slora sx send 00"])
    with pytest.raises(lc.ToolError, match="does not send"):
        lc.cmd_run(lc.Shell(FakeShell({})), a)


# ---- Two boards: the T3-S3 sends, the DevKitC records, the C5 switches ----

CAP_REPORT = (
    "cap: running\r\n"
    "cap: samples=4 fmt=s16 rate=4000000 us=1 gaps=0 lost=0 first_gap=-1 lapped=0 bad=0\r\n"
    "cap: ring_ret=0 status=0 runs=1 units=1 abandoned=0 lost_pairs=0 late_max=0 cycles_x100=1\r\n"
    "cap: peak=5 of 8192 mean_dbfs=-40.0 centre_khz=2425000 gain=8\r\n"
    "cap: crc=0x%08x bytes=16 ret=0\r\n" % crc(S16))
SEND_OK = "send: len=2 airtime_ms=9 ret=0\r\n"


class Recorder(FakeShell):
    """A FakeShell that logs (name, line) into a list shared by the boards, and dumps a frame."""

    def __init__(self, name, events, answers, frame=None):
        super().__init__(answers)
        self.name, self.events, self.frame = name, events, frame

    def write(self, data):
        n = len(self.lines)
        if self.frame is not None and data.strip() == b"slora dump":
            self.lines.append("slora dump")
            self.rx = b"slora dump\r\ndump: bytes=16\r\n" + self.frame + b"\r\ndump: end\r\n" + \
                PROMPT.encode()
        else:
            super().write(data)
        for line in self.lines[n:]:
            self.events.append((self.name, line))


class Repl:
    """The C5's MicroPython REPL: echoes, answers print() of rfswitch calls."""

    def __init__(self, path=(6, 5)):
        self.path, self.rx, self.lines = path, b"", []

    def write(self, data):
        if data == b"\r\n":
            self.lines.append("")
            self.rx += b">>> "
            return
        for line in data.decode().replace("\x03", "").split("\r\n"):
            if not line:
                continue
            self.lines.append(line)
            self.rx += (line + "\r\n").encode()
            if line.startswith("print"):
                self.rx += b"PATH %s\r\n" % str(self.path).encode()
            self.rx += b">>> "

    def read(self, n):
        out, self.rx = self.rx[:n], self.rx[n:]
        return out

    @property
    def in_waiting(self):
        return len(self.rx)

    def reset_input_buffer(self):
        self.rx = b""


def two_boards(events, send=SEND_OK, sx=SX):
    tx = Recorder("tx", events, {"slora show": sx, "slora sx send 0102": send})
    rx = Recorder("rx", events, {"slora show": RX, "slora cap 60": CAP_REPORT},
                  frame=make_frame(S16, 4))
    return lc.Shell(tx), lc.Shell(rx)


def two_args(tmp_path, *extra):
    return lc.build_parser().parse_args(
        ["--tx-port", "T", "--rx-port", "R", "--tx-delay", "0", "cap", "--ms", "60", "--sx", "2425",
         "812", "7", "1", "--hex", "0102", "--tune", "2425", "--gain", "8",
         "--out", str(tmp_path / "two"), *extra])


def test_two_board_cap_arms_the_receiver_before_the_send(tmp_path, capsys):
    events = []
    tx, rx = two_boards(events)
    a = two_args(tmp_path)
    assert lc.two_board(a)
    assert lc.cmd_cap_two(tx, rx, a) == 0
    names = [e for e in events if e[1].startswith(("slora cap", "slora sx send", "slora dump"))]
    assert names == [("rx", "slora cap 60"), ("tx", "slora sx send 0102"), ("rx", "slora dump")]
    # The SX1280 was read back before the send, the receiver never got a send.
    assert ("tx", "slora show") in events[:events.index(("tx", "slora sx send 0102"))]
    assert not any(" send" in line for line in rx.ser.lines)
    assert a.rate == 4 and ("rx", "slora fmt s16 4") in events
    meta = json.load(open(str(tmp_path / "two.json")))
    assert meta["two_board"] and meta["sx"]["sf"] == 7 and meta["frame"]["samples"] == 4
    assert open(str(tmp_path / "two.cs16"), "rb").read() == S16


def test_two_board_cap_needs_hex_and_sx(tmp_path):
    tx, rx = two_boards([])
    a = lc.build_parser().parse_args(["--tx-port", "T", "--rx-port", "R", "cap", "--ms", "20"])
    with pytest.raises(lc.ToolError, match="--sx and --hex"):
        lc.cmd_cap_two(tx, rx, a)
    assert tx.ser.lines == [] and rx.ser.lines == []


def test_two_board_power_guard_blocks_the_send(tmp_path):
    events = []
    tx, rx = two_boards(events, sx=SX.replace("pwr_dbm=-18", "pwr_dbm=3"))
    with pytest.raises(lc.ToolError, match="max-power"):
        lc.cmd_cap_two(tx, rx, two_args(tmp_path))
    assert not any(e[1].startswith(("slora sx send", "slora cap")) for e in events)


def test_two_board_readback_mismatch_blocks_the_send(tmp_path):
    events = []
    tx, rx = two_boards(events, sx=SX.replace("sf=7", "sf=8"))
    with pytest.raises(lc.ToolError, match="sf"):
        lc.cmd_cap_two(tx, rx, two_args(tmp_path))
    assert not any(e[1].startswith(("slora sx send", "slora cap")) for e in events)


def test_two_board_failed_send_is_an_error(tmp_path):
    tx, rx = two_boards([], send="send failed: -5\r\nsend: len=2 airtime_ms=9 ret=-5\r\n")
    with pytest.raises(lc.ToolError, match="send failed"):
        lc.cmd_cap_two(tx, rx, two_args(tmp_path))


def test_two_board_short_capture_is_refused_before_any_send(tmp_path, capsys):
    events = []
    tx, rx = two_boards(events)
    a = two_args(tmp_path)
    a.ms = 20  # airtime of SF7 BW812 plus the 20 ms margin does not fit
    assert lc.cmd_cap_two(tx, rx, a, switch=Repl()) == 2
    assert events == []
    assert "refusing" in capsys.readouterr().err


def test_airtime_ms_matches_the_reference_formula():
    a = lc.build_parser().parse_args(["cap", "--ms", "1", "--sx", "2425", "812", "7", "1",
                                      "--hex", "0102"])
    lr = lc.load_ref()
    p = lr.Params(sf=7, bw=812500.0, cr=1, explicit=True, crc=True, preamble=12)
    assert lc.airtime_ms(a, 2) == pytest.approx(lr.time_on_air(2, p) * 1000.0)
    a12 = lc.build_parser().parse_args(["cap", "--ms", "1", "--sx", "2425", "203", "12", "1"])
    assert lc.airtime_ms(a12, 2) > 100 * lc.airtime_ms(a, 2)


def test_two_board_waits_for_the_receiver_before_sending(tmp_path):
    events = []
    tx, rx = two_boards(events)
    rx.ser.answers["slora cap 60"] = CAP_REPORT.replace("cap: running\r\n", "")
    with pytest.raises(lc.ToolError, match="cap: running"):
        lc.cmd_cap_two(tx, rx, two_args(tmp_path))  # waits 5 s
    assert not any(e[1].startswith("slora sx send") for e in events)


def test_two_board_with_the_switch_selects_first(tmp_path):
    events = []
    tx, rx = two_boards(events)
    repl = Repl()
    assert lc.cmd_cap_two(tx, rx, two_args(tmp_path), switch=repl) == 0
    assert repl.lines[:2] == ["", "import rfswitch"]
    assert 'rfswitch.select(dut="lora", load=5)' in repl.lines[2]
    assert "rfswitch.path()" in repl.lines[3]
    assert json.load(open(str(tmp_path / "two.json")))["switch"] == [6, 5]


def test_switch_wrong_path_stops_before_any_command(tmp_path):
    events = []
    tx, rx = two_boards(events)
    with pytest.raises(lc.ToolError, match="RF switch path"):
        lc.cmd_cap_two(tx, rx, two_args(tmp_path), switch=Repl(path=(6, 4)))
    assert events == []


def test_switch_asks_with_a_bare_cr_and_no_ctrl_c_when_the_prompt_answers():
    repl = Repl()
    lc.select_switch(repl)
    assert repl.lines[0] == ""
    assert not any("\x03" in str(x) for x in repl.lines)


def test_switch_sends_ctrl_c_only_without_a_prompt():
    class Busy(Repl):
        def __init__(self):
            super().__init__()
            self.ctrl_c = 0

        def write(self, data):
            if data == b"\r\n" and not self.ctrl_c:
                return  # a running program, no prompt
            if data == b"\x03":
                self.ctrl_c += 1
                self.rx += b"KeyboardInterrupt\r\n>>> "
                return
            super().write(data)

    busy = Busy()
    assert lc.select_switch(busy, prompt_wait=0.2) == (6, 5)
    assert busy.ctrl_c == 1


def test_switch_no_prompt_at_all():
    class Dead(Repl):
        def write(self, data):
            self.lines.append(data)

    with pytest.raises(lc.ToolError, match="no prompt"):
        lc.select_switch(Dead(), prompt_wait=0.1, boot_wait=0.2)


def test_switch_without_answer_times_out():
    class Mute(Repl):
        def write(self, data):
            if data == b"\r\n":
                self.rx += b">>> "
            else:
                self.lines.append(data)

    with pytest.raises(lc.ToolError, match="no answer"):
        lc.select_switch(Mute(), timeout=0.3)


def test_two_board_options_need_both_ports():
    a = lc.build_parser().parse_args(["--tx-port", "T", "cap", "--ms", "1"])
    assert lc.two_board(a) and not a.rx_port
    assert not lc.two_board(lc.build_parser().parse_args(["cap", "--ms", "1"]))


def test_single_board_cap_still_works(tmp_path):
    answers = {"slora show": SX + RX, "slora cap 20 send 0102":
               CAP_REPORT + "cap: send triggered=1 at_sample=20000 send_ret=0 len=2 airtime_ms=9\r\n"}
    port = Recorder("one", [], answers, frame=make_frame(S16, 4))
    a = args("--sx", "2425", "812", "7", "1", "--hex", "0102", "--gain", "8", "--rate", "4",
             "--out", str(tmp_path / "one"))
    assert lc.cmd_cap(lc.Shell(port), a) == 0
    assert "slora cap 20 send 0102" in port.lines


# ---- Decode through lora_ref.py ----


def test_decode_a_synthetic_capture(tmp_path):
    np = pytest.importorskip("numpy")
    lr = lc.load_ref()
    p = lr.Params(sf=7, bw=812500.0, cr=1, sync_word=0x12, preamble=12)
    fs = 4e6
    rng = np.random.default_rng(1)
    payload = bytes(range(10))
    sym = int(round(p.N * fs / p.bw))
    # 200 kHz above the stream's centre, which the tool's offset (SX1280 against tune) undoes.
    # iq=0 is the SX1280's "standard" setting, which sends falling chirps here (iq_inverted).
    x = lr.transmit(payload, p.replace(iq_inverted=True), fs, cfo_hz=200000.0, rng=rng, lead=2.0,
                    tail=2.0)
    assert len(x) > 4 * sym
    cs16 = str(tmp_path / "c.cs16")
    lr.write_cs16(cs16, x)
    meta = {"preamble": 12,
            "sx": {"sf": 7, "bw": 812, "cr": 1, "implicit": 0, "len": 0, "crc": 1, "iq": 0,
                   "sync": 0x1424, "f_khz": 2425200},
            "frame": {"rate_hz": 4000000, "freq_khz": 2425000}}
    lines, frames = lc.decode_file(cs16, meta, dc=False, ref=lr)
    assert frames and frames[0].payload == payload and "crc=ok" in lines[0]
    assert "iq_inverted=True" in lines[0]  # first try, not the fallback


def synthetic_meta(iq, f_khz=2425200):
    return {"preamble": 12,
            "sx": {"sf": 7, "bw": 812, "cr": 1, "implicit": 0, "len": 0, "crc": 1, "iq": iq,
                   "sync": 0x1424, "f_khz": f_khz},
            "frame": {"rate_hz": 4000000, "freq_khz": 2425000}}


@pytest.mark.parametrize("iq", [0, 1])
def test_sx1280_iq_setting_is_the_opposite_of_the_modem_flag(tmp_path, iq):
    """SX1280 standard (iq=0) sends falling chirps = modem iq_inverted True; inverted (iq=1) sends
    rising ones = False. The first sense tried decodes, the fallback is not needed."""
    lr = lc.load_ref()
    p = lr.Params(sf=7, bw=812500.0, cr=1, sync_word=0x12, iq_inverted=not iq)
    x = lr.transmit(bytes(range(10)), p, 4e6, cfo_hz=200000.0, lead=2.0, tail=2.0)
    cs16 = str(tmp_path / "c.cs16")
    lr.write_cs16(cs16, x)
    lines, frames = lc.decode_file(cs16, synthetic_meta(iq), dc=False, ref=lr)
    assert frames[0].payload == bytes(range(10))
    assert "iq_inverted=%s" % bool(not iq) in lines[0]


def test_fallback_still_finds_the_other_sense(tmp_path):
    lr = lc.load_ref()
    p = lr.Params(sf=7, bw=812500.0, cr=1, sync_word=0x12, iq_inverted=False)
    x = lr.transmit(bytes(range(10)), p, 4e6, cfo_hz=200000.0, lead=2.0, tail=2.0)
    cs16 = str(tmp_path / "c.cs16")
    lr.write_cs16(cs16, x)
    lines, frames = lc.decode_file(cs16, synthetic_meta(0), dc=False, ref=lr)  # iq=0 says True
    assert frames[0].payload == bytes(range(10)) and "iq_inverted=False" in lines[0]


# ------------------------------------------------------------------------------------------------
# Carrier offset options
# ------------------------------------------------------------------------------------------------


def test_cfo_from_ppm_is_negative_and_proportional():
    assert lc.cfo_from_ppm(0, 2475000) == 0
    assert lc.cfo_from_ppm(52.7, 2475000) == pytest.approx(-130432.5)
    assert lc.cfo_from_ppm(-10, 2000000) == pytest.approx(20000.0)


def test_cfo_options_default_off_and_cfo_wins():
    meta = {"sx": {"f_khz": 2475000}}
    parse = lc.build_parser().parse_args
    a = parse(["decode", "x.json"])
    assert (a.cfo, a.cfo_ppm, a.cfo_search) == (None, 0.0, 0.0) and lc.cfo_arg(a, meta) == 0
    a = parse(["decode", "x.json", "--cfo-ppm", "52.7"])
    assert lc.cfo_arg(a, meta) == pytest.approx(-130432.5)
    a = parse(["decode", "x.json", "--cfo-ppm", "52.7", "--cfo", "-1000", "--cfo-search", "150e3"])
    assert lc.cfo_arg(a, meta) == -1000.0 and a.cfo_search == 150e3
    a = parse(["cap", "--ms", "20", "--cfo", "5"])
    assert a.cfo == 5.0


def narrow_capture(tmp_path, cfo):
    """SF7 at BW 203 kHz with a carrier offset of 130 kHz: beyond the receiver's BW/4."""
    lr = lc.load_ref()
    p = lr.Params(sf=7, bw=203125.0, cr=1, sync_word=0x12, iq_inverted=True)
    x = lr.transmit(bytes(range(0x30, 0x40)), p, 2e6, cfo_hz=cfo, lead=2.0, tail=2.0)
    cs16 = str(tmp_path / "n.cs16")
    lr.write_cs16(cs16, x)
    meta = {"preamble": 12,
            "sx": {"sf": 7, "bw": 203, "cr": 1, "implicit": 0, "len": 0, "crc": 1, "iq": 0,
                   "sync": 0x1424, "f_khz": 2475000},
            "frame": {"rate_hz": 2000000, "freq_khz": 2475000}}
    return lr, cs16, meta


def test_decode_file_with_cfo_prior_and_search(tmp_path):
    lr, cs16, meta = narrow_capture(tmp_path, -130400.0)
    want = bytes(range(0x30, 0x40))
    _, fr = lc.decode_file(cs16, meta, dc=False, ref=lr)
    assert not [f for f in fr if f.crc_ok]  # 130 kHz is beyond BW/4 = 51 kHz
    lines, fr = lc.decode_file(cs16, meta, dc=False, ref=lr, cfo_hz=lc.cfo_from_ppm(52.7, 2475000))
    assert fr[0].payload == want and fr[0].crc_ok and abs(fr[0].cfo_hz + 130400.0) < 300
    assert "iq_inverted=True" in lines[0]
    _, fr = lc.decode_file(cs16, meta, dc=False, ref=lr, cfo_search=150e3)
    assert fr[0].payload == want and fr[0].crc_ok and abs(fr[0].cfo_hz + 130400.0) < 300


# ------------------------------------------------------------------------------------------------
# Real recordings of an SX1280 (T3-S3, -18 dBm, 2475 MHz, 2026-11-24)
# ------------------------------------------------------------------------------------------------

DATA = os.path.join(os.path.dirname(__file__), "data", "lora")
PAYLOAD = bytes(range(0x30, 0x40))
# name, SX1280 BW kHz, SF, ppm prior given (0: none). All CR 4/5, explicit header, CRC on, sync
# word 0x12, preamble 12, standard IQ, 16 byte payload 0x30..0x3f.
REAL = [("sf5_bw812_cr1", 812, 5, 0), ("sf6_bw812_cr1", 812, 6, 0), ("sf7_bw812_cr1", 812, 7, 0),
        ("sf9_bw203_cr1", 203, 9, 52.7), ("sf11_bw812_cr1", 812, 11, 0)]


def load_real(name, bw, sf, tmp_path):
    """The cut recording (int8 pairs in an .npz, cut by hand from the 38 recordings of that day)
    written back as an int16 capture with the tool's metadata."""
    z = np.load(os.path.join(DATA, name + ".npz"))
    cs16 = str(tmp_path / (name + ".cs16"))
    (z["iq"].astype("<i2") * 256).tofile(cs16)
    meta = {"preamble": 12,
            "sx": {"sf": sf, "bw": bw, "cr": 1, "implicit": 0, "len": 0, "crc": 1, "iq": 0,
                   "sync": 0x1424, "f_khz": 2475000},
            "frame": {"rate_hz": int(z["rate_hz"]), "freq_khz": float(z["freq_khz"])}}
    return cs16, meta, str(z["origin"])


@pytest.mark.parametrize("name,bw,sf,ppm", REAL)
def test_real_sx1280_recording_decodes_first_try(tmp_path, name, bw, sf, ppm):
    cs16, meta, origin = load_real(name, bw, sf, tmp_path)
    assert origin == "SX1280 (T3-S3, -18 dBm, 2475 MHz, 2026-11-24)"
    lines, fr = lc.decode_file(cs16, meta, dc=True, cfo_hz=lc.cfo_from_ppm(ppm, 2475000))
    assert len(fr) == 1, lines
    f = fr[0]
    assert f.header_ok and f.crc_ok is True and f.payload == PAYLOAD
    assert (f.header.length, f.header.cr, f.header.crc) == (16, 1, True)
    assert "iq_inverted=True" in lines[0]  # the first sense tried, no fallback
    assert -131500 < f.cfo_hz < -129500  # the S3 sees the SX1280 52.7 ppm low


def test_real_sf9_at_bw203_needs_the_prior_or_the_search(tmp_path):
    cs16, meta, _ = load_real("sf9_bw203_cr1", 203, 9, tmp_path)
    _, fr = lc.decode_file(cs16, meta, dc=True)
    assert not [f for f in fr if f.crc_ok]  # 130 kHz against BW/4 = 51 kHz
    _, fr = lc.decode_file(cs16, meta, dc=True, cfo_search=150e3)
    assert fr[0].crc_ok is True and fr[0].payload == PAYLOAD


def test_real_sf5_sf6_need_the_two_symbols_after_the_sfd(tmp_path):
    lr = lc.load_ref()
    for name, sf in (("sf5_bw812_cr1", 5), ("sf6_bw812_cr1", 6)):
        cs16, meta, _ = load_real(name, 812, sf, tmp_path)
        x = lr.read_iq(cs16, "cs16", fs=meta["frame"]["rate_hz"], dc_removal=True)
        for gap, ok in ((2, True), (0, False), (1, False), (3, False)):
            p = lr.Params(sf=sf, bw=812500.0, cr=1, sync_word=0x12, iq_inverted=True,
                          quirks=lr.Quirks(sf56_sfd_gap=gap))
            fr = lr.Demod(p, meta["frame"]["rate_hz"]).decode(x)
            assert any(f.crc_ok and f.payload == PAYLOAD for f in fr) == ok, (name, gap)


def test_max_power_defaults_to_the_overlay_cap():
    assert lc.build_parser().parse_args(["show"]).max_power == -18


def test_show_and_run_with_two_ports_name_the_options():
    for cmd in (["show"], ["run", "slora show"]):
        a = lc.build_parser().parse_args(["--tx-port", "T", "--rx-port", "R", *cmd])
        with pytest.raises(lc.ToolError, match="--rx-port, --tx-port"):
            lc.pick_port(a)
    a = lc.build_parser().parse_args(["--rx-port", "R", "show"])
    assert lc.pick_port(a) == "R"


# ---- per: the packet error rate of the live receiver ----

def rx_frame_line(n, payload, crc=1, sf=7, cfo=-17000, snr="12.3"):
    return "RX n=%d len=%d crc=%d sf=%d cr=1 cfo=%d snr=%s data=%s" % (
        n, len(payload), crc, sf, cfo, snr, payload.hex())


def test_seq_payload_is_the_sendn_payload():
    # apps/lora/src/main.c cmd_sx_sendn: sys_put_be16(i), then buf[k] = k.
    assert lc.seq_payload(0x0102, 6) == bytes([1, 2, 2, 3, 4, 5])
    assert lc.seq_payload(7, 2) == bytes([0, 7])


def test_parse_rx_frames_reads_the_lines_and_skips_the_rest():
    p = lc.seq_payload(3, 8)
    lines = ["noise", rx_frame_line(0, p, snr="-2.5"), "frames: printed=1 left=0",
             "RX n=1 len=4 crc=1 sf=7 data=00", "RX junk"]
    f = lc.parse_rx_frames(lines)
    assert len(f) == 1  # the one whose length disagrees with its data, and the junk, are dropped
    assert f[0]["payload"] == p and f[0]["crc"] == 1 and f[0]["cfo"] == -17000
    assert f[0]["snr"] == -2.5 and f[0]["sf"] == 7 and f[0]["n"] == 0


def test_parse_kv_reads_the_stats_lines():
    kv = lc.parse_kv(STATS.split("\r\n"), "stats:")
    assert kv["frames"] == 3 and kv["in"] == "int" and kv["cfo_prior"] == -17000
    assert kv["cyc_per_sample_x100"] == 4000 and kv["rt_pct_x10"] == 333 and kv["snr"] == "12.0"


def frames_of(seqs, length=16, **kw):
    return lc.parse_rx_frames([rx_frame_line(i, lc.seq_payload(s, length), **kw)
                               for i, s in enumerate(seqs)])


def test_per_row_counts_each_sequence_once():
    stats = {"cyc_per_sample_x100": 4250, "rt_pct_x10": 531, "gaps": 0}
    fr = frames_of([0, 1, 1, 3, 9], cfo=-17000)  # a duplicate, and one that was never sent
    r = lc.per_row(7, 812, 2, 5, fr, stats)
    assert (r["ok"], r["crc_fail"], r["sent"]) == (3, 0, 5)
    assert r["per"] == pytest.approx(0.4)
    assert r["cyc_per_sample"] == 42.5 and r["rt_pct"] == 53.1 and r["cfo_hz"] == -17000
    assert r["snr_db"] == pytest.approx(12.3)


def test_per_row_crc_failures_and_wrong_payloads():
    good = lc.parse_rx_frames([rx_frame_line(0, lc.seq_payload(0, 16)),
                               rx_frame_line(1, lc.seq_payload(1, 16), crc=0)])
    bad = lc.parse_rx_frames([rx_frame_line(2, bytes([0, 2]) + bytes(14))])  # right seq, wrong fill
    r = lc.per_row(7, 812, 2, 4, good + bad, {})
    assert (r["ok"], r["crc_fail"]) == (1, 1) and r["per"] == pytest.approx(0.75)


def test_per_row_nothing_received():
    r = lc.per_row(12, 203, 2, 10, [], {"rt_pct_x10": 12})
    assert r["ok"] == 0 and r["per"] == 1.0 and r["cfo_hz"] is None and r["snr_db"] is None
    assert "-" in lc.format_row(r)


def test_per_row_fixed_payload_counts_matches_up_to_sent():
    fixed = bytes(range(16))
    fr = lc.parse_rx_frames([rx_frame_line(i, fixed) for i in range(4)])
    r = lc.per_row(7, 812, 2, 3, fr, {}, fixed=fixed)
    assert r["ok"] == 3 and r["per"] == 0.0


def test_rx_start_line_follows_the_sender_settings():
    a = lc.build_parser().parse_args(["per", "--sf", "7", "--bw", "812"])
    assert lc.rx_start_line(7, 812, 2, a, 1) == \
        "slora rx start 7 812 1 --fs 2 --gain auto --sync 0x12 --inv 1"
    a = lc.build_parser().parse_args(["per", "--matrix", "--cfo", "-17000.4", "--phy-gain", "4000",
                                      "--iq-inv", "--sync", "0x3444"])
    assert lc.rx_start_line(12, 203, 4, a) == \
        "slora rx start 12 203 --fs 4 --gain 4000 --cfo -17000 --sync 0x34 --inv 0"


def test_matrix_is_the_reduced_one():
    assert len(lc.MATRIX) == 18 and (6, 812) in lc.MATRIX and (11, 812) in lc.MATRIX
    assert {sf for sf, _ in lc.MATRIX} == {5, 6, 7, 9, 11, 12}
    assert lc.default_fs(812) == 2 and lc.default_fs(1625) == 4


def test_format_and_csv(tmp_path):
    r = lc.per_row(7, 812, 2, 5, frames_of([0, 1, 2]), {"cyc_per_sample_x100": 5000,
                                                         "rt_pct_x10": 400, "overrun": 2})
    assert "40.0%" in lc.format_row(r) and "PER" in lc.format_row(None, header=True)
    path = tmp_path / "per.csv"
    lc.write_csv(str(path), [r])
    rows = list(__import__("csv").DictReader(open(path)))
    assert rows[0]["sf"] == "7" and rows[0]["ok"] == "3" and rows[0]["overrun"] == "2"
    assert rows[0]["gaps"] == "" and float(rows[0]["per"]) == pytest.approx(0.4)


STATS = ("stats: running=1 sf=7 bw_hz=812500 fs=2000000 gain_q8=3100 mem=19534 in=int cfo_prior=-17000\r\n"
         "stats: frames=3 ok=3 crc_fail=0 bad_header=1 bad_sync=0 too_long=0 overrun=0 q_drop=0\r\n"
         "stats: gaps=0 lost=0 lapped=0 ring_runs=1 ring_abandoned=0 ring_lost_pairs=0 "
         "ring_late_max=0 ring_ended=0 err=0\r\n"
         "stats: cfo=-17010 snr=12.0 rms_in=100.2 samples=800000 cyc_per_sample_x100=4000 "
         "rt_pct_x10=333\r\n")


def per_boards(events, nframes=3, sf=7):
    sx = SX.replace("f_khz=2425000", "f_khz=2450000")
    frames = "".join(rx_frame_line(i, lc.seq_payload(i, 16)) + "\r\n" for i in range(nframes))
    tx = Recorder("tx", events, {
        "slora show": sx,
        "slora sx sendn 3 16 5": "sendn: sent=3 of 3 len=16 airtime_ms=9 ret=0\r\n"})
    rx = Recorder("rx", events, {
        "slora rx start 7 812 1 --fs 2 --gain auto --sync 0x12 --inv 1":
            "rx: running sf=7 bw_hz=812500 fs=2000000 gain_q8=3100 auto=1\r\n",
        "slora frames 8": frames + "frames: printed=%d left=0\r\n" % nframes,
        "slora stats": STATS})
    return lc.Shell(tx), lc.Shell(rx)


def per_args(*extra):
    return lc.build_parser().parse_args(["per", "--sf", "7", "--bw", "812", "--n", "3", "--gap",
                                         "5", *extra])


def test_cmd_per_arms_the_receiver_before_the_send(monkeypatch, tmp_path, capsys):
    monkeypatch.setattr(lc.time, "sleep", lambda s: None)
    events = []
    tx, rx = per_boards(events)
    path = tmp_path / "one.csv"
    assert lc.cmd_per(tx, rx, per_args("--csv", str(path))) == 0
    names = [e for e in events if e[1].startswith(("slora rx", "slora sx sendn", "slora frames",
                                                    "slora stats"))]
    assert names[0] == ("rx", "slora rx stop") and names[1][1].startswith("slora rx start 7 812")
    assert names[2] == ("tx", "slora sx sendn 3 16 5")
    assert [e[1] for e in names[3:]] == ["slora frames 8", "slora stats", "slora rx stop", "slora stats"]
    # The SX1280 was read back before the first send, and the S3 was tuned to it.
    assert ("tx", "slora show") in events[:events.index(("tx", "slora sx sendn 3 16 5"))]
    assert ("rx", "slora tune 2450 8") in events
    out = capsys.readouterr().out
    assert " 0.0%" in out and "-17000" in out and "40.0" in out
    assert open(path).read().splitlines()[1].startswith("7,812,2,3,3,0,0.0,-17000")


def test_cmd_per_reports_lost_frames(monkeypatch, capsys):
    monkeypatch.setattr(lc.time, "sleep", lambda s: None)
    tx, rx = per_boards([], nframes=2)
    assert lc.cmd_per(tx, rx, per_args()) == 0
    assert " 33.3%" in capsys.readouterr().out


def test_cmd_per_refuses_a_receiver_that_did_not_start(monkeypatch):
    monkeypatch.setattr(lc.time, "sleep", lambda s: None)
    events = []
    tx, rx = per_boards(events)
    rx.ser.answers["slora rx start 7 812 1 --fs 2 --gain auto --sync 0x12 --inv 1"] = \
        "rx failed to start: -116\r\n"
    with pytest.raises(lc.ToolError, match="did not start"):
        lc.cmd_per(tx, rx, per_args())
    assert not any(e[1].startswith("slora sx sendn") for e in events)


def test_cmd_per_needs_a_configuration_and_a_queue_that_holds_n(monkeypatch):
    tx, rx = per_boards([])
    with pytest.raises(lc.ToolError, match="--sf and --bw"):
        lc.cmd_per(tx, rx, lc.build_parser().parse_args(["per"]))
    with pytest.raises(lc.ToolError, match="queue"):
        lc.cmd_per(tx, rx, per_args("--n", "500"))


def test_per_needs_both_ports(capsys):
    assert lc.main(["--tx-port", "T", "per", "--sf", "7", "--bw", "812"]) == 1
    assert "--tx-port and --rx-port" in capsys.readouterr().err
