# SPDX-License-Identifier: GPL-3.0-or-later
"""
Regression test of the transmit stream over Ethernet. The ESP32-S31 CoreBoard runs apps/txstream_eth
(the image is built from there, unmodified) and the PC sends to it over the Ethernet cable: with vrt_tx
(apps/txstream_eth/tools) and with the SoapySDR module's TX stream (apps/osmosdr/soapy, through the
soapy_tx client of its loopback tests). The board's UART is its console: the test resets it, runs
`tx init`, and at the end reads what the board counted.

RF is off, always. The test never types `tx arm`, never passes --rf to vrt_tx and never sets tx_rf for
the module: the DAC plays and the chain stays off. (Console.send() and run_tool() refuse such a thing.)

What is asserted:

- vrt_tx at 20 MS/s for 30 s: no underruns, lost words, late words or resyncs;
- the module's CS8 stream at 20 MS/s for 20 s: no UNDERFLOW or TIME_ERROR, one END_BURST;
- 5 short bursts (4096 samples each, `-n 4096 -b 5`): 5 END_BURST events;
- a deactivation right after the last write (`-Q -D`): everything is played, nothing is "queued and
  not played";
- 3 bursts that end in a partial packet (`-n 100001 -b 3`): 3 END_BURST events;
- on the board: `tx init` ends with its canary PASS, each session ends with "parse errors none" (and,
  in the runs above, no underruns), `tx net` says "RF off, not armed" and no run was cut.

At 40 MS/s the board and the PC are marginal (doc/dev/txs.md, "Measured on the board"): the runs of
vrt_tx and of the module (CS8 and CF32) are made and their results logged, not asserted.

Needs the hardware map entry of the CoreBoard (tests/regression/hardware-map.yaml, with the fixture
txstream_eth), its UART on the PC and its Ethernet port on a cable to the PC. What belongs to the desk
and not to the repository comes from the environment, and only from there: TXSTREAM_ETH_ADDR (the
board's IPv6 link-local address) and TXSTREAM_ETH_IFACE (the PC's interface), TXSTREAM_ETH_TOOLS (a
directory with vrt_tx and soapy_tx) and TXSTREAM_ETH_MODULE (the directory with libEsdrSupport.so),
built in one shell with one libc (doc/dev/testing.md). Not `--fixture` on twister's command line:
it tags every entry of the map, and twister then picks the first one of the platform.
"""
import logging
import os
import re
import subprocess
import threading
import time
from pathlib import Path

import pytest
import serial

logger = logging.getLogger(__name__)

PAUSE_S = 5  # between two runs: the board prints its report and forgets the subscriber
ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
# Anything that could put RF on the air: refused whoever asks.
RF_WORDS = re.compile(r"--rf\b|tx_rf|^tx arm\b")


def env_or(name: str, default: str | None = None) -> str | None:
    return os.environ.get(name) or default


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

    def run_tool(self, args: list[str], timeout: float, env_extra: dict | None = None) -> tuple[int, str]:
        """Runs a host tool (stdout and stderr together); returns its exit status and output."""
        assert not any(RF_WORDS.search(a) for a in args), f"RF is off in this test: {args}"
        env = dict(os.environ)
        env["SOAPY_SDR_PLUGIN_PATH"] = str(self.module)
        env.update(env_extra or {})
        logger.info("run: %s", " ".join(args))
        proc = subprocess.run(args, capture_output=True, text=True, timeout=timeout, env=env, check=False)
        out = proc.stdout + proc.stderr
        logger.info("exit %d\n%s", proc.returncode, out)
        return proc.returncode, out

    def vrt_tx(self, rate: int, seconds: int) -> tuple[int, str]:
        args = [str(self.tools / "vrt_tx"), "--to", self.address, "--iface", self.iface, "--source", "board",
                "--fmt", "iq8", "--rate", str(rate), "--seconds", str(seconds)]
        return self.run_tool(args, seconds + 90)

    def soapy_tx(self, rate: int, extra: list[str], timeout: float = 150) -> tuple[int, str]:
        dev = f"driver=esdr,vrt={self.address}%{self.iface}"
        args = [str(self.tools / "soapy_tx"), dev, "-r", f"{rate}e6"] + extra
        return self.run_tool(args, timeout)

    def sessions_done(self, mark: int, sessions: int, timeout: float = 20) -> list[re.Match]:
        """The board's end-of-run report of each session since mark, all with "parse errors none"."""
        lines = self.wait_for(r"^.*tx done: packets taken .*$", mark, timeout, sessions)
        for m in lines:
            assert re.search(r"parse errors none$", m.group(0)), f"board: parse errors: {m.group(0)}"
        return lines

    def no_board_underruns(self, mark: int) -> None:
        for m in re.finditer(r"tx done: zeroed \d+ words, underruns (\d+)", self.since(mark)):
            assert m.group(1) == "0", f"board: {m.group(0)}"


@pytest.fixture(scope="module")
def board(dut):
    """The CoreBoard after a reset and `tx init`, with the host tools and the address to reach it."""
    names = ("TXSTREAM_ETH_ADDR", "TXSTREAM_ETH_IFACE", "TXSTREAM_ETH_TOOLS", "TXSTREAM_ETH_MODULE")
    address, iface, tools, module = (env_or(n) for n in names)
    if not (address and iface and tools and module):
        missing = [n for n, v in zip(names, (address, iface, tools, module)) if not v]
        pytest.fail(f"not set in the environment: {', '.join(missing)}. TXSTREAM_ETH_ADDR: the board's IPv6 "
                    "link-local address, TXSTREAM_ETH_IFACE: the PC's interface to it, TXSTREAM_ETH_TOOLS: the "
                    "directory of vrt_tx and soapy_tx, TXSTREAM_ETH_MODULE: that of libEsdrSupport.so "
                    "(doc/dev/testing.md, \"txstream_eth\"). Not --fixture: it tags every entry of the hardware map.")
    for tool in ("vrt_tx", "soapy_tx"):
        assert (Path(tools) / tool).is_file(), f"{Path(tools) / tool} does not exist"
    assert (Path(module) / "libEsdrSupport.so").is_file(), f"{Path(module) / 'libEsdrSupport.so'} does not exist"

    port = dut.device_config.serial_configs[0].port
    dut.disconnect()  # the harness reads the console meanwhile: this test does it itself
    time.sleep(1)
    b = Board(port, address, iface, Path(tools), Path(module))
    b.out_dir = Path(dut.device_config.build_dir)
    try:
        b.reset()
        b.wait_for(r"txstream: transmit stream control on UDP 4992", 0, 60)
        time.sleep(1)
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
    assert re.search(r"canary: .* words changed: PASS", text), text
    assert re.search(r"tx init: total \d+ ms, ownership now 0x00000000: PASS", text), text
    assert "FAIL" not in text, text


def test_vrt_tx_20(board):
    """vrt_tx at 20 MS/s for 30 s: clean."""
    mark = board.mark()
    rc, out = board.vrt_tx(20, 30)
    assert rc == 0, out[-1500:]
    assert "NOT CLEAN" not in out, out[-1500:]
    end = re.search(r"vrt_tx: end: .*underruns (\d+), lost (\d+), late (\d+), stale \d+, resyncs (\d+), "
                    r"starved (\d+), send errors (\d+)", out)
    assert end, out[-1500:]
    assert end.groups() == ("0", "0", "0", "0", "0", "0"), end.group(0)
    board.sessions_done(mark, 1)
    board.no_board_underruns(mark)
    time.sleep(PAUSE_S)


def soapy_summary(out: str) -> dict:
    m = re.search(r"^tx: (\d+) samples in [\d.]+ s, timeouts (\d+), UNDERFLOW (\d+), TIME_ERROR (\d+), "
                  r"END_BURST acks (\d+)", out, re.M)
    assert m, out[-1500:]
    return {"samples": int(m.group(1)), "timeouts": int(m.group(2)), "underflow": int(m.group(3)),
            "time_error": int(m.group(4)), "acks": int(m.group(5))}


def test_soapy_cs8_20(board):
    """The module's CS8 stream at 20 MS/s for 20 s: clean, one burst, its end acknowledged."""
    mark = board.mark()
    rc, out = board.soapy_tx(20, ["-t", "20", "-F", "CS8"])
    assert rc == 0, out[-1500:]
    s = soapy_summary(out)
    assert (s["underflow"], s["time_error"], s["acks"]) == (0, 0, 1), s
    for sensor in ("underruns", "lost_words", "late_words", "resyncs", "clipped"):
        assert f"sensor vrt_tx_{sensor} = 0" in out, out[-1500:]
    board.sessions_done(mark, 1)
    board.no_board_underruns(mark)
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


def test_40_ms_reported(board):
    """40 MS/s is marginal on a desktop host: made and logged, never asserted. The counts go to the log and
    to ms40.txt in the test's build directory; a tool that fails, hangs or does not end the way the others
    do is reported there too, and the case passes."""
    runs = {
        "vrt_tx_30s": lambda: board.vrt_tx(40, 30),
        "soapy_cs8_20s": lambda: board.soapy_tx(40, ["-t", "20", "-F", "CS8"]),
        "soapy_cf32_20s": lambda: board.soapy_tx(40, ["-t", "20", "-F", "CF32"]),
    }
    report = []
    for name, run in runs.items():
        mark = board.mark()
        try:
            rc, out = run()
            keep = [line for line in out.splitlines()
                    if re.match(r"(vrt_tx: end:|vrt_tx: NOT CLEAN|tx: \d+ samples|sensor vrt_tx_)", line)]
            result = f"rc {rc}: " + ("; ".join(keep) or out[-500:])
        except subprocess.TimeoutExpired as e:
            result = f"timed out after {e.timeout:.0f} s"
        except Exception as e:  # reported, not asserted
            result = f"{type(e).__name__}: {e}"
        try:
            board.wait_for(r"tx done: packets taken", mark, 20)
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
    """The last word of the board: RF never on, nothing cut, every session's report free of parse errors."""
    mark = board.mark()
    board.send("tx net")
    board.wait_for(r"tx net: stack bytes never used", mark, 20)
    net = board.since(mark)
    assert "RF off, not armed" in net, net
    assert re.search(r"RF runs cut 0\b", net), net
    whole = board.since(0)
    for m in re.finditer(r"tx done: packets taken .*", whole):
        assert m.group(0).endswith("parse errors none"), m.group(0)
    assert not re.search(r"ZEPHYR FATAL ERROR|ASSERTION FAIL|Guru Meditation", whole), "the board crashed"
