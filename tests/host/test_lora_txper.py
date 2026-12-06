# SPDX-License-Identifier: GPL-3.0-or-later
"""`txper` of apps/lora/tools/lora_cap.py: the S3 soft transmitter at the SX1280 receiver.

The unit tests use canned shell lines (formats from apps/lora/src/s3tx.c and `cmd_sx_rx` of
apps/lora/src/main.c) and need no hardware. The board test runs when LORA_TX_PORT (the S3 with the
soft transmitter) and LORA_SXRX_PORT (the T3-S3 with the SX1280) are set, optionally with
LORA_SWITCH_PORT (the RF switch C5); the antenna path must be the cabled one.
"""

import argparse
import os

import pytest

from conftest import load

lc = load("apps/lora/tools/lora_cap.py", "lora_cap")


def args(**kw):
    d = dict(freq="2450", cr=1, tx_inv=0, sx_iq=1, cfo=0, sync=0x1424, amp=100, n=20, len=16,
             gap=100, preamble=12, max_power=-18)
    d.update(kw)
    return argparse.Namespace(**d)


def show_lines(sf=7, bw=812, ch=2450000, cr=1, sync=0x12, inv=0, cfo=0, gain=0, gain_max=0):
    return ["tx: ch_khz=%d sf=%d bw=%d cr=%d pre=12 crc=1 sync=0x%02x inv=%d cfo=%d" %
            (ch, sf, bw, cr, sync, inv, cfo),
            "tx: lo_mhz=2450 if_hz=0 fs_hz=4000000 gain=%d gain_max=%d amp=100 amp_i16=1600 "
            "prerender_samples=1 ring=1 valid=1" % (gain, gain_max)]


class FakeTx:
    def __init__(self, **kw):
        self.lines, self.show = [], show_lines(**kw)

    def command(self, line, **_):
        self.lines.append(line)
        return self.show if line == "slora tx show" else []


def test_payload_layout():
    assert lc.tx_seq_payload(3, 6) == bytes([3, 1, 2, 3, 4, 5])
    assert lc.tx_seq_payload(256 + 5, 2) == bytes([5, 1])
    assert lc.tx_seq_payload(0, 1) == b"\x00"


def test_parse_sxrx():
    p = lc.tx_seq_payload(1, 4)
    lines = ["SXRX 0 len=4 crc=ok rssi=-60 snr=9 data=" + p.hex(),
             "SXRX 1 len=0 crc=bad rssi=-85 snr=-3 data=",
             "SXRX 2 len=4 crc=ok rssi=-61 snr=8 data=0z",
             "noise",
             "SXRX done rx=1 crc_bad=1 hdr_bad=2 timeout=1"]
    frames, done = lc.parse_sxrx(lines)
    assert [f["crc"] for f in frames] == [True, False]
    assert frames[0]["payload"] == p and frames[0]["rssi"] == -60 and frames[0]["snr"] == 9
    assert frames[1]["rssi"] == -85 and frames[1]["payload"] == b""
    assert done == {"rx": 1, "crc_bad": 1, "hdr_bad": 2, "timeout": 1}
    assert lc.parse_sxrx([])[1] is None


def test_parse_tx_show_and_txn():
    got = lc.parse_tx_show(show_lines(cfo=-1500))
    assert got["ch_khz"] == 2450000 and got["sync"] == 0x12 and got["cfo"] == -1500
    assert got["gain"] == 0 and got["gain_max"] == 0
    txn = lc.parse_txn(["TX 0 ok samples=1 late=0 drop=0 pre=1",
                        "TXN sent=19 of 20 len=16 late_or_dropped=3 ret=0"])
    assert txn == {"sent": 19, "of": 20, "len": 16, "late_or_dropped": 3, "ret": 0}
    assert lc.parse_txn(["TX 0 fail err=-5"]) is None


def test_configure_tx_sends_gain_zero_and_accepts_match():
    tx = FakeTx()
    lc.configure_tx(tx, args(), 7, 812)
    assert tx.lines == ["slora tx cfg 2450 7 812 1", "slora tx opt 0 0 0 18 100",
                        "slora tx show"]


@pytest.mark.parametrize("kw", [dict(gain=1), dict(sf=8), dict(bw=406),
                                dict(ch=2451000), dict(cr=2), dict(sync=0x44), dict(inv=1),
                                dict(cfo=10)])
def test_configure_tx_refuses_mismatch(kw):
    with pytest.raises(lc.ToolError, match="differs"):
        lc.configure_tx(FakeTx(**kw), args(), 7, 812)


def test_configure_tx_sends_and_checks_tx_gain():
    a = args()
    a.tx_gain = 7
    tx = FakeTx(gain=7, gain_max=17)
    lc.configure_tx(tx, a, 7, 812)
    assert tx.lines[1] == "slora tx opt 7 0 0 18 100"
    with pytest.raises(lc.ToolError, match="differs"):
        lc.configure_tx(FakeTx(gain=0, gain_max=17), a, 7, 812)


def test_configure_tx_refuses_missing_gain():
    tx = FakeTx()
    tx.show = [ln.replace("gain=0 ", "").replace("gain_max=0 ", "") for ln in tx.show]
    with pytest.raises(lc.ToolError):
        lc.configure_tx(tx, args(), 7, 812)


def test_band_check():
    lc.check_tx_band("2400")
    lc.check_tx_band("2483.5")
    for f in ("2399.9", "2483.6", "5800"):
        with pytest.raises(lc.ToolError):
            lc.check_tx_band(f)


def frame(seq, length=16, rssi=-60, snr=9, crc=True, payload=None):
    p = lc.tx_seq_payload(seq, length) if payload is None else payload
    return {"idx": seq, "len": len(p), "crc": crc, "rssi": rssi, "snr": snr, "payload": p}


def test_row_all_good():
    r = lc.txper_row(7, 812, 4, [frame(i, rssi=-60 - i, snr=10 - i) for i in range(4)])
    assert (r["ok"], r["missing"], r["wrong"], r["crc_bad"]) == (4, 0, 0, 0)
    assert r["per"] == 0.0
    assert (r["rssi_min"], r["rssi_max"]) == (-63, -60) and r["rssi_mean"] == -61.5
    assert (r["snr_min"], r["snr_max"], r["snr_mean"]) == (7, 10, 8.5)


def test_row_errors_count():
    bad = bytearray(lc.tx_seq_payload(2, 16))
    bad[5] ^= 1
    frames = [frame(0), frame(0), frame(1, crc=False, payload=b""), frame(2, payload=bytes(bad)),
              frame(9)]
    r = lc.txper_row(7, 812, 10, frames, tx_sent=9, tx_late=2, hdr_bad=1)
    # ok: seq 0 and seq 9; wrong: the repeat of seq 0 and the changed payload of seq 2.
    assert r["ok"] == 2 and r["wrong"] == 2 and r["crc_bad"] == 1
    assert r["missing"] == 10 - 2 - 2 - 1
    assert r["per"] == pytest.approx(0.8)
    assert r["tx_sent"] == 9 and r["tx_late"] == 2 and r["hdr_bad"] == 1


def test_row_wrong_length_and_none():
    r = lc.txper_row(7, 812, 2, [frame(0, length=8)], length=16)
    assert r["ok"] == 0 and r["wrong"] == 1 and r["missing"] == 1
    r = lc.txper_row(7, 812, 2, [])
    assert r["per"] == 1.0 and r["rssi_mean"] is None and r["missing"] == 2
    assert "-" in lc.format_txper_row(r)


def test_csv(tmp_path):
    p = tmp_path / "o.csv"
    lc.write_txper_csv(str(p), [lc.txper_row(7, 812, 1, [frame(0)])])
    head, row = p.read_text().splitlines()
    assert head.split(",") == lc.TXPER_COLUMNS and row.startswith("7,812,1,1,1,")


def test_parser():
    a = lc.build_parser().parse_args(["--tx-port", "a", "--rx-port", "b", "txper", "--sf", "7", "8",
                                      "--bw", "812", "--tx-inv", "1", "--sx-iq", "1"])
    assert a.sf == [7, 8] and a.bw == [812] and a.tx_inv == 1 and a.sx_iq == 1 and a.n == 50


def test_parser_defaults_match_bench():
    # On the bench the SX1280 receives the S3 soft TX only with inverted iq (2026-12-09).
    a = lc.build_parser().parse_args(["--tx-port", "a", "--rx-port", "b", "txper"])
    assert a.sx_iq == 1 and a.tx_inv == 0 and a.tx_gain == 0


@pytest.mark.parametrize("n", [0, 257])
def test_n_refused_before_any_io(n):
    with pytest.raises(lc.ToolError):
        lc.cmd_txper(None, None, args(sf=[7], bw=[812], n=n))


def test_channel_refused_before_any_io():
    with pytest.raises(lc.ToolError):
        lc.cmd_txper(None, None, args(sf=[7], bw=[812], freq="2490"))


def test_board_txper(capsys):
    tx_port, rx_port = os.environ.get("LORA_TX_PORT"), os.environ.get("LORA_SXRX_PORT")
    if not (tx_port and rx_port):
        pytest.skip("LORA_TX_PORT and LORA_SXRX_PORT not set: no boards")
    pytest.importorskip("serial")
    sw = os.environ.get("LORA_SWITCH_PORT")
    a = args(sf=[7], bw=[812], n=20)
    tx = lc.open_shell(tx_port)
    rx = lc.open_shell(rx_port)
    if sw:
        lc.select_switch(lc.open_serial_quiet(sw),
                         load=int(os.environ.get("LORA_SWITCH_LOAD", "5")))
    row = lc.txper_one(tx, rx, a, 7, 812)
    print(lc.format_txper_row(row))
    assert row["per"] <= 0.1, row
