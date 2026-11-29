# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/image_identity.py: the comparison levels on synthetic digests."""

import copy
from pathlib import Path

from conftest import load

ii = load("scripts/image_identity.py")


def image(**changes):
    base = {
        "bin": "aa",
        "sections": {".text": {"sha256": "t", "size": 10}, ".rodata": {"sha256": "r", "size": 4}},
        "config": {"A": "y", "B": "5"},
        "dts": "d",
        "linker": "l",
        "symbols": {"main": [8], "buf": [64]},
    }
    base.update(changes)
    return base


def level(old, new, **kw):
    return ii.compare({".": old}, {".": new}, **kw)["."]


def test_equal_is_t1():
    assert level(image(), image()) == ("T1", [])


def test_bin_differs_sections_equal_is_t2():
    assert level(image(), image(bin="bb")) == ("T2", [])


def test_section_content_differs_only_is_t3():
    new = image(bin="bb", sections={".text": {"sha256": "t", "size": 10},
                                    ".rodata": {"sha256": "x", "size": 4}})
    assert level(image(), new) == ("T3", ["section .rodata differs"])


def test_config_differs_unless_allowed():
    new = image(bin="bb", config={"A": "y", "B": "6"},
                sections={".text": {"sha256": "x", "size": 10}, ".rodata": {"sha256": "r", "size": 4}})
    lvl, details = level(image(), new)
    assert lvl == "DIFFERENT" and "config B: 5 -> 6" in details
    assert level(image(), new, allow={"B"})[0] == "T3"


def test_symbol_size_changed():
    new = image(bin="bb", symbols={"main": [12], "buf": [64]},
                sections={".text": {"sha256": "x", "size": 14}, ".rodata": {"sha256": "r", "size": 4}})
    lvl, details = level(image(), new)
    assert lvl == "DIFFERENT" and "symbol main: [8] -> [12]" in details


def test_renamed_image():
    old, new = {"app": image()}, {"app2": copy.deepcopy(image())}
    assert ii.compare(old, new)["app"][0] == "DIFFERENT"
    assert ii.compare(old, new, rename={"app": "app2"}) == {"app": ("T1", [])}


def test_normalise_linker_drops_directories():
    a = ii.normalise_linker('INCLUDE "/home/x/build-a/zephyr/y.ld" /* ok */ a / b')
    b = ii.normalise_linker('INCLUDE "/tmp/other/zephyr/y.ld" /* ok */ a / b')
    assert a == b


def test_read_config(tmp_path):
    p = tmp_path / ".config"
    p.write_text("# comment\nCONFIG_A=y\n# CONFIG_B is not set\nCONFIG_C=\"s\"\n")
    assert ii.read_config(p) == {"A": "y", "B": "n", "C": '"s"'}


DTS_A = "/ {\n\t/* node '/x' defined in a/x.dts:3 */\n\tx {\n\t\t/* in a/x.dts:4 */\n\t\tp = <1>;\n\t};\n};\n"
DTS_B = DTS_A.replace("a/x.dts", "moved/y.dts")


def test_dts_comments_ignored_real_change_not():
    assert ii.normalise_dts(DTS_A) == ii.normalise_dts(DTS_B)
    assert ii.normalise_dts(DTS_A) != ii.normalise_dts(DTS_A.replace("<1>", "<2>"))


def test_normalise_linker_keeps_real_difference():
    assert ii.normalise_linker("a /dir/x.ld") != ii.normalise_linker("a /dir/y.ld")


def test_allowed_config_is_reported():
    new = image(bin="bb", config={"A": "y", "B": "6"})
    new["sections"] = {".text": {"sha256": "x", "size": 10}, ".rodata": {"sha256": "r", "size": 4}}
    lvl, details = level(image(), new, allow={"B"})
    assert lvl == "T3" and "allowed: B 5 -> 6" in details and "section .text differs" in details


def test_image_only_in_new_and_bad_rename():
    res = ii.compare({"a": image()}, {"a": image(), "b": image()})
    assert res["b"] == ("DIFFERENT", ["image only in NEW"])
    res = ii.compare({"a": image()}, {"a": image(), "c": image()}, rename={"zz": "c"})
    assert res["zz"][0] == "DIFFERENT" and res["c"][0] == "DIFFERENT"


def fake_build(root, with_bin=True):
    z = root / "zephyr"
    z.mkdir(parents=True)
    (z / "zephyr.elf").write_bytes(b"")
    (z / "zephyr.dts").write_text(DTS_A)
    (z / "linker.cmd").write_text("INCLUDE /tmp/q/a.ld")
    (z / ".config").write_text("CONFIG_A=y\n")
    if with_bin:
        (z / "zephyr.bin").write_bytes(b"fw")


def test_digest_plain_and_sysbuild(tmp_path, monkeypatch):
    monkeypatch.setattr(ii, "elf_facts", lambda p: ({".text": {"sha256": "t", "size": 1}}, {"f": [4]}))
    plain = tmp_path / "plain"
    fake_build(plain)
    d = ii.digest(plain)
    assert list(d) == ["."] and d["."]["config"] == {"A": "y"} and d["."]["symbols"] == {"f": [4]}
    sysb = tmp_path / "sysb"
    fake_build(sysb / "app")
    fake_build(sysb / "mcuboot")
    (sysb / "empty").mkdir()
    assert list(ii.digest(sysb)) == ["app", "mcuboot"]
    assert ii.digest(sysb)["app"] == d["."]


def test_main_exit_status(tmp_path):
    a, b = tmp_path / "a.json", tmp_path / "b.json"
    import json
    a.write_text(json.dumps({".": image()}))
    b.write_text(json.dumps({".": image(bin="bb")}))
    assert ii.main(["compare", str(a), str(b)]) == 0
    assert ii.main(["compare", str(a), str(b), "--require", "T1"]) == 1


IMGS = [
    {"board": "b1", "name": "n1", "app": "a1", "platform": "b1/soc", "chip": "soc",
     "sysbuild": False, "extraArgs": ["CONFIG_X=y"]},
    {"board": "b1", "name": "n2", "app": "a2", "platform": "b1/soc", "chip": "soc",
     "sysbuild": True, "extraArgs": []},
    {"board": "b2", "name": "n1", "app": "a1", "platform": "b2/soc", "chip": "soc",
     "sysbuild": False, "extraArgs": []},
]


def test_select_images():
    sel = lambda **kw: [(i["board"], i["name"]) for i in ii.select_images(IMGS, **kw)]
    assert len(sel()) == 3
    assert sel(boards=["b1"]) == [("b1", "n1"), ("b1", "n2")]
    assert sel(boards=["b1", "b2"], names=["n1"]) == [("b1", "n1"), ("b2", "n1")]
    assert sel(apps=["a2"], boards=["b2"]) == []


def test_build_command_mirrors_release():
    cmd = ii.build_command(IMGS[1], "/d")
    assert cmd[:6] == ["west", "build", "-d", "/d", "-b", "b1/soc"] and "--sysbuild" in cmd
    cmd = ii.build_command(IMGS[0], "/d")
    assert "--sysbuild" not in cmd and "--no-sysbuild" in cmd and cmd[-1] == "-DCONFIG_X=y"
    assert "-DBUILD_VERSION=snapshot" in cmd and "-DAPP_BUILD_VERSION=snapshot" in cmd


def test_build_command_root():
    cmd = ii.build_command(IMGS[0], "/d", root="tests/bench")
    assert str(ii.REPO / "tests/bench" / IMGS[0]["app"]) in cmd
    assert str(ii.REPO / "apps" / IMGS[0]["app"]) not in cmd


def test_main_snapshot_root(tmp_path, monkeypatch):
    seen = []
    monkeypatch.setattr(ii, "list_images", lambda root="apps": seen.append(root) or IMGS)
    assert ii.main(["snapshot", str(tmp_path / "o"), "--list", "--root", "tests/bench"]) == 0
    assert ii.main(["snapshot", str(tmp_path / "o"), "--list"]) == 0
    assert seen == ["tests/bench", "apps"]


def test_main_snapshot_passes_root_to_snapshot(tmp_path, monkeypatch):
    calls = []
    monkeypatch.setattr(ii, "list_images", lambda root="apps": IMGS)
    monkeypatch.setattr(ii, "snapshot", lambda out, sel, kg, **kw: calls.append(kw) or 0)
    assert ii.main(["snapshot", str(tmp_path / "o"), "--root", "tests/bench"]) == 0
    assert ii.main(["snapshot", str(tmp_path / "o")]) == 0
    assert calls == [{"root": "tests/bench"}, {"root": "apps"}]


def test_snapshot_naming_and_cleanup(tmp_path, monkeypatch):
    monkeypatch.setattr(ii, "WS", tmp_path / "ws")
    monkeypatch.setattr(ii, "digest", lambda d: {".": image()})
    seen = []

    def build(cmd, log, env=None):
        d = Path(cmd[cmd.index("-d") + 1])
        d.mkdir(parents=True)
        seen.append(d)
        return 1 if "n2" in d.name else 0

    out = tmp_path / "out"
    assert ii.snapshot(out, IMGS, keep_going=True, build=build) == 1
    assert sorted(p.name for p in out.glob("*.json")) == ["b1__n1.json", "b2__n1.json"]
    assert all(not d.exists() for d in seen)
    assert seen[0].name == "apps-refactor-snap-n1" and seen[0].parent.name == "b1"
    assert ii.snapshot(tmp_path / "o2", IMGS, build=build) == 1
    assert not (tmp_path / "o2/b2__n1.json").exists()  # stopped at the failure


def write_dir(path, **files):
    import json
    path.mkdir()
    for name, data in files.items():
        (path / f"{name}.json").write_text(json.dumps(data))


def test_compare_dir_pairing_missing_map(tmp_path):
    write_dir(tmp_path / "o", a={".": image()}, b={".": image()}, c={".": image()})
    write_dir(tmp_path / "n", a={".": image()}, b={".": image(bin="bb")}, c2={".": image()},
              d={".": image()})
    rows, ok = ii.compare_dir(tmp_path / "o", tmp_path / "n", "T2", mapping={"c.json": "c2.json"})
    got = {n: lv for n, lv, _ in rows}
    assert got == {"a.json": "T1", "b.json": "T2", "c.json": "T1", "d.json": "MISSING"} and not ok
    rows, ok = ii.compare_dir(tmp_path / "o", tmp_path / "n", "T2")
    assert {n: lv for n, lv, _ in rows}["c.json"] == "MISSING"
    write_dir(tmp_path / "m", a={".": image()})
    assert ii.compare_dir(tmp_path / "o", tmp_path / "m", "T1")[0][1][1] == "MISSING"
    assert ii.compare_dir(tmp_path / "m", tmp_path / "m", "T1")[1]
    assert not ii.compare_dir(tmp_path / "o", tmp_path / "n", "T1")[1]


def test_compare_dir_nothing_compared_fails(tmp_path, capsys):
    import pytest
    write_dir(tmp_path / "o", a={".": image()})
    (tmp_path / "empty").mkdir()
    for old, new in ((tmp_path / "o", tmp_path / "empty"), (tmp_path / "empty", tmp_path / "o"),
                     (tmp_path / "o", tmp_path / "nope")):
        with pytest.raises(ValueError):
            ii.compare_dir(old, new)
        assert ii.main(["compare-dir", str(old), str(new)]) == 1
    assert "nothing to compare" in capsys.readouterr().out


def test_main_compare_dir(tmp_path, capsys):
    write_dir(tmp_path / "o", a={".": image()}, b={".": image()})
    write_dir(tmp_path / "n", a={".": image()}, b2={".": image(bin="bb")})
    o, n = str(tmp_path / "o"), str(tmp_path / "n")
    assert ii.main(["compare-dir", o, n]) == 1  # b.json missing
    out = capsys.readouterr().out
    assert "MISSING" in out and "3 images" in out and "FAILED" in out
    assert ii.main(["compare-dir", o, n, "--map", "b.json=b2.json"]) == 0
    assert ii.main(["compare-dir", o, n, "--map", "b.json=b2.json", "--require", "T1"]) == 1
    assert "required T1: FAILED" in capsys.readouterr().out
    import pytest
    with pytest.raises(SystemExit) as e:
        ii.main(["compare-dir", o, n, "--map", "nonsense"])
    assert e.value.code == 2


def test_main_snapshot_list_and_exit(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(ii, "list_images", lambda root="apps": IMGS)
    assert ii.main(["snapshot", str(tmp_path / "o"), "--list", "--board", "b1"]) == 0
    out = capsys.readouterr().out
    assert "b1 n1" in out and "b1 n2" in out and "b2" not in out
    assert not (tmp_path / "o").exists()
    assert ii.main(["snapshot", str(tmp_path / "o"), "--board", "zzz"]) == 1
    assert "no image selected" in capsys.readouterr().out
    assert ii.main(["snapshot", str(tmp_path / "o"), "--board", "zzz", "--list"]) == 1
    calls = []
    monkeypatch.setattr(ii, "snapshot", lambda out, sel, kg, **kw: calls.append((len(sel), kg)) or 2)
    assert ii.main(["snapshot", str(tmp_path / "o"), "--app", "a1", "--keep-going"]) == 1
    assert calls == [(2, True)]
    monkeypatch.setattr(ii, "snapshot", lambda out, sel, kg, **kw: 0)
    assert ii.main(["snapshot", str(tmp_path / "o"), "--app", "a1"]) == 0


def test_snapshot_exception_cleans_up_and_keeps_going(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(ii, "WS", tmp_path / "ws")
    monkeypatch.setattr(ii, "digest", lambda d: {".": image()})
    seen = []

    def build(cmd, log, env=None):
        d = Path(cmd[cmd.index("-d") + 1])
        d.mkdir(parents=True)
        seen.append(d)
        if "n2" in d.name:
            raise KeyError("boom")
        return 0

    assert ii.snapshot(tmp_path / "o", IMGS, keep_going=True, build=build) == 1
    out = capsys.readouterr().out
    assert "FAILED b1__n2: KeyError" in out and "ok b2__n1" in out
    assert all(not d.exists() for d in seen)
    assert ii.snapshot(tmp_path / "o2", IMGS, build=build) == 1
    assert not (tmp_path / "o2/b2__n1.json").exists()


def test_snapshot_removes_stale_digest(tmp_path, monkeypatch):
    monkeypatch.setattr(ii, "WS", tmp_path / "ws")
    out = tmp_path / "out"
    out.mkdir()
    (out / "b1__n1.json").write_text("{}")
    assert ii.snapshot(out, IMGS[:1], build=lambda cmd, log, env=None: 1) == 1
    assert not (out / "b1__n1.json").exists()


def test_snapshot_skips_nix_artifact_images(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(ii, "WS", tmp_path / "ws")
    img = dict(IMGS[0], board="mch2022", app="fpga_demo")
    built = []
    assert ii.snapshot(tmp_path / "o", [img], build=lambda *a, **k: built.append(1) or 0) == 0
    assert "SKIPPED mch2022__n1" in capsys.readouterr().out and not built


def mp_setup(tmp_path, monkeypatch, modules="ENTRY"):
    ws = tmp_path / "ws"
    lv = ws / "modules/lib/gui/lvgl"
    (lv / "src").mkdir(parents=True)
    (lv / ".git").mkdir()
    (lv / ".git/HEAD").write_text("x")
    (lv / "src/a.c").write_text("a")
    (lv / "link").symlink_to("/nonexistent")
    monkeypatch.setattr(ii, "WS", ws)
    mpy = tmp_path / "mpy-cross"
    mpy.write_bytes(b"bin")
    monkeypatch.setattr(ii, "mpy_cross", lambda: mpy)
    monkeypatch.setattr(ii, "digest", lambda d: {".": image()})
    if modules is None:
        monkeypatch.delenv("ZEPHYR_MODULES", raising=False)
    else:
        monkeypatch.setenv("ZEPHYR_MODULES", modules.replace("ENTRY", str(lv)))
    return ws, lv, mpy


MP = dict(IMGS[0], app="micropython", name="mp", sysbuild=False)


def test_snapshot_micropython_path(tmp_path, monkeypatch):
    ws, lv, mpy = mp_setup(tmp_path, monkeypatch, "/m/a;ENTRY;/m/b")
    seen = {}

    def build(cmd, log, env=None):
        copy_ = ws / "build-clanker/apps-refactor-snap-lvgl"
        seen["mod"] = [c for c in cmd if c.startswith("-DZEPHYR_MODULES=")][0]
        seen["env"] = env
        seen["files"] = sorted(p.name for p in copy_.rglob("*"))
        seen["mode"] = (copy_ / "src/a.c").stat().st_mode & 0o777
        return 0

    out = tmp_path / "out"
    assert ii.snapshot(out, [MP], build=build) == 0
    copy_ = str(ws / "build-clanker/apps-refactor-snap-lvgl")
    assert seen["mod"] == f"-DZEPHYR_MODULES=/m/a;{copy_};/m/b"
    assert seen["env"] == {"MICROPY_MPYCROSS": str(mpy)}
    assert ".git" not in seen["files"] and "HEAD" not in seen["files"] and "a.c" in seen["files"]
    assert seen["mode"] == 0o644
    import json
    data = json.loads((out / "b1__mp.json").read_text())
    assert data["."]["mpy_cross"] == {"path": str(mpy), "sha256": ii.sha256(b"bin")}
    assert not Path(copy_).exists() and (lv / "src/a.c").exists()


def test_snapshot_micropython_cleanup_on_failure_and_scratch(tmp_path, monkeypatch, capsys):
    ws, lv, mpy = mp_setup(tmp_path, monkeypatch, "ENTRY")
    ii.mpy_scratch().mkdir(parents=True)
    assert ii.snapshot(tmp_path / "o", [MP], build=lambda *a, **k: 1) == 1
    assert "FAILED b1__mp" in capsys.readouterr().out
    assert not (ws / "build-clanker/apps-refactor-snap-lvgl").exists()
    assert not ii.mpy_scratch().exists()


def test_snapshot_micropython_module_swap_must_be_unique(tmp_path, monkeypatch, capsys):
    ws, lv, mpy = mp_setup(tmp_path, monkeypatch, "/m/a")
    built = []
    assert ii.snapshot(tmp_path / "o", [MP], build=lambda *a, **k: built.append(1) or 0) == 1
    assert "found 0" in capsys.readouterr().out and not built
    monkeypatch.setenv("ZEPHYR_MODULES", f"{lv};{lv}")
    assert ii.snapshot(tmp_path / "o", [MP], build=lambda *a, **k: built.append(1) or 0) == 1
    assert "found 2" in capsys.readouterr().out and not built
    assert not (ws / "build-clanker/apps-refactor-snap-lvgl").exists()


def test_snapshot_micropython_modules_from_west(tmp_path, monkeypatch, capsys):
    ws, lv, mpy = mp_setup(tmp_path, monkeypatch, None)
    monkeypatch.setattr(ii, "west_modules", lambda: ["/m/a", str(lv)])
    got = []
    assert ii.snapshot(tmp_path / "o", [MP], build=lambda c, l, e=None: got.append(c) or 0) == 0
    assert any(a.startswith("-DZEPHYR_MODULES=/m/a;") for a in got[0])

    def fail():
        raise RuntimeError("ZEPHYR_MODULES is unset and `west list` failed: x")

    monkeypatch.setattr(ii, "west_modules", fail)
    assert ii.snapshot(tmp_path / "o", [MP], build=lambda *a, **k: 0) == 1
    assert "west list" in capsys.readouterr().out
