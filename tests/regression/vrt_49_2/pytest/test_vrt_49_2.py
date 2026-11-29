# SPDX-License-Identifier: GPL-3.0-or-later
"""
Regression test of the half duplex VITA 49.2 image over Ethernet. The ESP32-S31 CoreBoard runs apps/vrt_49_2
(the image is built from there, unmodified) and the PC talks to it over the Ethernet cable: it receives with
vrt_udp, transmits with vrt_tx and with the SoapySDR module's TX stream (soapy_tx), runs the one-socket
receive/transmit/receive cycles of tools/hdx_cycle.py, tries a second host on the board, and drives the module's
one device with a receive and a transmit stream (soapy_hdx, SoapySDRUtil --probe). The board's UART is its
console: the test resets it, runs `tx init`, and at the end reads what the board counted.

RF is off, always. The test never types `tx arm`, never passes --rf to vrt_tx and never sets tx_rf for
the module: the DAC plays and the chain stays off. (Console.send() and run_tool() refuse such a thing.)

What is asserted:

- receive: vrt_udp at 20 MS/s for 30 s: within the margin below (lost packets, kernel drops, restarts, lost samples),
  the board counts no MAC underflows;
- vrt_tx at 20 MS/s for 30 s: within the margin (underruns, resyncs, late and lost words), no starved packets, no
  send errors;
- the module's CS8 stream at 20 MS/s for 20 s: within the margin (the module's underrun, resync, late and lost
  words sensors), one END_BURST, nothing clipped;
- the margin of these three long runs (MARGIN_EVENTS, MARGIN_PPM): a desktop PC has now and then one late packet
  mid-run at 20 MS/s, which the board cannot help. A run passes with at most MARGIN_EVENTS loss events (underruns
  and resyncs each, for the receive run lost packets, kernel drops and restarts together) and at most MARGIN_PPM
  parts per million of its words (samples) lost or late. The measured values are logged on every run and go to
  margins.txt in the test's build directory; a run over the margin fails with them. What the board verified is
  not within a margin: its bank read back has 0 wrong words in every session;
- 5 short bursts (4096 samples each, `-n 4096 -b 5`): 5 END_BURST events;
- a deactivation right after the last write (`-Q -D`): everything is played, nothing is "queued and
  not played";
- 3 bursts that end in a partial packet (`-n 100001 -b 3`): 3 END_BURST events;
- one socket receive, transmit, receive again, 5 cycles (hdx_cycle.py): the stream comes back every time, the
  packet count never jumps, nothing arrives during the run;
- busy both ways: while one host receives, another host's vrt_tx is refused (exit 3) and the receive stream (14 s)
  is within the same margin; while one host's vrt_tx runs, another host's vrt_udp is refused (VRTB, exit 3) and the run goes on;
- the module's probe: "Channels: 1 Rx, 1 Tx" and the half duplex image's hardware key; soapy_hdx: the transmit
  stream pauses the receive stream (0 samples meanwhile) and it resumes, flagged END_BURST, in both orders, with
  0 receive errors, and the two streams of one device activated at once, in either order, both succeed (-X);
- on the board: `tx init` ends with its canary PASS, each session ends with "parse errors none" (and, in the runs
  above, no underruns), `vrt check` says 0 words changed, no stray run end, `tx net` says "RF off, not armed"
  and no run was cut.

At 40 MS/s the board and the PC are marginal (doc/dev/txs.md, "Measured on the board"): the runs of vrt_udp
(receive), vrt_tx and the module (CS8 and CF32) are made and their results logged, not asserted.

Needs the hardware map entry of the CoreBoard (tests/regression/hardware-map.yaml, with the fixture
vrt_49_2), its UART on the PC and its Ethernet port on a cable to the PC. What belongs to the desk
and not to the repository comes from the environment, and only from there: VRT_49_2_ADDR (the
board's IPv6 link-local address) and VRT_49_2_IFACE (the PC's interface), VRT_49_2_TOOLS (a
directory with vrt_udp, vrt_tx, soapy_tx and soapy_hdx, and SoapySDRUtil if it is not on the PATH) and
VRT_49_2_MODULE (the directory with libEsdrSupport.so), built in one shell with one libc
(doc/dev/testing.md). Not `--fixture` on twister's command line: it tags every entry of the map, and
twister then picks the first one of the platform.
"""
import logging
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

import pytest
import serial

logger = logging.getLogger(__name__)

PAUSE_S = 5  # between two runs: the board prints its report and forgets the subscriber
# What the three long runs (receive 30 s, vrt_tx 30 s, the module's CS8 20 s, all at 20 MS/s) may lose on a desktop PC
# (Board.margin()): loss events, and parts per million of the words (samples) lost or late.
MARGIN_EVENTS = 2
MARGIN_PPM = 10
ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
# Anything that could put RF on the air: refused whoever asks (a console command, an argument of a host tool): --rf,
# tx_rf, the word rf by itself, `tx arm` (also after blanks).
RF_WORDS = re.compile(r"--rf\b|tx_rf|\brf\b|^\s*tx\s+arm\b", re.I)
HDX_CYCLE = Path(__file__).resolve().parents[4] / "apps" / "vrt_49_2" / "tools" / "hdx_cycle.py"
UDP_SUMMARY = re.compile(r"^vrt_udp: (\d+) packets, (\d+) samples; lost on the network: (\d+) packets / (\d+) samples; "
                         r"dropped by the board: (\d+) packets / (\d+) samples; restarts: (\d+); kernel drops: (\d+)",
                         re.M)


def env_or(name: str, default: str | None = None) -> str | None:
    return os.environ.get(name) or default


def refuse_rf(args: list[str]) -> None:
    """Fails when an argument of a host tool could put RF on the air. The program and script paths (absolute) are
    not looked at: a directory called rf on the desk is no command."""
    assert not any(RF_WORDS.search(a) for a in args if not a.startswith("/")), f"RF is off in this test: {args}"


class Board:
    """The board's console, the host tools and where to find the board: what the tests share."""

    def __init__(self, port: str, address: str, iface: str, tools: Path, module: Path):
        self.address = address
        self.iface = iface
        self.tools = tools
        self.module = module
        self.text = ""
        self.init_text = ""
        self.out_dir = Path(".")
        self._lock = threading.Lock()
        self._stop = False
        ser = serial.Serial()
        ser.port = port
        ser.baudrate = 115200
        ser.timeout = 0.1
        # DTR and RTS drive the CoreBoard's boot and reset lines: leave them low when opening
        ser.dtr = False
        ser.rts = False
        ser.open()
        self.ser = ser
        self._thread = threading.Thread(target=self._read, daemon=True)
        self._thread.start()

    def _read(self) -> None:
        while not self._stop:
            try:
                data = self.ser.read(4096)
            except serial.SerialException:
                return
            if data:
                chunk = ANSI.sub("", data.decode(errors="replace")).replace("\r", "")
                with self._lock:
                    self.text += chunk

    def close(self) -> None:
        self._stop = True
        self._thread.join(timeout=2)
        self.ser.close()

    def reset(self) -> None:
        self.ser.rts = True
        time.sleep(0.2)
        self.ser.rts = False

    def send(self, command: str) -> None:
        assert not RF_WORDS.search(command), f"RF is off in this test: {command!r}"
        self.ser.write((command + "\r").encode())

    def mark(self) -> int:
        with self._lock:
            return len(self.text)

    def since(self, mark: int) -> str:
        with self._lock:
            return self.text[mark:]

    def wait_for(self, pattern: str, mark: int, timeout: float, count: int = 1) -> list[re.Match]:
        """Waits for count matches of a regex in the console text after mark; fails on the timeout."""
        deadline = time.monotonic() + timeout
        while True:
            found = list(re.finditer(pattern, self.since(mark), re.M))
            if len(found) >= count:
                return found
            if time.monotonic() > deadline:
                pytest.fail(f"console: {count} x /{pattern}/ not seen in {timeout:.0f} s; got {len(found)}; "
                            f"the console since then:\n{self.since(mark)[-3000:]}")
            time.sleep(0.1)

    def command(self, command: str, pattern: str, timeout: float = 20) -> str:
        """Types a shell command and returns the console text from it to the first match of pattern."""
        mark = self.mark()
        self.send(command)
        self.wait_for(pattern, mark, timeout)
        return self.since(mark)

    def _env(self, env_extra: dict | None) -> dict:
        env = dict(os.environ)
        env["SOAPY_SDR_PLUGIN_PATH"] = str(self.module)
        env.update(env_extra or {})
        return env

    def run_tool(self, args: list[str], timeout: float, env_extra: dict | None = None) -> tuple[int, str]:
        """Runs a host tool (stdout and stderr together); returns its exit status and output."""
        refuse_rf(args)
        logger.info("run: %s", " ".join(args))
        proc = subprocess.run(args, capture_output=True, text=True, timeout=timeout, env=self._env(env_extra),
                              check=False)
        out = proc.stdout + proc.stderr
        logger.info("exit %d\n%s", proc.returncode, out)
        return proc.returncode, out

    def start_tool(self, args: list[str]) -> subprocess.Popen:
        """Starts a host tool in the background (for the cases with two hosts); see finish_tool()."""
        refuse_rf(args)
        logger.info("start: %s", " ".join(args))
        return subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=self._env(None))

    @staticmethod
    def finish_tool(proc: subprocess.Popen, timeout: float) -> tuple[int, str]:
        try:
            out, _ = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, _ = proc.communicate()
            pytest.fail(f"a tool did not end in {timeout:.0f} s:\n{out[-1500:]}")
        logger.info("exit %d\n%s", proc.returncode, out)
        return proc.returncode, out

    @staticmethod
    def kill_tool(proc: subprocess.Popen) -> None:
        """Ends a tool started by start_tool() that is still running and reaps it (a test that failed in the middle
        must not leave it holding the board for the next one)."""
        if proc.poll() is None:
            proc.kill()
        try:
            proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            logger.info("a killed tool did not end in 10 s")

    def tool_args(self, name: str, *args: str) -> list[str]:
        return [str(self.tools / name), *args]

    def vrt_udp_args(self, rate: int, seconds: int) -> list[str]:
        return self.tool_args("vrt_udp", "-p", "4992", "-r", f"{rate}e6", "-t", str(seconds), "-o", "/dev/null",
                              f"{self.address}%{self.iface}")

    def vrt_udp(self, rate: int, seconds: int) -> tuple[int, str]:
        return self.run_tool(self.vrt_udp_args(rate, seconds), seconds + 60)

    def vrt_tx_args(self, rate: int, seconds: int) -> list[str]:
        return self.tool_args("vrt_tx", "--to", self.address, "--iface", self.iface, "--source", "board",
                              "--fmt", "iq8", "--rate", str(rate), "--seconds", str(seconds))

    def vrt_tx(self, rate: int, seconds: int) -> tuple[int, str]:
        return self.run_tool(self.vrt_tx_args(rate, seconds), seconds + 90)

    def device(self) -> str:
        return f"driver=esdr,vrt={self.address}%{self.iface}"

    def soapy_tx(self, rate: int, extra: list[str], timeout: float = 150) -> tuple[int, str]:
        return self.run_tool(self.tool_args("soapy_tx", self.device(), "-r", f"{rate}e6", *extra), timeout)

    def soapy_hdx(self, extra: list[str], timeout: float = 120) -> tuple[int, str]:
        return self.run_tool(self.tool_args("soapy_hdx", self.device(), "-r", "20e6", *extra), timeout)

    def probe(self) -> tuple[int, str]:
        util = self.tools / "SoapySDRUtil"
        exe = str(util) if util.is_file() else (shutil.which("SoapySDRUtil") or "SoapySDRUtil")
        return self.run_tool([exe, f"--probe={self.device()}"], 60)

    def sessions_done(self, mark: int, sessions: int, timeout: float = 20) -> list[re.Match]:
        """The board's end-of-run report of each session since mark: all with "parse errors none", and the bank
        it read back (when it did) with 0 wrong words (no margin for that)."""
        lines = self.wait_for(r"^.*tx done: packets taken .*$", mark, timeout, sessions)
        for m in lines:
            assert re.search(r"parse errors none$", m.group(0)), f"board: parse errors: {m.group(0)}"
        for m in re.finditer(r"tx done: bank read back \d+ words, \d+ zero, (\d+) wrong", self.since(mark)):
            assert m.group(1) == "0", f"board: {m.group(0)}"
        return lines

    def board_underruns(self, mark: int) -> int:
        """The most underruns the board counted in a session since mark."""
        found = [int(m.group(1)) for m in re.finditer(r"tx done: zeroed \d+ words, underruns (\d+)", self.since(mark))]
        return max(found, default=0)

    def margin(self, name: str, events: int, detail: dict, bad_words: int, total_words: int) -> None:
        """A long run's loss against the margin: logged every run (and appended to margins.txt in the build
        directory), a failure with the numbers when over."""
        ppm = bad_words * 1e6 / max(total_words, 1)
        line = (f"{name}: loss events {events} (at most {MARGIN_EVENTS}; {detail}), {bad_words} of {total_words} "
                f"words lost or late = {ppm:.2f} ppm (at most {MARGIN_PPM})")
        logger.info("margin: %s", line)
        try:
            with open(self.out_dir / "margins.txt", "a") as f:
                f.write(line + "\n")
        except OSError as e:
            logger.info("margins.txt not written: %s", e)
        assert events <= MARGIN_EVENTS and ppm <= MARGIN_PPM, f"over the margin: {line}"


def check_udp(board: "Board", name: str, rc: int, out: str, rate: int, seconds: int) -> dict:
    """A vrt_udp run against the margin (lost packets, kernel drops, restarts, lost samples); the first packet of a
    run carries the loss flag and no samples. vrt_udp exits non-zero on any loss: 1 is a loss within the margin,
    anything else is an error."""
    s = udp_summary(out)
    assert s["samples"] >= (seconds - 1) * rate * 1_000_000, s
    events = s["lost_packets"] + s["kernel_drops"] + s["restarts"]
    board.margin(name, events, {"lost packets": s["lost_packets"], "kernel drops": s["kernel_drops"],
                                "restarts": s["restarts"]}, s["lost_samples"] + s["board_samples"], s["samples"])
    assert rc == 0 or (rc == 1 and events + s["board_samples"] > 0), out[-1500:]
    assert s["board_packets"] <= 1, s
    return s


def udp_summary(out: str) -> dict:
    m = UDP_SUMMARY.search(out)
    assert m, out[-1500:]
    keys = ("packets", "samples", "lost_packets", "lost_samples", "board_packets", "board_samples", "restarts",
            "kernel_drops")
    return {k: int(v) for k, v in zip(keys, m.groups())}


@pytest.fixture(scope="module")
def board(dut):
    """The CoreBoard after a reset and `tx init`, with the host tools and the address to reach it."""
    names = ("VRT_49_2_ADDR", "VRT_49_2_IFACE", "VRT_49_2_TOOLS", "VRT_49_2_MODULE")
    address, iface, tools, module = (env_or(n) for n in names)
    if not (address and iface and tools and module):
        missing = [n for n, v in zip(names, (address, iface, tools, module)) if not v]
        pytest.fail(f"not set in the environment: {', '.join(missing)}. VRT_49_2_ADDR: the board's IPv6 "
                    "link-local address, VRT_49_2_IFACE: the PC's interface to it, VRT_49_2_TOOLS: the "
                    "directory of vrt_udp, vrt_tx, soapy_tx and soapy_hdx, VRT_49_2_MODULE: that of libEsdrSupport.so "
                    "(doc/dev/testing.md, \"vrt_49_2\"). Not --fixture: it tags every entry of the hardware map.")
    for tool in ("vrt_udp", "vrt_tx", "soapy_tx", "soapy_hdx"):
        assert (Path(tools) / tool).is_file(), f"{Path(tools) / tool} does not exist"
    assert (Path(module) / "libEsdrSupport.so").is_file(), f"{Path(module) / 'libEsdrSupport.so'} does not exist"
    assert HDX_CYCLE.is_file(), f"{HDX_CYCLE} does not exist"

    port = dut.device_config.serial_configs[0].port
    dut.disconnect()  # the harness reads the console meanwhile: this test does it itself
    time.sleep(1)
    b = Board(port, address, iface, Path(tools), Path(module))
    b.out_dir = Path(dut.device_config.build_dir)
    try:
        b.reset()
        # the shell answers once the app is up; the early log lines may be dropped by the board's small log buffer
        deadline = time.monotonic() + 60
        mark = b.mark()
        while not re.search(r"^vrt: mode idle", b.since(mark), re.M):
            failed = re.search(r"start failed: (.*)", b.since(mark))
            if failed:
                pytest.fail(f"the board's app did not start: {failed.group(1)}\n{b.since(0)[-3000:]}")
            if time.monotonic() > deadline:
                pytest.fail(f"the board's shell did not answer `vrt status` in 60 s:\n{b.since(0)[-3000:]}")
            time.sleep(2)
            b.send("vrt status")
        time.sleep(2)
        mark = b.mark()
        b.send("tx init")
        b.wait_for(r"tx init: total \d+ ms, ownership now 0x[0-9a-f]+: \w+", mark, 60)
        b.init_text = b.since(mark)
        yield b
    finally:
        b.close()


def test_init_canary(board):
    """The board came up: `tx init` passed and the canary of the memory the DAC must not touch held."""
    text = board.init_text
    assert re.search(r"^canary: .*: PASS$", text, re.M), text
    assert re.search(r"tx init: total \d+ ms, ownership now 0x00000000: PASS", text), text
    assert "FAIL" not in text, text


def test_rx_20(board):
    """vrt_udp at 20 MS/s for 30 s: within the margin (lost packets, kernel drops, restarts, lost samples); the
    receive mode does not underrun the MAC."""
    rc, out = board.vrt_udp(20, 30)
    check_udp(board, "vrt_udp 20 MS/s 30 s", rc, out, 20, 30)
    time.sleep(PAUSE_S)
    status = board.command("vrt status", r"^net: stack bytes never used")
    assert re.search(r"MAC tx underflows 0\b", status), status
    assert re.search(r"desc waits 0\b", status), status


def test_vrt_tx_20(board):
    """vrt_tx at 20 MS/s for 30 s: within the margin (underruns, resyncs, late and lost words)."""
    mark = board.mark()
    rc, out = board.vrt_tx(20, 30)
    end = re.search(r"vrt_tx: end: sent (\d+) words, .*underruns (\d+), lost (\d+), late (\d+), stale \d+, "
                    r"resyncs (\d+), starved (\d+), send errors (\d+)", out)
    assert end, out[-1500:]
    sent, underruns, lost, late, resyncs, starved, errors = (int(g) for g in end.groups())
    assert (starved, errors) == (0, 0), end.group(0)
    board.margin("vrt_tx 20 MS/s 30 s", max(underruns, resyncs),
                 {"underruns": underruns, "resyncs": resyncs, "lost": lost, "late": late}, lost + late, sent)
    # vrt_tx exits 1 ("NOT CLEAN") on any underrun: within the margin that is fine, any other status is not
    assert rc == 0 or (rc == 1 and "NOT CLEAN" in out), out[-1500:]
    board.sessions_done(mark, 1)
    assert board.board_underruns(mark) <= MARGIN_EVENTS, board.since(mark)[-1500:]
    time.sleep(PAUSE_S)


def soapy_summary(out: str) -> dict:
    m = re.search(r"^tx: (\d+) samples in [\d.]+ s, timeouts (\d+), UNDERFLOW (\d+), TIME_ERROR (\d+), "
                  r"END_BURST acks (\d+)", out, re.M)
    assert m, out[-1500:]
    return {"samples": int(m.group(1)), "timeouts": int(m.group(2)), "underflow": int(m.group(3)),
            "time_error": int(m.group(4)), "acks": int(m.group(5))}


def test_soapy_cs8_20(board):
    """The module's CS8 stream at 20 MS/s for 20 s: within the margin (its underrun, resync, late and lost words
    sensors), one burst, its end acknowledged, nothing clipped."""
    mark = board.mark()
    rc, out = board.soapy_tx(20, ["-t", "20", "-F", "CS8"])
    assert rc == 0, out[-1500:]
    s = soapy_summary(out)
    sensors = {}
    for sensor in ("underruns", "lost_words", "late_words", "resyncs", "clipped"):
        m = re.search(rf"sensor vrt_tx_{sensor} = (\d+)", out)
        assert m, f"no sensor vrt_tx_{sensor}:\n{out[-1500:]}"
        sensors[sensor] = int(m.group(1))
    board.margin("soapy CS8 20 MS/s 20 s", max(sensors["underruns"], sensors["resyncs"]),
                 {"underruns": sensors["underruns"], "resyncs": sensors["resyncs"], "UNDERFLOW": s["underflow"],
                  "TIME_ERROR": s["time_error"]}, sensors["lost_words"] + sensors["late_words"], s["samples"])
    assert s["acks"] == 1 and sensors["clipped"] == 0, (s, sensors)
    board.sessions_done(mark, 1)
    assert board.board_underruns(mark) <= MARGIN_EVENTS, board.since(mark)[-1500:]
    time.sleep(PAUSE_S)


def test_soapy_short_bursts(board):
    """5 bursts of 4096 samples, each ended by END_BURST: 5 sessions and 5 acknowledgements."""
    mark = board.mark()
    rc, out = board.soapy_tx(20, ["-n", "4096", "-b", "5"])
    assert rc == 0 and "WRITE ERROR" not in out, out[-1500:]
    s = soapy_summary(out)
    assert s["acks"] == 5 and s["samples"] == 5 * 4096, s
    board.sessions_done(mark, 5)
    time.sleep(PAUSE_S)


def test_soapy_deactivate_queued(board):
    """Deactivating right after the last write (`-Q -D`) plays what was queued: nothing is dropped."""
    mark = board.mark()
    rc, out = board.soapy_tx(20, ["-n", "100000", "-b", "2", "-Q", "-D"])
    assert rc == 0 and "WRITE ERROR" not in out, out[-1500:]
    assert "queued and not played" not in out, out[-1500:]
    s = soapy_summary(out)
    assert s["samples"] == 200000, s
    board.sessions_done(mark, 2)
    time.sleep(PAUSE_S)


def test_soapy_partial_tail(board):
    """3 bursts whose last packet is partial (padded with zeros): 3 acknowledgements."""
    mark = board.mark()
    rc, out = board.soapy_tx(20, ["-n", "100001", "-b", "3"])
    assert rc == 0 and "WRITE ERROR" not in out, out[-1500:]
    s = soapy_summary(out)
    assert s["acks"] == 3 and s["samples"] == 3 * 100001, s
    board.sessions_done(mark, 3)
    time.sleep(PAUSE_S)


def test_hdx_cycles(board):
    """One socket receives, transmits (a run without sample packets, ended by TXEN or by itself) and receives
    again, 5 times: the stream comes back every time, its packet count never jumps, nothing arrives in a run."""
    rc, out = board.run_tool([sys.executable, str(HDX_CYCLE), "--to", board.address, "--iface", board.iface,
                              "--cycles", "5", "--rx-seconds", "3"], 120)
    assert rc == 0 and out.rstrip().endswith("CLEAN"), out[-2000:]
    assert out.count("TXGO answered code 0") == 5, out[-2000:]
    time.sleep(PAUSE_S)


def test_busy_while_another_host_receives(board):
    """vrt_udp receives (host A); vrt_tx (host B, another socket) is refused: exit 3, and A's stream is within the
    margin."""
    udp = board.start_tool(board.vrt_udp_args(20, 14))
    try:
        time.sleep(5)
        rc, out = board.vrt_tx(20, 5)
        assert rc == 3, out[-1500:]
        assert "another host has the stream or the board is busy" in out, out[-1500:]
        rc, out = board.finish_tool(udp, 60)
        check_udp(board, "vrt_udp 20 MS/s 14 s (busy)", rc, out, 20, 14)
    finally:
        board.kill_tool(udp)
    time.sleep(PAUSE_S)


def test_busy_while_another_host_transmits(board):
    """vrt_tx runs (host A); vrt_udp (host B) is refused with VRTB: exit 3, and A's run goes on to its end."""
    mark = board.mark()
    tx = board.start_tool(board.vrt_tx_args(20, 15))
    try:
        time.sleep(5)
        rc, out = board.vrt_udp(20, 5)
        assert rc == 3, out[-1500:]
        assert "another host has the stream (VRTB)" in out, out[-1500:]
        rc, out = board.finish_tool(tx, 120)
        assert "vrt_tx: end:" in out, out[-1500:]  # the run ended; whether it was clean is test_vrt_tx_20's
        board.sessions_done(mark, 1)
    finally:
        board.kill_tool(tx)
    time.sleep(PAUSE_S)


def test_soapy_probe(board):
    """The module opens the board (its state query is answered in every mode) and finds one receive and one
    transmit channel of the half duplex image."""
    rc, out = board.probe()
    assert rc == 0, out[-1500:]
    assert "Channels: 1 Rx, 1 Tx" in out, out[-1500:]
    assert "ESP-SDR vrt_49_2 (half duplex VITA 49.2 over UDP)" in out, out[-1500:]
    assert "Full-duplex: NO" in out, out[-1500:]
    time.sleep(PAUSE_S)


def test_soapy_hdx_pause_resume(board):
    """One device, a receive and a transmit stream: the transmit stream pauses the receive stream (no samples
    meanwhile), which resumes when it is deactivated, the first samples flagged END_BURST (the gap); and the other
    order, -Q: the receive stream is activated while the transmit stream is active and starts after it. No receive
    stream error."""
    rc, out = board.soapy_hdx(["-s", "1", "-t", "1", "-Q"])
    assert rc == 0, out[-2000:]
    for pattern in (r"hdx: phase 1: RX alone: [1-9][0-9]* samples, timeouts 0, END_BURST 0",
                    r"hdx: phase 2: TX wrote [0-9]+ samples; RX meanwhile: 0 samples, timeouts [0-9]+ "
                    r"\(END_BURST acks: 1\)",
                    r"hdx: phase 3: RX resumed after [0-9.]+ s: resumes 1, flagged END_BURST 1",
                    r"hdx: phase 4: RX again: [1-9][0-9]* samples",
                    r"hdx: phase 5: RX activated while TX is active: returned 0",
                    r"hdx: phase 5: TX wrote [0-9]+ samples; RX meanwhile: 0 samples \(END_BURST acks: 1\)",
                    r"hdx: phase 6: RX started after the transmit stream: after [0-9.]+ s, [1-9][0-9]* samples",
                    r"hdx: done \(RX errors 0\)"):
        assert re.search(pattern, out), f"not in the output: /{pattern}/\n{out[-2500:]}"
    assert "WRITE ERROR" not in out, out[-2000:]
    time.sleep(PAUSE_S)


def test_soapy_hdx_concurrent_activation(board):
    """Both streams of one device activated by two threads at once, in either order, with a short burst each time."""
    rc, out = board.soapy_hdx(["-X", "4"])
    assert rc == 0, out[-2000:]
    assert "hdx: concurrency: 4 rounds, 0 bad" in out, out[-2000:]
    assert "hdx: done (RX errors 0)" in out, out[-2000:]
    time.sleep(PAUSE_S)


def test_40_ms_reported(board):
    """40 MS/s is marginal on a desktop host: made and logged, never asserted. The counts go to the log and
    to ms40.txt in the test's build directory; a tool that fails, hangs or does not end the way the others
    do is reported there too, and the case passes."""
    runs = {
        "vrt_udp_30s": (lambda: board.vrt_udp(40, 30), r"vrt_udp: \d+ packets"),
        "vrt_tx_30s": (lambda: board.vrt_tx(40, 30), r"tx done: packets taken"),
        "soapy_cs8_20s": (lambda: board.soapy_tx(40, ["-t", "20", "-F", "CS8"]), r"tx done: packets taken"),
        "soapy_cf32_20s": (lambda: board.soapy_tx(40, ["-t", "20", "-F", "CF32"]), r"tx done: packets taken"),
    }
    report = []
    for name, (run, end) in runs.items():
        mark = board.mark()
        try:
            rc, out = run()
            keep = [line for line in out.splitlines()
                    if re.match(r"(vrt_tx: end:|vrt_tx: NOT CLEAN|vrt_udp: \d+ packets|tx: \d+ samples|sensor vrt_tx_)",
                                line)]
            result = f"rc {rc}: " + ("; ".join(keep) or out[-500:])
        except subprocess.TimeoutExpired as e:
            result = f"timed out after {e.timeout:.0f} s"
        except Exception as e:  # reported, not asserted
            result = f"{type(e).__name__}: {e}"
        if end.startswith("tx done"):
            try:
                board.wait_for(end, mark, 20)
            except pytest.fail.Exception:
                result += " (no end-of-run report from the board within 20 s)"
        logger.info("40 MS/s %s: %s", name, result)
        report.append(f"{name}: {result}")
        time.sleep(PAUSE_S)
    try:
        (board.out_dir / "ms40.txt").write_text("\n".join(report) + "\n")
    except OSError as e:
        logger.info("ms40.txt not written: %s", e)


def test_board_end_state(board):
    """The last word of the board: idle, canaries intact, no stray run end, RF never on, nothing cut, every
    session's report free of parse errors."""
    time.sleep(PAUSE_S)  # the last subscriber is forgotten after 5 s of silence
    mode = board.command("vrt mode", r"^mode: group 1 receive data")
    assert re.search(r"^mode: idle, subscriber no", mode, re.M), mode
    assert re.search(r"stray ends 0\b", mode), mode
    assert re.search(r"canary checks \d+, words changed 0\b", mode), mode
    assert "failed" not in re.search(r"^mode: idle.*$", mode, re.M).group(0).replace("(failed 0)", ""), mode
    check = board.command("vrt check", r"^vrt check: \d+ words changed")
    assert "vrt check: 0 words changed" in check, check
    net = board.command("tx net", r"tx net: stack bytes never used")
    assert "RF off, not armed" in net, net
    assert re.search(r"RF runs cut 0\b", net), net
    whole = board.since(0)
    for m in re.finditer(r"tx done: packets taken .*", whole):
        assert m.group(0).endswith("parse errors none"), m.group(0)
    assert not re.search(r"ZEPHYR FATAL ERROR|ASSERTION FAIL|Guru Meditation", whole), "the board crashed"
