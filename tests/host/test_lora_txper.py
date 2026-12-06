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


# ---- txcal ----

def test_txcal_new_ppb_worked_example():
    # DevKitC bench: at ppb 0 its carrier ran 53.5 kHz high at 2475 MHz: FEI about -53500
    assert lc.FEI_SIGN == -1
    assert lc.txcal_new_ppb(0, -53500, "2475") == 21616
    assert lc.txcal_new_ppb(21616, 0, "2475") == 21616
    assert lc.txcal_new_ppb(21600, 1000, "2475") == 21600 - 404
    assert lc.txcal_new_ppb(0, 53500, "2475", sign=1) == 21616
    # bench 2026-12-09: 21600 ppb applied, mean FEI +292 Hz, residual 0 -> 21482
    assert lc.txcal_new_ppb(21600, 292, "2475") == 21482


def test_txcal_new_ppb_residual():
    # the LO sat 400 Hz above where it was asked: 400 Hz of the carrier error is not the crystal's
    assert lc.txcal_new_ppb(0, -53500, "2475", residual_hz=400) == round((53500 - 400) / 2.475)
    assert lc.txcal_new_ppb(1000, 0, "2475", residual_hz=-500) == 1000 + round(500 / 2.475)
    # a carrier 400 Hz high only because of the PLL: nothing to correct
    assert lc.txcal_new_ppb(1000, -400, "2475", residual_hz=400) == 1000


def test_txcal_parsers():
    got = lc.parse_sxfei(["SXRX 0 len=16 crc=ok rssi=-50 snr=9 data=00", "SXFEI seq=0 hz=-120",
                          "SXFEI seq=1 hz=53500", "SXFEI junk"])
    assert got == {0: -120, 1: 53500}
    assert lc.parse_cal_applied(["cal: applied_ppb=-42 source=stored"]) == -42
    assert lc.parse_cal_applied(["cal: stored ppb=1"]) is None


def test_txcal_stats_and_selection():
    n, mean, sd, sd_ppb = lc.txcal_stats([100, 110, 90, 100], "2450")
    assert n == 4 and mean == 100 and 8 < sd < 9 and sd_ppb < 5
    frames = [frame(0), frame(1, crc=False), frame(2, payload=b"x" * 16), frame(3)]
    fei = {0: 10, 1: 11, 2: 12, 3: 13}
    assert lc.txcal_fei(frames, fei, 20, 16) == [10, 13]


class CalTx(FakeTx):
    def __init__(self, ppb=1000, residual=0, fail=None, cfo=0):
        super().__init__(ch=2475000, cfo=cfo)
        self.ppb, self.residual, self.fail, self.source = ppb, residual, fail, "stored"

    def command(self, line, **_):
        if line.startswith("slora cal set "):
            self.lines.append(line)
            if self.fail:
                self.source = "set by hand this boot, not stored"
                self.ppb = int(line.split()[-1])
                return [self.fail]
            self.ppb = int(line.split()[-1])
            return ["cal: saved ppb=%d" % self.ppb]
        if line == "slora cal show":
            return ["cal: applied_ppb=%d source=%s" % (self.ppb, self.source)]
        if line == "slora tx show":
            if self.residual is None:
                return list(self.show)
            return [self.show[0], self.show[1] + " residual_hz=%s" % self.residual]
        return super().command(line)


def txcal_args(**kw):
    d = dict(sf=7, bw=812, n=20, store=False, fei_sign=None, switch_load=5, freq="2475")
    d.update(kw)
    return args(**d)


def run_txcal(monkeypatch, fei_hz, store=False, ppb=1000, sent=20, residual=0, fail=None, **kw):
    frames = [frame(i) for i in range(len(fei_hz))]
    rx_out = ["SXFEI seq=%d hz=%d" % (i, v) for i, v in enumerate(fei_hz)]
    monkeypatch.setattr(lc, "configure_sx", lambda *a, **k: None)
    monkeypatch.setattr(lc, "send_and_collect", lambda *a, **k: (
        frames, {"rx": len(frames)}, {"sent": sent}, rx_out))
    tx = CalTx(ppb, residual, fail, kw.get("cfo", 0))
    return tx, lc.cmd_txcal(tx, None, txcal_args(store=store, **kw))


def test_txcal_stores_only_with_flag(monkeypatch, capsys):
    tx, rc = run_txcal(monkeypatch, [-53500] * 15)
    assert rc == 0 and tx.ppb == 1000
    tx, rc = run_txcal(monkeypatch, [-53500] * 15, store=True)
    assert tx.ppb == 1000 + 21616 and "slora cal set 22616" in tx.lines
    out = capsys.readouterr().out
    assert "read back" in out and "points=0" in out and "residual_hz=0" in out


def test_txcal_removes_residual(monkeypatch):
    tx, _ = run_txcal(monkeypatch, [-53500] * 15, store=True, residual=400)
    assert tx.ppb == 1000 + round((53500 - 400) / 2.475)


def test_txcal_store_failures(monkeypatch):
    for line in ["cal: store failed: -95 (storage partition not ZMS?)",
                 "cal: applied but not stored: -5",
                 "cal: applied 5 ppb, this image cannot store it"]:
        with pytest.raises(lc.ToolError, match="failed"):
            run_txcal(monkeypatch, [-53500] * 15, store=True, fail=line)


def test_txcal_store_needs_stored_source():
    for shown in (22616, 22617):
        tx = CalTx(1000)
        tx.command = lambda line, _s=shown, **k: (
            ["cal: saved ppb=22616"] if line.startswith("slora cal set")
            else ["cal: applied_ppb=%d source=board default" % _s])
        with pytest.raises(lc.ToolError, match="not stored"):
            lc.txcal_store(tx, 22616)


def test_txcal_residual_none_or_missing(monkeypatch):
    with pytest.raises(lc.ToolError, match="no frame was transmitted"):
        run_txcal(monkeypatch, [-53500] * 15, residual="none")
    with pytest.raises(lc.ToolError, match="too old"):
        run_txcal(monkeypatch, [-53500] * 15, residual=None)


def test_txcal_store_needs_saved_line():
    tx = CalTx(22616)
    tx.source = "stored"
    tx.command = lambda line, _c=tx.command, **k: (
        [] if line.startswith("slora cal set") else _c(line, **k))
    with pytest.raises(lc.ToolError, match="cal: saved"):
        lc.txcal_store(tx, 22616)


def test_txcal_no_suggestion_without_calibration(monkeypatch, capsys):
    run_txcal(monkeypatch, [-53500] * 15, cfo=5000)
    out = capsys.readouterr().out
    assert "not a calibration" in out and "--store stores" not in out
    run_txcal(monkeypatch, [-53500] * 15, sx_iq=0)
    out = capsys.readouterr().out
    assert "not a calibration" in out and "--store stores" not in out


def test_txcal_store_guards(monkeypatch):
    with pytest.raises(lc.ToolError, match="--cfo 0"):
        run_txcal(monkeypatch, [-53500] * 15, store=True, cfo=5000)
    with pytest.raises(lc.ToolError, match="sx-iq"):
        run_txcal(monkeypatch, [-53500] * 15, store=True, sx_iq=0)
    tx, _ = run_txcal(monkeypatch, [-53500] * 15, store=True, sx_iq=0, fei_sign=-1)
    assert tx.ppb == 22616


def test_txcal_refuses_few_frames_and_spread(monkeypatch):
    with pytest.raises(lc.ToolError, match="usable frames"):
        run_txcal(monkeypatch, [100] * 5, store=True)
    with pytest.raises(lc.ToolError, match="spread"):
        run_txcal(monkeypatch, [0, 20000] * 8, store=True)


def test_txcal_parser_defaults():
    a = lc.build_parser().parse_args(["--tx-port", "a", "--rx-port", "b", "txcal"])
    assert a.cmd == "txcal" and a.sf == 7 and a.bw == 812 and a.cfo == 0 and not a.store
    assert a.fei_sign is None


def test_board_txcal(capsys):
    """On air, never --store: the mean FEI at --cfo 5000 must sit FEI_SIGN * 5000 Hz from the one
    at --cfo 0 (tx --cfo adds to the carrier; FEI = FEI_SIGN * carrier error), within 1 kHz."""
    tx_port, rx_port = os.environ.get("LORA_TX_PORT"), os.environ.get("LORA_SXRX_PORT")
    if not (tx_port and rx_port):
        pytest.skip("LORA_TX_PORT and LORA_SXRX_PORT not set: no boards")
    pytest.importorskip("serial")
    sw = os.environ.get("LORA_SWITCH_PORT")
    tx = lc.open_shell(tx_port)
    rx = lc.open_shell(rx_port)
    if sw:
        lc.select_switch(lc.open_serial_quiet(sw),
                         load=int(os.environ.get("LORA_SWITCH_LOAD", "5")))
    mean = {}
    for cfo in (0, 5000):
        m = lc.txcal_measure(tx, rx, txcal_args(n=30, cfo=cfo, sf=7, bw=203))
        mean[cfo] = sum(m["fei"]) / len(m["fei"])
    print(capsys.readouterr().out, mean)
    assert abs((mean[5000] - mean[0]) - lc.FEI_SIGN * 5000) < 1000
