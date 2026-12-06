#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prove that a pure file move did not change a firmware image.

    image_identity.py digest BUILD_DIR -o FILE.json
    image_identity.py compare OLD.json NEW.json [--require T1|T2|T3] [--allow-config SYMBOL ...]
                                                [--rename-image OLD=NEW ...]
    image_identity.py snapshot OUT_DIR [--board B ...] [--name N ...] [--app A ...] [--list]
                                       [--keep-going] [--root DIR]
    image_identity.py compare-dir OLD_DIR NEW_DIR [--require T1|T2|T3] [--allow-config SYMBOL ...]
                                                  [--map OLDFILE=NEWFILE ...]

digest records, per image of a Zephyr build dir (a plain build dir, or every sysbuild
subdirectory that has zephyr/zephyr.elf): the sha256 of zephyr.bin, the sha256 and size of each
allocated ELF section, the .config as a symbol map, the sha256 of zephyr.dts, the sha256 of the
preprocessed linker script (zephyr/linker.cmd, absolute directories dropped) and the sizes of
the ELF's function and object symbols. Needs pyelftools (the nix shell and tests/host/
requirements.txt have it).

compare gives each image the strongest level it reaches:

  T1  zephyr.bin is byte-identical: the same firmware.
  T2  every allocated section is identical but the bin is not (a header or padding differs).
  T3  config, devicetree, linker script and symbol sizes are equal, but some section content
      differs; the differing sections are listed. Data such as __FILE__ strings or build ids
      explains it, but differing executable sections need a manual look (a same-size
      constant change is also T3).
  DIFFERENT  something real changed; the changed config symbols, symbols and sections are listed.

After moving sources, path strings in the binary legitimately change (__FILE__, assert and log
messages, debug info), and so does the build directory name, so T3 is the expected result of a
move that touches files with such strings and T1 of a move that does not. Exit status is 0 when
every image reaches --require (default T2).

snapshot builds the images of nix/images.py (as default.nix's mkImage does: west build -b PLATFORM
[--sysbuild] apps/APP -- -D<extraArgs>), with fixed BUILD_VERSION and APP_BUILD_VERSION so that two
builds of one tree are identical, digests each into OUT_DIR/BOARD__NAME.json and deletes its build
dir (build-clanker/BOARD/apps-refactor-snap-NAME in the workspace). Logs: OUT_DIR/logs/. Filters
repeat (OR within a kind, AND across kinds). Run it inside the dev shell (wt.sh). Images whose
default.nix arguments come from other nix builds (the MCH2022 FPGA images, the WHY2025 P4 images
that embed the C6 image) are skipped. MicroPython images (micropython, multiapp) get default.nix's
writable LVGL copy (build-clanker/apps-refactor-snap-lvgl, deleted afterwards) and MICROPY_MPYCROSS
(built into a scratch dir if the MicroPython checkout has none, deleted at the end; the digest of
those images records the binary's path and sha256 as "mpy_cross"). An image that fails prints a
FAILED line; with --keep-going the next one still runs. A filter matching nothing, or any failure,
exits 1. The snapshot is release-equivalent, not bit-identical to the nix release: the
environment (nix store paths, ZEPHYR_MODULES order and contents beyond the LVGL swap) differs, so
compare two snapshots of this script, never a snapshot against a nix-built image.

compare-dir compares the files of two snapshot directories by name (--map renames a file), one
line per image file (its worst image level), exit 1 if one is below --require or missing, or if a
directory is missing or has no *.json (nothing was compared).
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
# <workspace>/wt/<stream>/zsdr or <workspace>/zsdr (the checkout dir may still be named esp-sdr-zephyr; only the depth matters).
WS = REPO.parents[2] if REPO.parent.parent.name == "wt" else REPO.parent
BUILD_VERSION = "snapshot"
FPGA_APPS = {"micropython", "fpga_demo", "osmosdr"}  # need a gateware bitstream (default.nix fpgaImages)
C6_CARRIERS = {"micropython", "pcap", "osmosdr"}  # default.nix c6Carriers

LEVELS = {"DIFFERENT": 0, "T3": 1, "T2": 2, "T1": 3}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read_config(path):
    """A .config as {SYMBOL: value}; a `# CONFIG_X is not set` line is "n"."""
    config = {}
    for line in path.read_text().splitlines():
        m = re.fullmatch(r"(?:CONFIG_)?(\w+)=(.*)", line) if not line.startswith("#") else \
            re.fullmatch(r"# CONFIG_(\w+) is not set", line)
        if m:
            config[m.group(1)] = m.group(2) if line[0] != "#" else "n"
    return dict(sorted(config.items()))


def normalise_linker(text):
    """Drop the directories of absolute paths, which differ per build dir and checkout."""
    return re.sub(r"(?<![\w.:])/(?:[\w.+@-]+/)+", "", text)


def normalise_dts(text):
    """Drop all /* ... */ comments: dtlib's "defined in <path>:<line>" ones hold file paths."""
    return re.sub(r"/\*.*?\*/", "", text, flags=re.S)


def elf_facts(path):
    """Allocated sections {name: {sha256, size}} and symbol sizes {name: [sizes]} of an ELF."""
    from elftools.elf.elffile import ELFFile
    sections, symbols = {}, {}
    with open(path, "rb") as f:
        elf = ELFFile(f)
        for sec in elf.iter_sections():
            if sec["sh_flags"] & 2 and sec.name:  # SHF_ALLOC
                nobits = sec["sh_type"] == "SHT_NOBITS"
                sections[sec.name] = {"sha256": "" if nobits else sha256(sec.data()),
                                      "size": sec["sh_size"]}
        symtab = elf.get_section_by_name(".symtab")
        for sym in symtab.iter_symbols() if symtab else ():
            if sym["st_info"]["type"] in ("STT_FUNC", "STT_OBJECT"):
                symbols.setdefault(sym.name, []).append(sym["st_size"])
    return dict(sorted(sections.items())), {k: sorted(v) for k, v in sorted(symbols.items())}


def digest_image(d):
    zephyr = d / "zephyr"
    sections, symbols = elf_facts(zephyr / "zephyr.elf")
    one = lambda name, fn=lambda p: sha256(p.read_bytes()): \
        fn(zephyr / name) if (zephyr / name).exists() else None
    return {
        "bin": one("zephyr.bin"),
        "sections": sections,
        "config": read_config(zephyr / ".config") if (zephyr / ".config").exists() else {},
        "dts": one("zephyr.dts", lambda p: sha256(normalise_dts(p.read_text()).encode())),
        "linker": one("linker.cmd", lambda p: sha256(normalise_linker(p.read_text()).encode())),
        "symbols": symbols,
    }


def digest(build_dir):
    """{image dir name: facts}; "." is a plain build dir."""
    build = Path(build_dir)
    dirs = [build] if (build / "zephyr/zephyr.elf").exists() else \
        sorted(p for p in build.iterdir() if (p / "zephyr/zephyr.elf").exists())
    if not dirs:
        sys.exit(f"{build}: no image with zephyr/zephyr.elf")
    return {"." if d == build else d.name: digest_image(d) for d in dirs}


def diff_maps(old, new):
    return sorted(k for k in old.keys() | new.keys() if old.get(k) != new.get(k))


def compare_image(old, new, allow=()):
    """(level, [detail lines]) of one image."""
    if old["bin"] is not None and old["bin"] == new["bin"]:
        return "T1", []
    sections = diff_maps(old["sections"], new["sections"])
    if not sections:
        return "T2", []
    changed = diff_maps(old["config"], new["config"])
    config = [k for k in changed if k not in allow]
    details = [f"config {k}: {old['config'].get(k)} -> {new['config'].get(k)}" for k in config]
    allowed = [f"allowed: {k} {old['config'].get(k)} -> {new['config'].get(k)}"
               for k in changed if k in allow]
    if old["dts"] != new["dts"]:
        details.append("devicetree (zephyr.dts) differs")
    if old["linker"] != new["linker"]:
        details.append("linker script (linker.cmd) differs")
    details += [f"symbol {k}: {old['symbols'].get(k)} -> {new['symbols'].get(k)}"
                for k in diff_maps(old["symbols"], new["symbols"])]
    level = "DIFFERENT" if details else "T3"
    return level, details + allowed + [f"section {k} differs" for k in sections]


def compare(old, new, allow=(), rename=None):
    """{image: (level, details)} for the images of OLD (a digest's dict), NEW renamed by RENAME
    ({old name: new name})."""
    rename = rename or {}
    result, used = {}, set()
    for name in sorted(old):
        other = rename.get(name, name)
        used.add(other)
        if other not in new:
            result[name] = ("DIFFERENT", ["image missing in NEW"])
        else:
            result[name] = compare_image(old[name], new[other], allow)
    for name in sorted(set(rename) - set(old)):
        result[name] = ("DIFFERENT", [f"--rename-image {name}={rename[name]}: no such image in OLD"])
    for name in sorted(set(new) - used):
        result[name] = ("DIFFERENT", ["image only in NEW"])
    return result


def select_images(images, boards=(), names=(), apps=()):
    """The images (list_images dicts) that match every given filter kind."""
    return [i for i in images
            if (not boards or i["board"] in boards) and (not names or i["name"] in names)
            and (not apps or i["app"] in apps)]


def needs_nix_artifact(img):
    """Whether default.nix's imageArgs adds an argument built by another derivation."""
    return (img["board"] == "mch2022" and img["app"] in FPGA_APPS) or \
        (img["board"] == "why2025_badge" and img["chip"] == "esp32p4" and img["name"] in C6_CARRIERS)


def list_images(root="apps"):
    sys.dont_write_bytecode = True  # do not leave __pycache__ in nix/
    sys.path.insert(0, str(REPO / "nix"))
    import images
    return images.list_images(REPO / root)


def uses_micropython(img):
    """default.nix usesMicropython: the images that build MicroPython (and maybe the LVGL binding)."""
    return img["app"] in ("micropython", "multiapp")


def mpy_scratch():
    return WS / "build-clanker/apps-refactor-snap-mpy-cross"


def mpy_cross():
    """A mpy-cross binary: the one the MicroPython port left in its checkout, else one built into
    a scratch dir (default.nix builds it from the pinned MicroPython: its mpy-cross derivation);
    snapshot deletes the scratch dir at the end."""
    src = WS / "modules/micropython/mpy-cross"
    if (src / "build/mpy-cross").exists():
        return src / "build/mpy-cross"
    build = mpy_scratch()
    subprocess.run(["make", "-C", str(src), f"BUILD={build}", "-j4"], check=True,
                   stdout=subprocess.DEVNULL)
    return build / "mpy-cross"


def build_command(img, build_dir, modules=None, root="apps"):
    """The west build command line of default.nix's mkImage (buildCommand), run from the workspace."""
    cmd = ["west", "build", "-d", str(build_dir), "-b", img["platform"]]
    cmd.append("--sysbuild" if img["sysbuild"] else "--no-sysbuild")
    cmd += [str(REPO / root / img["app"]), "-o=-j4", "--", f"-DBUILD_VERSION={BUILD_VERSION}",
            f"-DAPP_BUILD_VERSION={BUILD_VERSION}"]
    cmd += [f"-D{a}" for a in img["extraArgs"]]
    if modules:
        cmd.append(f"-DZEPHYR_MODULES={modules}")
    return cmd


def west_modules():
    """The module list for ZEPHYR_MODULES when the environment has none (nix shell sets it)."""
    r = subprocess.run(["west", "list", "-f", "{abspath}"], cwd=WS, capture_output=True, text=True)
    mods = [m for m in r.stdout.split("\n") if m.strip()]
    if r.returncode != 0 or not mods:
        raise RuntimeError("ZEPHYR_MODULES is unset and `west list` failed: "
                           + (r.stderr.strip() or "no output"))
    return mods


def run_build(cmd, log, env=None):
    """Run CMD holding a build slot (tmp/buildslot.sh, as wt.sh does), output into LOG."""
    slot = WS / "tmp/buildslot.sh"
    full = ([str(slot)] if slot.exists() else []) + ["nice", "-n", "10"] + cmd
    with open(log, "w") as f:
        return subprocess.run(full, cwd=WS, stdout=f, stderr=subprocess.STDOUT,
                              env={**os.environ, **(env or {})}).returncode


def snapshot(out, selection, keep_going=False, build=run_build, root="apps"):
    """Build, digest and delete each image of SELECTION; returns the number of failures."""
    out = Path(out)
    (out / "logs").mkdir(parents=True, exist_ok=True)
    failed = 0
    try:
        for img in selection:
            key = f"{img['board']}__{img['name']}"
            log = out / "logs" / f"{key}.log"
            if needs_nix_artifact(img):
                print(f"SKIPPED {key} (needs an artifact of another nix build)")
                continue
            (out / f"{key}.json").unlink(missing_ok=True)  # no stale digest after a failure
            build_dir = WS / "build-clanker" / img["board"] / f"apps-refactor-snap-{img['name']}"
            lvgl = WS / "build-clanker/apps-refactor-snap-lvgl"
            for d in (build_dir, lvgl):
                shutil.rmtree(d, ignore_errors=True)
            try:
                modules = env = mpy = None
                if uses_micropython(img):
                    # default.nix writableLvgl/lvglArg/MICROPY_MPYCROSS: a writable copy of LVGL at
                    # a fixed path (it ends up in the binary), put into ZEPHYR_MODULES in its place.
                    real = os.path.realpath(WS / "modules/lib/gui/lvgl")
                    shutil.copytree(real, lvgl, symlinks=True,
                                    ignore=shutil.ignore_patterns(".git"))
                    for top, dirs, files in os.walk(lvgl):
                        for n in dirs + files:
                            path = os.path.join(top, n)
                            if not os.path.islink(path):
                                os.chmod(path, 0o755 if os.path.isdir(path) else 0o644)
                    mods = [m for m in os.environ["ZEPHYR_MODULES"].split(";") if m] \
                        if os.environ.get("ZEPHYR_MODULES") else west_modules()
                    swapped = [m for m in mods if os.path.realpath(m) == real]
                    if len(swapped) != 1:
                        raise RuntimeError(f"expected exactly one ZEPHYR_MODULES entry for {real}, "
                                           f"found {len(swapped)}")
                    modules = ";".join(str(lvgl) if os.path.realpath(m) == real else m
                                       for m in mods)
                    mpy = Path(mpy_cross())
                    env = {"MICROPY_MPYCROSS": str(mpy)}
                if build(build_command(img, build_dir, modules, root), log, env) != 0:
                    raise RuntimeError("west build failed")
                data = digest(build_dir)
                if mpy:
                    for facts in data.values():
                        facts["mpy_cross"] = {"path": str(mpy), "sha256": sha256(mpy.read_bytes())}
                (out / f"{key}.json").write_text(json.dumps(data, indent=1) + "\n")
                print(f"ok {key} ({', '.join(data)})", flush=True)
            except Exception as e:  # SystemExit/KeyboardInterrupt still abort
                failed += 1
                print(f"FAILED {key}: {type(e).__name__}: {e}; log {log}", flush=True)
                if not keep_going:
                    break
            finally:
                for d in (build_dir, lvgl):
                    shutil.rmtree(d, ignore_errors=True)
    finally:
        shutil.rmtree(mpy_scratch(), ignore_errors=True)
    return failed


def compare_dir(old_dir, new_dir, require="T2", allow=(), mapping=None):
    """([(file, level, details)], ok) of the .json files of two snapshot dirs."""
    mapping = mapping or {}
    for label, d in (("OLD", old_dir), ("NEW", new_dir)):
        if not Path(d).is_dir() or not any(Path(d).glob("*.json")):
            raise ValueError(f"{label} {d}: not a directory or has no *.json, nothing to compare")
    old = {p.name for p in Path(old_dir).glob("*.json")}
    new = {p.name for p in Path(new_dir).glob("*.json")}
    rows, used = [], set()
    for name in sorted(old):
        other = mapping.get(name, name)
        used.add(other)
        if other not in new:
            rows.append((name, "MISSING", [f"{other} not in NEW"]))
            continue
        res = compare(json.loads((Path(old_dir) / name).read_text()),
                      json.loads((Path(new_dir) / other).read_text()), allow)
        level = min((lv for lv, _ in res.values()), key=LEVELS.get)
        rows.append((name, level, [f"{img}: {d}" for img, (lv, ds) in res.items()
                                   if lv != "T1" for d in ([lv] + ds)]))
    for name in sorted(set(mapping) - old):
        rows.append((name, "MISSING", [f"--map {name}: not in OLD"]))
    for name in sorted(new - used):
        rows.append((name, "MISSING", ["only in NEW"]))
    ok = all(lv in LEVELS and LEVELS[lv] >= LEVELS[require] for _, lv, _ in rows)
    return rows, ok


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("digest")
    d.add_argument("build_dir")
    d.add_argument("-o", "--output", required=True)
    c = sub.add_parser("compare")
    c.add_argument("old")
    c.add_argument("new")
    c.add_argument("--require", choices=["T1", "T2", "T3"], default="T2")
    c.add_argument("--allow-config", action="extend", nargs="+", default=[], metavar="SYMBOL")
    c.add_argument("--rename-image", action="extend", nargs="+", default=[], metavar="OLD=NEW")
    sn = sub.add_parser("snapshot")
    sn.add_argument("out_dir")
    for kind in ("board", "name", "app"):
        sn.add_argument(f"--{kind}", action="append", default=[])
    sn.add_argument("--list", action="store_true")
    sn.add_argument("--keep-going", action="store_true")
    sn.add_argument("--root", default="apps", help="image source dir relative to the repo")
    cd = sub.add_parser("compare-dir")
    cd.add_argument("old_dir")
    cd.add_argument("new_dir")
    cd.add_argument("--require", choices=["T1", "T2", "T3"], default="T2")
    cd.add_argument("--allow-config", action="extend", nargs="+", default=[], metavar="SYMBOL")
    cd.add_argument("--map", action="extend", nargs="+", default=[], metavar="OLDFILE=NEWFILE")
    args = ap.parse_args(argv)
    if args.cmd == "snapshot":
        sel = select_images(list_images(args.root), args.board, args.name, args.app)
        if not sel:
            print("no image selected")
            return 1
        if args.list:
            for i in sel:
                print(f"{i['board']} {i['name']} app={i['app']} sysbuild={i['sysbuild']} "
                      f"args={i['extraArgs']}")
            return 0
        return 1 if snapshot(args.out_dir, sel, args.keep_going, root=args.root) else 0
    if args.cmd == "compare-dir":
        if any("=" not in m for m in args.map):
            ap.error("--map takes OLDFILE=NEWFILE")
        try:
            rows, ok = compare_dir(args.old_dir, args.new_dir, args.require,
                                   set(args.allow_config), dict(m.split("=", 1) for m in args.map))
        except ValueError as e:
            print(f"FAILED: {e}")
            return 1
        for name, level, details in rows:
            print(f"{level:9} {name}")
            for line in details:
                print(f"            {line}")
        counts = {lv: sum(r[1] == lv for r in rows) for lv in dict.fromkeys(r[1] for r in rows)}
        print(f"{len(rows)} images, {counts}, required {args.require}: {'ok' if ok else 'FAILED'}")
        return 0 if ok else 1
    if args.cmd == "digest":
        Path(args.output).write_text(json.dumps(digest(args.build_dir), indent=1) + "\n")
        return 0
    if any("=" not in r for r in args.rename_image):
        ap.error("--rename-image takes OLD=NEW")
    rename = dict(r.split("=", 1) for r in args.rename_image)
    old, new = (json.loads(Path(p).read_text()) for p in (args.old, args.new))
    ok = True
    for name, (level, details) in compare(old, new, set(args.allow_config), rename).items():
        print(f"{level:9} {name}")
        for line in details:
            print(f"            {line}")
        ok &= LEVELS[level] >= LEVELS[args.require]
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
