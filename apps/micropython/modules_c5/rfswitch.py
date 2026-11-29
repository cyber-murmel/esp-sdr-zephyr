# SPDX-License-Identifier: GPL-3.0-or-later
"""The bench's two RF switch boards (8 ports each), which the ESP32-C5 coordinator drives. Their
common ports are joined, so the selected DUT port meets the selected load port; the coordinator's
own antenna is load port 4 (through 30 dB). Port 1 (50 ohm) of both boards is idle.
Board "dut" on GPIO 0, 1, 2, board "load" on GPIO 8, 9, 10: bits A, B, C of the port number
minus one (port n is 0b{C}{B}{A} = n - 1).

    dut ports:   50, s31 (4), s3 (5), lora (6), c6 (7), c5 (8)
    load ports:  50, open (2), short (3), coord (4), ant (8)

    select(dut="s31", load="ant")   either board or both (names or numbers); returns path()
    path()                          (dut, load) port numbers as the pins are set now
    idle()                          both boards to 50 ohm

At the board's first start (soft resets keep the pins) boot() selects idle, or the path
/FLASH:/rfswitch holds ("4 1")."""

from machine import Pin

PINS = {"dut": (0, 1, 2), "load": (8, 9, 10)}
NAMES = {
    "dut": {"50": 1, "s31": 4, "s3": 5, "lora": 6, "c6": 7, "c5": 8},
    "load": {"50": 1, "open": 2, "short": 3, "coord": 4, "ant": 8},
}
DEFAULT = (1, 1)
# The C5's one GPIO controller (its devicetree node).
GPIO = "gpio@60091000"

_pins = {}


def _pin(n):
    p = _pins.get(n)
    if p is None:
        # Output with the input buffer on (value() reads the level back); the level stays.
        p = _pins[n] = Pin((GPIO, n), Pin.OUT)
    return p


def _port(side, port):
    if isinstance(port, str):
        if port not in NAMES[side]:
            raise ValueError("%s ports: %s" % (side, " ".join(NAMES[side])))
        return NAMES[side][port]
    port = int(port)
    if not 1 <= port <= 8:
        raise ValueError("ports 1 .. 8")
    return port


def select(dut=None, load=None):
    """Board dut to port dut, board load to port load (names or 1 to 8); None stays."""
    for side, port in (("dut", dut), ("load", load)):
        if port is None:
            continue
        port = _port(side, port)
        for bit, n in enumerate(PINS[side]):
            _pin(n).value(((port - 1) >> bit) & 1)
    return path()


def path():
    """(dut, load): the ports the pins select now."""
    out = []
    for side in ("dut", "load"):
        v = 0
        for bit, n in enumerate(PINS[side]):
            v |= (_pin(n).value() & 1) << bit
        out.append(v + 1)
    return tuple(out)


def idle():
    """Both boards to the 50 ohm port."""
    return select(1, 1)


def boot():
    """The path at the board's first start: /FLASH:/rfswitch ("dut load"), else idle."""
    a, b = DEFAULT
    try:
        with open("/FLASH:/rfswitch") as f:
            a, b = (int(x) for x in f.read().split()[:2])
    except (OSError, ValueError):
        pass
    return select(a, b)
