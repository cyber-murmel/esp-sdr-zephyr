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

- receive: vrt_udp at 20 MS/s for 30 s: at most LOSS_FRACTION of its samples lost (on the network or flagged by the
  board), no kernel drops and no restarts (see "Receive loss" below), the board counts no MAC underflows;
- vrt_tx at 20 MS/s for 30 s: within the margin (underruns, resyncs, late and lost words), no starved packets, no
  send errors;
- the module's CS8 stream at 20 MS/s for 20 s: within the margin (the module's underrun, resync, late and lost
  words sensors), one END_BURST, nothing clipped;
- the margin of the two transmit runs (MARGIN_EVENTS, MARGIN_PPM): a desktop PC has now and then one late packet
  mid-run at 20 MS/s, which the board cannot help. A run passes with at most MARGIN_EVENTS loss events (underruns
  and resyncs each) and at most MARGIN_PPM parts per million of its words (samples) lost or late. The measured values
  are logged on every run and go to margins.txt in the test's build directory; a run over the margin fails with them.
  What the board verified is not within a margin: its bank read back has 0 wrong words in every session;
- Receive loss (user decision 2026-12-01, every receive run, 20 and 80 MS/s): a tiny fraction may be lost, LOSS_FRACTION
  of the run's samples (lost on the network, flagged lost by the board, and the packets the board never sent, which the
  module counts as lost too), because the start of a stream is a transient (the first packets of a run meet a host
  that is still starting and a ring that has just restarted); kernel drops and restarts stay 0, and a vrt_udp run
  loses nothing after its first LOSS_QUIET_AFTER_S seconds (the transient is at the start). The numbers of every run
  are logged and go to margins.txt with the seconds of the run (vrt_udp's per-second lines) that had a loss;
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
  and no run was cut;
- receive at 80 MS/s (4+4 bit items, one byte a sample; no transmit, so they run in every configuration below):
  vrt_udp for 10 s (test_rx_80: samples >= rate x (seconds - 1), within the margin, 4 bit items, the trailer's over-range
  indicator never set, the board's `vrt status` says "verified YES" and 0 give-ups); runs of vrt_udp at 20, 80, 20 and
  80 MS/s one after the other (test_rate_switch_vrt_udp); the module's CS8 and CF32 streams for 10 s (test_soapy_cs8_80,
  test_soapy_cf32_80: the module offered 80 MS/s at open, its loss sensors within the margin, no read error) and the
  module's rate set while streaming, 80 -> 20 -> 80 (test_soapy_retune_80). The one core image (onecore.conf) is built
  without the 80 MS/s mode (CONFIG_APP_VRT_RX80=n: one core loses about 21 % of the samples at that rate): these cases are
  skipped there, and test_rx_80_refused asserts what it does instead: vrt_udp's request for 80 MS/s is refused (out of
  range) and the module does not offer 80 MS/s (its dry run at open is refused).

- the image comes back through MCUboot after a software reset (the cases marked `reboot`, last in this file, as they
  reset the board): `kernel reboot cold` idle, while a vrt_udp receive run is going and while a vrt_tx transmit run is
  going (RF off); each time the board's uptime restarts, the console shows the boot went through MCUboot (the
  ROM's entry line is MCUboot's entry, or the application's loader log has the MCUboot form), the shell answers `vrt
  status` with mode idle, `tx init` passes again (its canary: the TCM ownership is the CPU's after the reset) and a
  vrt_udp run of 6 s is clean. Hardware only, like everything here: CI builds this test and runs none of it.

Configurations:

- The image is the app's with MCUboot (sysbuild: the scenarios have `sysbuild: true`, scripts/twister-flash.py flashes
  the whole build with `west flash`). The `reboot` cases are skipped when its .config has no CONFIG_BOOTLOADER_MCUBOOT,
  CONFIG_KERNEL_SHELL or CONFIG_REBOOT, and when VRT_49_2_NO_REBOOT is set in the environment.
- The transmit cases are marked `tx`. They are skipped when the image has no transmit mode (CONFIG_APP_VRT_TX, read from
  the build's .config: the onecore case) and when VRT_49_2_NO_TX is set in the environment: then the test does not even
  type `tx init`, and drives nothing but the receiver.
- VRT_49_2_SSH is a command that runs the host tools on another machine, such as `ssh <host>`: the PC that has the board's
  console has no wired link to it (the Wi-Fi carries 80 MS/s badly). The tools directory, the module directory and the
  interface (VRT_49_2_TOOLS, VRT_49_2_MODULE, VRT_49_2_IFACE) are those of that machine. hdx_cycle.py (a script of this
  tree, standard library only) is sent to that machine's Python on its standard input: VRT_49_2_PYTHON is the
  interpreter there (default python3). The command must end with the host (`ssh <host>`): the tools the test may end
  early (start_tool()) get `ssh -tt`, so that killing the local ssh also hangs up the remote tool's terminal and ends it.
- test_hdx_rx80, the receive 80 -> transmit 20 -> receive 80 switch (RF off like the other transmit cases), is skipped
  unless VRT_49_2_TX_AT_80 is set.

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
import shlex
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
# What a receive run may lose (user decision 2026-12-01): this fraction of its samples. The start of a stream is a transient (the
# first packets of a run meet a host that is still starting and a ring that has just restarted: 3 packets of 4 s at 20 MS/s were
# flagged by the board right after a switch from 80 MS/s, 30 packets of 10 s at 80 MS/s were once lost on the way to the host),
# and the module counts the packets the board never sent as lost, so a bound of zero would fail on the start of a run. Kernel
# drops (the host's socket buffer) and restarts stay 0 in every run: the bound is for the board and the wire, not for the host.
LOSS_FRACTION = 1e-4
# ... and it is a transient: a vrt_udp run loses nothing after its first LOSS_QUIET_AFTER_S seconds (per-second lines), whatever the fraction
LOSS_QUIET_AFTER_S = 2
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


def kconfig(path: Path) -> dict:
    """The CONFIG_ symbols of a build's .config (those set to y or to a value); empty when there is none."""
    out = {}
    try:
        for line in path.read_text().splitlines():
            if line.startswith("CONFIG_") and "=" in line:
                key, _, value = line.partition("=")
                out[key] = value.strip('"')
    except OSError:
        pass
    return out


def app_config(build_dir: Path) -> Path:
    """The DUT image's .config: with sysbuild (MCUboot) it is in the application's own directory, vrt_49_2."""
    sysbuild = build_dir / "vrt_49_2" / "zephyr" / ".config"
    return sysbuild if sysbuild.is_file() else build_dir / "zephyr" / ".config"


def elf_entry(path: Path) -> int | None:
    """The entry point of a 32 bit little endian ELF file (MCUboot's: what the ROM prints as "entry 0x..." when it
    starts it), None when there is no such file."""
    try:
        head = path.read_bytes()[:28]
    except OSError:
        return None
    if len(head) < 28 or head[:5] != b"\x7fELF\x01":
        return None
    return int.from_bytes(head[24:28], "little")


def refuse_rf(args: list[str]) -> None:
    """Fails when an argument of a host tool could put RF on the air. The program and script paths (absolute) are
    not looked at: a directory called rf on the desk is no command."""
    assert not any(RF_WORDS.search(a) for a in args if not a.startswith("/")), f"RF is off in this test: {args}"


class Board:
    """The board's console, the host tools and where to find the board: what the tests share."""

    def __init__(self, port: str, address: str, iface: str, tools: Path, module: Path, ssh: list[str] | None = None,
                 config: dict | None = None):
        self.port = port
        self.address = address
        self.iface = iface
        self.tools = tools
        self.module = module
        self.ssh = ssh or []  # the host tools run through this command (another machine), or here when empty
        self.config = config or {}  # the image's .config
        # the image's transmit mode needs SMP (CONFIG_APP_VRT_TX); the environment may keep the test off it all the same
        # (a symbol that is not set is not in the .config; without a .config, the default image is assumed)
        self.image_tx = self.config.get("CONFIG_APP_VRT_TX") == "y" if self.config else True
        self.smp = self.config.get("CONFIG_SMP") == "y" if self.config else True
        # the 80 MS/s mode is built in (CONFIG_APP_VRT_RX80; the one core image leaves it out)
        self.rx80 = self.config.get("CONFIG_APP_VRT_RX80") == "y" if self.config else True
        self.tx_ok = self.image_tx and not env_or("VRT_49_2_NO_TX")
        # MCUboot (sysbuild) and the kernel shell's `kernel reboot`/`kernel uptime`: what the `reboot` cases need
        self.mcuboot = self.config.get("CONFIG_BOOTLOADER_MCUBOOT") == "y" if self.config else False
        self.kernel_shell = self.config.get("CONFIG_KERNEL_SHELL") == "y" if self.config else False
        self.reboot_ok = self.config.get("CONFIG_REBOOT") == "y" if self.config else False  # sys_reboot(): `kernel reboot`
        self.mcuboot_entry: int | None = None  # MCUboot's entry point, from its ELF file (the fixture)
        self.have_util = False
        self.text = ""
        self.init_text = ""
        self.out_dir = Path(".")
        self._lock = threading.Lock()
        self._stop = False
        self.ser = None
        self._thread = None

    def open(self) -> None:
        """Opens the console and starts reading it."""
        ser = serial.Serial()
        ser.port = self.port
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
        if self._thread is not None:
            self._thread.join(timeout=2)
        if self.ser is not None:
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

    def wait_app(self, mark: int, timeout: float = 60) -> None:
        """Waits until the shell answers `vrt status` with the mode idle, from mark on (the app is up); the early log lines
        may be dropped by the board's small log buffer, so this asks until it answers."""
        deadline = time.monotonic() + timeout
        while not re.search(r"^vrt: mode idle", self.since(mark), re.M):
            failed = re.search(r"start failed: (.*)", self.since(mark))
            if failed:
                pytest.fail(f"the board's app did not start: {failed.group(1)}\n{self.since(mark)[-3000:]}")
            if time.monotonic() > deadline:
                pytest.fail(f"the board's shell did not answer `vrt status` in {timeout:.0f} s:\n{self.since(mark)[-3000:]}")
            time.sleep(2)
            self.send("vrt status")

    def uptime_ms(self) -> int:
        out = self.command("kernel uptime", r"^Uptime: \d+ ms")
        return int(re.search(r"^Uptime: (\d+) ms", out, re.M).group(1))

    def reboot(self, tool: subprocess.Popen | None = None, timeout: float = 90) -> str:
        """`kernel reboot cold` (a software reset, sys_reboot() ends in sys_arch_reboot(): the path the app wraps) and wait
        for the app to come back: the uptime starts again and the shell says mode idle. The host tool that was running
        (start_tool()) is ended right after the command, so that it cannot subscribe to the new boot. Returns the console
        text from the reset on (the ROM's lines, the loader's, the app's)."""
        before = self.uptime_ms()
        mark = self.mark()
        self.send("kernel reboot cold")
        if tool is not None:
            self.kill_tool(tool)
        deadline = time.monotonic() + timeout
        while True:
            # asked again and again: while the ROM and MCUboot run, the shell is not there and the line is lost
            time.sleep(1.5)
            self.send("kernel uptime")
            now = [int(m.group(1)) for m in re.finditer(r"^Uptime: (\d+) ms", self.since(mark), re.M)]
            if any(n < before for n in now):
                break  # a smaller uptime than before the reset: the board has been through one
            if time.monotonic() > deadline:
                pytest.fail(f"the board did not come back from `kernel reboot cold` in {timeout:.0f} s (no uptime under "
                            f"{before} ms); the console since then:\n{self.since(mark)[-3000:]}")
        # the shell is up: `vrt status` from here on (an old session's lines before the reset must not answer it)
        self.wait_app(self.mark(), max(deadline - time.monotonic(), 20))
        return self.since(mark)

    def _launch(self, args: list[str], timeout: float, env_extra: dict | None,
                killable: bool = False) -> tuple[list[str], dict]:
        """The command line and the environment that run a host tool here, or through the ssh command on the other
        machine (where `timeout` ends it: a tool left running there would hold the board's stream).

        killable: the tool is one that kill_tool() may end early. Through ssh, a plain command would outlive the ssh
        process that was killed (sshd closes the pipes, vrt_udp ignores SIGPIPE and keeps streaming, and when the board
        comes back from a reset it subscribes again). `-tt` gives the remote command a terminal: when the connection
        goes, the terminal hangs up and the kernel sends SIGHUP to timeout and the tool. The ssh command is expected to
        end with the host, so that the options after it are ssh's (LogLevel=ERROR drops "Connection to ... closed.")."""
        extra = {"SOAPY_SDR_PLUGIN_PATH": str(self.module), **(env_extra or {})}
        if not self.ssh:
            return args, {**os.environ, **extra}
        remote = shlex.join(["env", *(f"{k}={v}" for k, v in extra.items()), "timeout", "-s", "KILL",
                             str(int(timeout)), *args])
        tty = ["-tt", "-o", "LogLevel=ERROR"] if killable else []
        return [*self.ssh, *tty, remote], dict(os.environ)

    def is_file(self, path: Path) -> bool:
        if not self.ssh:
            return path.is_file()
        return subprocess.run([*self.ssh, shlex.join(["test", "-f", str(path)])], check=False).returncode == 0

    def need_rx80(self) -> None:
        if not self.rx80:
            pytest.skip("this image has no 80 MS/s mode (CONFIG_APP_VRT_RX80=n, the one core image)")

    def require_tool(self, name: str) -> None:
        if not self.is_file(self.tools / name):
            pytest.fail(f"{self.tools / name} does not exist (VRT_49_2_TOOLS)")

    def run_tool(self, args: list[str], timeout: float, env_extra: dict | None = None,
                 stdin: str | None = None) -> tuple[int, str]:
        """Runs a host tool (stdout and stderr together); returns its exit status and output."""
        refuse_rf(args)
        logger.info("run: %s", " ".join(args))
        argv, env = self._launch(args, timeout, env_extra)
        proc = subprocess.run(argv, capture_output=True, text=True, timeout=timeout + (15 if self.ssh else 0), env=env,
                              input=stdin, check=False)
        out = proc.stdout + proc.stderr
        logger.info("exit %d\n%s", proc.returncode, out)
        return proc.returncode, out

    def run_script(self, script: Path, args: list[str], timeout: float) -> tuple[int, str]:
        """Runs a Python script of this tree: here, or on the other machine, where its text goes to the standard input
        of VRT_49_2_PYTHON (it must use the standard library only)."""
        if not self.ssh:
            return self.run_tool([sys.executable, str(script), *args], timeout)
        return self.run_tool([env_or("VRT_49_2_PYTHON", "python3"), "-", *args], timeout, stdin=script.read_text())

    def start_tool(self, args: list[str], max_s: float = 300) -> subprocess.Popen:
        """Starts a host tool in the background (for the cases with two hosts); see finish_tool() and kill_tool(), which
        also ends it on the other machine when it runs through ssh (see _launch())."""
        refuse_rf(args)
        logger.info("start: %s", " ".join(args))
        argv, env = self._launch(args, max_s, None, killable=True)
        # through ssh the standard input is not the test's terminal: ssh -tt would put that one in raw mode, and a killed
        # ssh would leave it so
        stdin = subprocess.DEVNULL if self.ssh else None
        return subprocess.Popen(argv, stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)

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
        must not leave it holding the board for the next one). Through ssh this kills the local ssh process, and the
        remote tool ends with its terminal (_launch())."""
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
        if self.ssh:
            exe = str(util) if self.have_util else "SoapySDRUtil"
        else:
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

    def receive_loss(self, name: str, rate: int, lost: int, total: int, kernel_drops: int, restarts: int, detail: str,
                     restarts_wanted: int = 0) -> float:
        """A receive run's loss against the bound: lost samples (network and board) of the total (received plus lost),
        LOSS_FRACTION; kernel drops 0 and restarts as many as the run's own rate changes (none by default). Logged on every run and appended to margins.txt with where the loss
        sits. Returns the bound it was held to."""
        limit = LOSS_FRACTION
        fraction = lost / max(total, 1)
        line = (f"{name}: lost {lost} of {total} samples = {fraction:.2e} (at most {limit:.0e}); kernel drops {kernel_drops}, "
                f"restarts {restarts} (wanted {restarts_wanted}; kernel drops 0); {detail}")
        logger.info("loss: %s", line)
        try:
            with open(self.out_dir / "margins.txt", "a") as f:
                f.write(line + "\n")
        except OSError as e:
            logger.info("margins.txt not written: %s", e)
        assert kernel_drops == 0 and restarts == restarts_wanted and fraction <= limit, f"over the bound: {line}"
        return limit


def loss_profile(out: str) -> tuple[list, int]:
    """Where in a vrt_udp run its loss sits: the seconds that lost samples, as (second, samples lost on the network, samples
    flagged lost by the board), and how many whole seconds the run printed. The per-second lines carry running totals, so a
    second had a loss when its total went up (the first line is the second after the start); what the summary has beyond the
    last line was lost in the part second at the end and counts as one more second."""
    lines = [m for m in re.finditer(r"^vrt_udp: [\d.]+ MS/s, \d+ packets/s, [\d.]+ Mb/s, lost (\d+) packets \((\d+) samples\), "
                                    r"board dropped (\d+) samples, kernel dropped (\d+)", out, re.M)]
    hit, before = [], (0, 0)
    for i, m in enumerate(lines):
        now = (int(m.group(2)), int(m.group(3)))  # samples lost on the network, samples flagged by the board
        if now != before:
            hit.append((i + 1, now[0] - before[0], now[1] - before[1]))
        before = now
    s = udp_summary(out)
    if (s["lost_samples"], s["board_samples"]) != before:
        hit.append((len(lines) + 1, s["lost_samples"] - before[0], s["board_samples"] - before[1]))
    return hit, len(lines)


def loss_seconds(out: str) -> str:
    hit, n = loss_profile(out)
    return (f"loss in seconds [{'; '.join(f'{i}: +{a} network, +{b} board samples' for i, a, b in hit)}] of {n}" if hit
            else f"no loss in any of {n} seconds")


def check_udp(board: "Board", name: str, rc: int, out: str, rate: int, seconds: int) -> dict:
    """A vrt_udp run: at least rate x (seconds - 1) samples (received, or flagged lost), at most the loss bound of the image and the rate
    (Board.receive_loss()), no kernel drops, no restarts, and no loss after its first LOSS_QUIET_AFTER_S seconds (the
    start-up transient is the only one allowed; see the comment below for which per-second line that is). vrt_udp exits non-zero on any loss: 1 is a loss within the bound,
    anything else is an error."""
    s = udp_summary(out)
    lost = s["lost_samples"] + s["board_samples"]
    assert s["samples"] + lost >= (seconds - 1) * rate * 1_000_000, s  # what was received and what is accounted lost
    board.receive_loss(name, rate, lost, s["samples"] + lost, s["kernel_drops"], s["restarts"],
                               f"{s['lost_packets']} packets lost on the network, {s['board_packets']} packets flagged by "
                               f"the board; " + loss_seconds(out))
    assert rc == 0 or (rc == 1 and s["lost_packets"] + s["board_packets"] + lost > 0), out[-1500:]
    hit, lines = loss_profile(out)
    # vrt_udp's per-second lines tick from the moment it started (vrt_udp.c: tprev = t0), and are printed from the moment it
    # counts, which comes after the subscription and the settings (update_counting(), up to a second or more later). So
    # the i-th printed line ends i - d seconds into the counted stream, with d between 0 and 1: line LOSS_QUIET_AFTER_S + 1
    # is the last that can still hold the first LOSS_QUIET_AFTER_S seconds, and a loss in a later line is a loss after them.
    late = [h for h in hit if h[0] > LOSS_QUIET_AFTER_S + 1]
    assert not late, (f"{name}: samples lost after the first {LOSS_QUIET_AFTER_S} s (line, network, board; line "
                      f"{LOSS_QUIET_AFTER_S + 1} is the last that may hold them): {late}")
    # a change of vrt_udp's output must not make the check above pass for want of lines to read
    assert lines >= seconds - 2, f"{name}: {lines} per-second lines of vrt_udp for a run of {seconds} s (the loss check needs them)"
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
    port = dut.device_config.serial_configs[0].port
    build_dir = Path(dut.device_config.build_dir)
    ssh = shlex.split(env_or("VRT_49_2_SSH") or "")
    b = Board(port, address, iface, Path(tools), Path(module), ssh, kconfig(app_config(build_dir)))
    b.out_dir = build_dir
    b.mcuboot_entry = elf_entry(build_dir / "mcuboot" / "zephyr" / "zephyr.elf")
    logger.info("image: SMP %s, transmit mode %s; transmit cases %s; MCUboot %s; host tools %s", b.smp, b.image_tx,
                "run" if b.tx_ok else "skipped", f"entry {b.mcuboot_entry:#x}" if b.mcuboot_entry else b.mcuboot,
                "through " + " ".join(ssh) if ssh else "here")
    for tool in ("vrt_udp", *(("vrt_tx", "soapy_tx", "soapy_hdx") if b.tx_ok else ())):
        b.require_tool(tool)
    assert b.is_file(Path(module) / "libEsdrSupport.so"), f"{Path(module) / 'libEsdrSupport.so'} does not exist"
    b.have_util = b.is_file(Path(tools) / "SoapySDRUtil")
    assert HDX_CYCLE.is_file(), f"{HDX_CYCLE} does not exist"

    dut.disconnect()  # the harness reads the console meanwhile: this test does it itself
    time.sleep(1)
    b.open()
    try:
        b.reset()
        # the shell answers once the app is up
        b.wait_app(b.mark())
        time.sleep(2)
        if b.tx_ok:
            mark = b.mark()
            b.send("tx init")
            b.wait_for(r"tx init: total \d+ ms, ownership now 0x[0-9a-f]+: \w+", mark, 60)
            b.init_text = b.since(mark)
        yield b
    finally:
        b.close()


@pytest.fixture(autouse=True)
def _tx_cases(request):
    """The cases marked `tx` need the image's transmit mode and a test that may drive it (VRT_49_2_NO_TX unset)."""
    if request.node.get_closest_marker("tx") is None:
        return
    board = request.getfixturevalue("board")
    if not board.image_tx:
        pytest.skip("this image has no transmit mode (no SMP)")
    if not board.tx_ok:
        pytest.skip("VRT_49_2_NO_TX is set: the transmit mode is not driven")


@pytest.fixture(autouse=True)
def _reboot_cases(request):
    """The cases marked `reboot` need an image with MCUboot and the kernel shell, and a test that may reset the board."""
    if request.node.get_closest_marker("reboot") is None:
        return
    board = request.getfixturevalue("board")
    if not board.mcuboot:
        pytest.skip("this image has no MCUboot (built without sysbuild)")
    if not board.kernel_shell:
        pytest.skip("this image has no kernel shell (`kernel reboot`, `kernel uptime`)")
    if not board.reboot_ok:
        pytest.skip("this image has no CONFIG_REBOOT (the shell has no `kernel reboot`, nothing reaches sys_arch_reboot())")
    if env_or("VRT_49_2_NO_REBOOT"):
        pytest.skip("VRT_49_2_NO_REBOOT is set: the board is not reset")


@pytest.mark.tx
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


@pytest.mark.tx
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


@pytest.mark.tx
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


@pytest.mark.tx
def test_soapy_short_bursts(board):
    """5 bursts of 4096 samples, each ended by END_BURST: 5 sessions and 5 acknowledgements."""
    mark = board.mark()
    rc, out = board.soapy_tx(20, ["-n", "4096", "-b", "5"])
    assert rc == 0 and "WRITE ERROR" not in out, out[-1500:]
    s = soapy_summary(out)
    assert s["acks"] == 5 and s["samples"] == 5 * 4096, s
    board.sessions_done(mark, 5)
    time.sleep(PAUSE_S)


@pytest.mark.tx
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


@pytest.mark.tx
def test_soapy_partial_tail(board):
    """3 bursts whose last packet is partial (padded with zeros): 3 acknowledgements."""
    mark = board.mark()
    rc, out = board.soapy_tx(20, ["-n", "100001", "-b", "3"])
    assert rc == 0 and "WRITE ERROR" not in out, out[-1500:]
    s = soapy_summary(out)
    assert s["acks"] == 3 and s["samples"] == 3 * 100001, s
    board.sessions_done(mark, 3)
    time.sleep(PAUSE_S)


@pytest.mark.tx
def test_hdx_cycles(board):
    """One socket receives, transmits (a run without sample packets, ended by TXEN or by itself) and receives
    again, 5 times: the stream comes back every time, its packet count never jumps, nothing arrives in a run."""
    rc, out = board.run_script(HDX_CYCLE, ["--to", board.address, "--iface", board.iface, "--cycles", "5",
                                           "--rx-seconds", "3"], 120)
    assert rc == 0 and out.rstrip().endswith("CLEAN"), out[-2000:]
    assert out.count("TXGO answered code 0") == 5, out[-2000:]
    time.sleep(PAUSE_S)


@pytest.mark.tx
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


@pytest.mark.tx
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


@pytest.mark.tx
def test_soapy_probe(board):
    """The module opens the board (its state query is answered in every mode) and finds one receive and one
    transmit channel of the half duplex image."""
    rc, out = board.probe()
    assert rc == 0, out[-1500:]
    assert "Channels: 1 Rx, 1 Tx" in out, out[-1500:]
    assert "ESP-SDR vrt_49_2 (half duplex VITA 49.2 over UDP)" in out, out[-1500:]
    assert "Full-duplex: NO" in out, out[-1500:]
    time.sleep(PAUSE_S)


@pytest.mark.tx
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


@pytest.mark.tx
def test_soapy_hdx_concurrent_activation(board):
    """Both streams of one device activated by two threads at once, in either order, with a short burst each time."""
    rc, out = board.soapy_hdx(["-X", "4"])
    assert rc == 0, out[-2000:]
    assert "hdx: concurrency: 4 rounds, 0 bad" in out, out[-2000:]
    assert "hdx: done (RX errors 0)" in out, out[-2000:]
    time.sleep(PAUSE_S)


# ---- receive at 80 MS/s: 4+4 bit items, one byte a sample (no transmit mode in any of these) ----

CAPTURE = re.compile(r"^cycle (\d+): (\d+) samples in ([\d.]+) s = ([\d.]+) MS/s, timeouts (\d+), END_BURST (\d+), "
                     r"zero samples (\d+), breaks (\d+)(, READ ERROR)?", re.M)


def vrt_status(board: "Board") -> str:
    return board.command("vrt status", r"^net: stack bytes never used")


def node_counts(status: str) -> tuple[int, int]:
    """(nodes, nodes dropped because the staging was full) of a `vrt status`. The nodes are counted since boot: a run is
    judged by the difference of two counts. The dropped ones are counted since the last start of the receive mode (the
    cells are cleared then, as every subscriber's run does): they belong to the last run."""
    m = re.search(r"nodes (\d+), dropped (\d+) \(staging full\)", status)
    assert m, status
    return int(m.group(1)), int(m.group(2))


def nodes_now(board: "Board") -> int:
    return node_counts(vrt_status(board))[0]


def check_80_status(board: "Board", nodes_before: int) -> str:
    """What `vrt status` says after a run at 80 MS/s: 4+4 bit items at 80 MS/s, the check of the run against the engine said
    YES, no give-up of a start (a refused one is tried again, within the app's bound), no MAC underflow, and at most
    LOSS_FRACTION of the run's nodes dropped (the staging was full): the nodes of the run are the difference to
    nodes_now() before it began, the dropped ones are those of its receive start (see node_counts())."""
    status = vrt_status(board)
    assert re.search(r"ring: 4\+4 bit items, one byte a sample, 80000000 S/s", status), status
    assert "verified YES" in status, status
    assert re.search(r", 0 gave up\b", status), status
    assert re.search(r"MAC tx underflows 0\b", status), status
    nodes, dropped = node_counts(status)
    run_nodes = nodes - nodes_before
    # (descriptor waits, a few hundred a minute at 80 MS/s, are the MAC being busy, not a loss: logged, not asserted)
    logger.info("80 MS/s status: nodes of the run %d, dropped %d; %s", run_nodes, dropped,
                [m.group(0) for m in re.finditer(r"desc waits \d+|ring starts since boot.*", status)])
    assert run_nodes > 0 and dropped <= LOSS_FRACTION * run_nodes, f"nodes of the run {run_nodes}, dropped {dropped}: {status}"
    return status


def test_rx_80(board):
    """vrt_udp at 80 MS/s for 10 s: at least rate x (seconds - 1) samples, within the loss bound, 4 bit items, the trailer's
    over-range indicator never set, and the board's check of the run says YES."""
    board.need_rx80()
    before = nodes_now(board)
    rc, out = board.vrt_udp(80, 10)
    check_udp(board, "vrt_udp 80 MS/s 10 s", rc, out, 80, 10)
    assert re.search(r"format: 4 bit items", out), out[-1500:]
    assert re.search(r"overrange packets: 0\b", out), out[-1500:]
    time.sleep(PAUSE_S)
    check_80_status(board, before)


def test_rx_80_refused(board):
    """An image without the 80 MS/s mode (the one core image, CONFIG_APP_VRT_RX80=n) refuses it: vrt_udp's request for 80 MS/s
    ends with "the board refused a setting" (exit 4), the module's dry run at open is refused (it says so and lists no
    80 MS/s), and the stream at another rate runs on."""
    if board.rx80:
        pytest.skip("this image has the 80 MS/s mode: test_rx_80 and the cases after it run")
    rc, out = board.vrt_udp(80, 3)
    assert rc == 4, out[-1500:]
    assert "the board refused a setting" in out, out[-1500:]
    assert re.search(r"the board did not execute the command .*rate 1", out), out[-1500:]
    time.sleep(1)
    out, c = capture(board, 20, 3, "CS8")
    assert re.search(r"has no 80 MS/s \(it refuses the rate\)", out), out[-2000:]
    assert re.search(r"^rates: (?!.*80000000)", out, re.M), out[-2000:]
    assert c["samples"] >= 2 * 20_000_000, c
    time.sleep(PAUSE_S)


def test_rate_switch_vrt_udp(board):
    """vrt_udp at 20, 80, 20 and 80 MS/s one after the other (the 20 MS/s legs 10 s, the 80 MS/s legs 4 s): the item width
    follows the rate (8 bit, 4 bit, 8 bit, 4 bit), every run flows, and the board's check of the last run says YES."""
    board.need_rx80()
    for leg, rate in enumerate((20, 80, 20, 80)):
        seconds = 10 if rate == 20 else 4
        if leg == 3:
            before = nodes_now(board)  # the board's counters are judged for the last leg, the dropped ones are its own
        rc, out = board.vrt_udp(rate, seconds)
        check_udp(board, f"vrt_udp {rate} MS/s {seconds} s (switch)", rc, out, rate, seconds)
        assert re.search(rf"format: {4 if rate == 80 else 8} bit items", out), out[-1500:]
        time.sleep(1)
    time.sleep(PAUSE_S)
    check_80_status(board, before)


def capture(board: "Board", rate: int, seconds: int, fmt: str, extra: list[str] | None = None) -> tuple[str, dict]:
    """soapy_capture through the module at a rate (the sensors printed at the end): the first cycle's line. It checks
    the samples against the simulator's ramp, which a real board does not send: breaks and zero samples mean nothing here."""
    board.require_tool("soapy_capture")
    args = board.tool_args("soapy_capture", board.device(), "-r", f"{rate}e6", "-t", str(seconds), "-F", fmt, "-s",
                           *(extra or []))
    rc, out = board.run_tool(args, seconds + 60)
    assert rc == 0, out[-2000:]
    m = CAPTURE.search(out)
    assert m, out[-2000:]
    assert m.group(9) is None, f"read error:\n{out[-2000:]}"
    return out, {"samples": int(m.group(2)), "seconds": float(m.group(3)), "timeouts": int(m.group(5)),
                 "end_burst": int(m.group(6))}


def module_sensors(out: str) -> dict:
    sensors = {}
    for key in ("lost_packets", "lost_samples", "board_dropped_samples", "kernel_drops", "restarts"):
        m = re.search(rf"sensor vrt_{key} = (\d+)", out)
        assert m, f"no sensor vrt_{key}:\n{out[-2000:]}"
        sensors[key] = int(m.group(1))
    return sensors


def module_loss(board: "Board", name: str, out: str, c: dict, restarts_wanted: int = 0) -> None:
    """A module stream's loss against the bound, from its sensors: the module counts the packets the board did not send as
    lost packets and the samples the board flagged as board dropped samples. The cycle's samples are what it delivered
    including the zero fill of the lost ones ("rx stopped: N samples ... M zero filled" in its log), that is received
    plus lost: the fraction is lost over that, as for vrt_udp. Kernel drops 0; restarts as many as the stream's own rate
    changes."""
    sensors = module_sensors(out)
    lost = sensors["lost_samples"] + sensors["board_dropped_samples"]
    board.receive_loss(name, 80, lost, c["samples"], sensors["kernel_drops"], sensors["restarts"],
                       f"{sensors['lost_packets']} packets lost or never sent, {sensors['board_dropped_samples']} samples "
                       "flagged lost by the board (the module's totals: no per-second view)", restarts_wanted)


def check_capture80(board: "Board", name: str, out: str, c: dict, seconds: int) -> None:
    """A module stream at 80 MS/s against the loss bound: the module has 80 MS/s among its rates (it lists it only when the
    board answered its dry run clean at open) and runs at it, at least rate x (seconds - 1) samples, no read timeout, its
    loss sensors."""
    assert re.search(r"^rates: 80000000 ", out, re.M), out[-2000:]
    assert re.search(r"^device: rate 80000000,", out, re.M), out[-2000:]
    assert c["samples"] >= (seconds - 1) * 80_000_000, c
    assert c["timeouts"] == 0, c
    module_loss(board, name, out, c)


def test_soapy_cs8_80(board):
    """The module's CS8 stream at 80 MS/s for 10 s: the module found 80 MS/s by its dry run at open (it lists it), the 4 bit items
    reach the application as CS8, within the loss bound; the board's check of the run says YES."""
    board.need_rx80()
    before = nodes_now(board)
    out, c = capture(board, 80, 10, "CS8")
    check_capture80(board, "soapy CS8 80 MS/s 10 s", out, c, 10)
    time.sleep(PAUSE_S)
    check_80_status(board, before)


def test_soapy_cf32_80(board):
    """The same as CF32: the module's float conversion keeps up with 80 MS/s."""
    board.need_rx80()
    out, c = capture(board, 80, 10, "CF32")
    check_capture80(board, "soapy CF32 80 MS/s 10 s", out, c, 10)
    time.sleep(PAUSE_S)


def test_soapy_retune_80(board):
    """The module's rate set while streaming, 80 -> 20 -> 80 MS/s: each change restarts the ring (the stream's gap is
    flagged END_BURST), the item width follows the rate, nothing fails, the loss is within the bound (the module counts the
    two restarts, its sensor says 2), and the board's check of the last run says YES."""
    board.need_rx80()
    before = nodes_now(board)
    out, c = capture(board, 80, 8, "CS8", ["-R", "20e6", "-E", "80e6", "-N"])
    assert re.search(r"^rates: 80000000 ", out, re.M), out[-2000:]
    assert c["end_burst"] >= 2, (c, out[-2000:])
    assert re.search(r"errors: 0 read errors", out), out[-2000:]
    # the item width follows the rate: the module logs the board's context at each switch ("the board's rate is now N S/s
    # (W bit items)"); the last two are the switches of this run (the stream began at 80 MS/s already, no line for that)
    widths = re.findall(r"the board.s rate is now (\d+) S/s \((\d+) bit items\)", out)
    assert widths[-2:] == [("20000000", "8"), ("80000000", "4")], (widths, out[-2000:])
    module_loss(board, "soapy CS8 80 -> 20 -> 80 MS/s 8 s", out, c, restarts_wanted=2)
    time.sleep(PAUSE_S)
    check_80_status(board, before)


def test_hdx_rx80(board):
    """Receive at 80 MS/s, transmit (a run without sample packets, RF off), receive at 80 MS/s again, on one socket: the
    stream comes back every time. Skipped unless VRT_49_2_TX_AT_80 is set: it drives the transmit mode."""
    if not env_or("VRT_49_2_TX_AT_80"):
        pytest.skip("VRT_49_2_TX_AT_80 is not set: this case drives the transmit mode")
    if not (board.image_tx and board.tx_ok):
        pytest.skip("no transmit mode in this image, or VRT_49_2_NO_TX is set")
    board.need_rx80()
    rc, out = board.vrt_udp(80, 3)  # the board keeps the rate: the next subscriber's stream is at 80 MS/s
    check_udp(board, "vrt_udp 80 MS/s 3 s (before the cycles)", rc, out, 80, 3)
    before = nodes_now(board)
    rc, out = board.run_script(HDX_CYCLE, ["--to", board.address, "--iface", board.iface, "--cycles", "5",
                                           "--rx-seconds", "3"], 120)
    assert rc == 0 and out.rstrip().endswith("CLEAN"), out[-2000:]
    assert out.count("TXGO answered code 0") == 5, out[-2000:]
    time.sleep(PAUSE_S)
    # (every cycle's receive start clears the board's dropped-node count: the status below shows the last cycle's only; the
    # loss of the cycles before is hdx_cycle's own accounting, "CLEAN" above)
    check_80_status(board, before)


@pytest.mark.tx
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
    if board.image_tx:  # reading the state drives nothing
        net = board.command("tx net", r"tx net: stack bytes never used")
        assert "RF off, not armed" in net, net
        assert re.search(r"RF runs cut 0\b", net), net
    whole = board.since(0)
    for m in re.finditer(r"tx done: packets taken .*", whole):
        assert m.group(0).endswith("parse errors none"), m.group(0)
    assert not re.search(r"ZEPHYR FATAL ERROR|ASSERTION FAIL|Guru Meditation", whole), "the board crashed"


# The ROM's line before it starts what it loaded ("entry 0x2f05ad94": MCUboot's second stage), and the loader of an image
# that MCUboot started (soc/espressif/common/loader.c logs the segments it mapped, ending in "map"; without MCUboot the
# lines end in the size alone). Either is a boot through MCUboot. Board-verified (cb1, 2026-12-01, after `kernel reboot
# cold`): the ROM's `rst:0xc (SW_CPU_RESET)` ... `entry 0x2f05ad94` (MCUboot's zephyr.elf entry), then
# `I (soc_init): MCUboot 2nd stage bootloader` and `I (boot): IROM : lma=... map`; both patterns match. If a later ROM
# or loader changes the wording, this is the place to change.
ROM_ENTRY = re.compile(r"\bentry (0x[0-9a-fA-F]+)")
LOADER_MAP = re.compile(r"IROM\s*: lma=[0-9a-fA-F]+h vma=[0-9a-fA-F]+h size=[0-9a-fA-F]+h \(\s*\d+\) map")


def check_through_mcuboot(board: "Board", text: str) -> None:
    """The console text of a boot shows MCUboot ran: the ROM's entry is MCUboot's entry point (from its ELF file), or the
    loader's log has the MCUboot form; a ROM entry that is not MCUboot's means the image was started directly."""
    entries = [int(m.group(1), 16) for m in ROM_ENTRY.finditer(text)]
    if board.mcuboot_entry is not None and board.mcuboot_entry in entries:
        return
    if LOADER_MAP.search(text):
        return
    pytest.fail(f"no sign of MCUboot in the boot (ROM entry lines {[hex(e) for e in entries]}, MCUboot's entry "
                f"{board.mcuboot_entry and hex(board.mcuboot_entry)}):\n{text[-3000:]}")


def after_reboot(board: "Board", text: str) -> None:
    """What every reset case checks once the app is back: MCUboot ran, no fatal error, `tx init` passes again (the
    ownership of the TCM is the CPU's), and a vrt_udp run of 6 s at 20 MS/s is clean (the ring and the MAC work)."""
    check_through_mcuboot(board, text)
    assert not re.search(r"ZEPHYR FATAL ERROR|ASSERTION FAIL|Guru Meditation|SHA-256 comparison failed", text), text[-3000:]
    if board.tx_ok:
        mark = board.mark()
        board.send("tx init")
        board.wait_for(r"tx init: total \d+ ms, ownership now 0x[0-9a-f]+: \w+", mark, 60)
        init = board.since(mark)
        assert re.search(r"^canary: .*: PASS$", init, re.M), init
        assert re.search(r"tx init: total \d+ ms, ownership now 0x00000000: PASS", init), init
    rc, out = board.vrt_udp(20, 6)
    check_udp(board, "vrt_udp 20 MS/s 6 s after a reset", rc, out, 20, 6)
    time.sleep(PAUSE_S)


@pytest.mark.reboot
def test_reboot_idle(board):
    """`kernel reboot cold` with nothing running: the board comes back through MCUboot."""
    after_reboot(board, board.reboot())


@pytest.mark.reboot
def test_reboot_while_receiving(board):
    """`kernel reboot cold` in a receive run (the diag16 ring and the MAC's DMA run, the dump engine is on): the reset
    must not leave them writing into the memory the ROM loads MCUboot into (lib/app_common/src/reboot_s31.c)."""
    proc = board.start_tool(board.vrt_udp_args(20, 40), max_s=70)
    try:
        time.sleep(8)  # the stream is going
        text = board.reboot(proc)
    finally:
        board.kill_tool(proc)
    after_reboot(board, text)


@pytest.mark.tx
@pytest.mark.reboot
def test_reboot_while_transmitting(board):
    """`kernel reboot cold` in a transmit run at 20 MS/s (RF off): the DAC reader and the owner of two TCM groups are
    stopped by the reset path, or MCUboot's data in group 1 and its code in groups 2 and 3 would not load."""
    proc = board.start_tool(board.vrt_tx_args(20, 40), max_s=70)
    try:
        time.sleep(8)  # the run is going
        text = board.reboot(proc)
    finally:
        board.kill_tool(proc)
    after_reboot(board, text)
