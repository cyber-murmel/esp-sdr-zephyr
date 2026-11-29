# SPDX-License-Identifier: GPL-3.0-or-later
#
# nix-build: every released image of apps/*/sample.yaml by board (result/<board>/<app>/, see
# nix/collect.py) and the host tools (result/bin, the esdr SoapySDR module in result/lib).
#
# The firmware builds from this repo as it is on disk and the other west projects at the
# revisions in west2nix.toml, fetched from their remotes, and their blobs. After
# a west.yml change, run `west2nix` (in the shell) and commit west2nix.toml. One image is one
# derivation: nix-build -A firmware.xiao_esp32s3.osmosdr builds just that one.
#
# Attributes: firmware, firmwareByBoard (one board's images in one result, as the release builds
# them), gateware (the MCH2022 badge's FPGA bitstream), releaseExtras (the release's host tools
# tarball for a Linux PC without Nix and the gateware's .bin files), tools, soapy-esdr, soapysdr
# (with the esdr module), westWorkspace, ciDeps (what every image build shares, for CI's cache),
# dev (the packages shell.nix has) and shell.

let
  nixpkgs-ref = "c9bfd86ed684d27e63b0ff9ebb18699f84f27a3b"; # nixos-25.11-small
  pyproject-nix-ref = "69f57f27e52a87c54e28138a75ec741cd46663c9";
  zephyr-nix-ref = "6966fb1cbf2fdb494bea3062c5e8e7d44dd8ac9c";
  nixpkgs-esp-dev-ref = "5287d6e1ca9e15ebd5113c41b9590c468e1e001b";
  west2nix-ref = "f84670d66f881d9340b7d7626fbfe499438c134b";

  nixpkgs-esp-dev = builtins.fetchGit {
    url = "https://github.com/mirrexagon/nixpkgs-esp-dev.git";
    rev = nixpkgs-esp-dev-ref;
  };
in

{
  pkgs ? (import (builtins.fetchTarball "https://github.com/NixOS/nixpkgs/archive/${nixpkgs-ref}.tar.gz") {
    overlays = [ (import "${nixpkgs-esp-dev}/overlay.nix") ];
    # The Python library ecdsa is marked as insecure, but we need it for esptool.
    # See https://github.com/mirrexagon/nixpkgs-esp-dev/issues/109
    config.permittedInsecurePackages = [
      "python3.13-ecdsa-0.19.1"
    ];
  }),
  zephyr-src-ref ? "v4.4.0",
  # Apps left out of the firmware and the host tools. A name under tests/bench only drops its
  # tools: its sources stay in firmwareSrc, as multiapp and the C6 apps compile rfprobe and wpan.
  excludeApps ? [ ],
}:

let
  inherit (pkgs) lib;

  versionOf = key: lib.head (lib.concatMap (line: lib.defaultTo [ ] (builtins.match "${key} = ([0-9]+)" line))
    (lib.splitString "\n" (builtins.readFile ./VERSION)));
  # EXTRAVERSION (rc1, ...) is appended as Zephyr's APP_VERSION_EXTENDED_STRING does: 0.4.0-rc1.
  extraVersion = lib.concatMap (line: lib.defaultTo [ ] (builtins.match "EXTRAVERSION = ([0-9A-Za-z.]+)" line))
    (lib.splitString "\n" (builtins.readFile ./VERSION));
  version = lib.concatMapStringsSep "." versionOf [ "VERSION_MAJOR" "VERSION_MINOR" "PATCHLEVEL" ]
    + lib.concatMapStrings (e: "-${e}") extraVersion;

  zephyr-nix = ((import (builtins.fetchTarball "https://github.com/nix-community/zephyr-nix/archive/${zephyr-nix-ref}.tar.gz")) {
    inherit (pkgs) lib newScope openocd autoreconfHook fetchFromGitHub gcc_multi python312;
    zephyr-src = builtins.fetchTarball "https://github.com/zephyrproject-rtos/zephyr/archive/${zephyr-src-ref}.tar.gz";
    pyproject-nix = (import (builtins.fetchTarball "https://github.com/pyproject-nix/pyproject.nix/archive/${pyproject-nix-ref}.tar.gz")) {
      inherit (pkgs) lib;
    };
  });

  west2nix = pkgs.callPackage (builtins.fetchTarball "https://github.com/adisbladis/west2nix/archive/${west2nix-ref}.tar.gz") { };

  # west2nix.toml from the workspace's west projects (at their manifest revisions), written
  # here; run from anywhere in the workspace. west2nix takes the revisions from manifest-rev,
  # which only west update moves: stop when one is behind west.yml.
  west2nix-update = pkgs.writeShellScriptBin "west2nix" ''
    set -e
    stale=$(west list -f '{name} {revision} {sha}' | ${pkgs.gawk}/bin/awk '$2 ~ /^[0-9a-f]{40}$/ && $2 != $3 { print $1 }')
    if [ -n "$stale" ]; then
      echo "manifest-rev is not the west.yml revision in: $stale" >&2
      echo "(git update-ref refs/heads/manifest-rev <revision> there, or west update)" >&2
      exit 1
    fi
    manifest=$(dirname "$(west manifest --path)")
    cd "$(west topdir)"
    ${west2nix.west2nix}/bin/west2nix "$@"
    mv west2nix.toml "$manifest/west2nix.toml"
    echo "moved to $manifest/west2nix.toml"
  '';

  zephyr-sdk = zephyr-nix.sdk.override {
    targets = [
      "xtensa-espressif_esp32_zephyr-elf"
      "xtensa-espressif_esp32s3_zephyr-elf"
      "riscv64-zephyr-elf"
      # The MCH2022 badge's RP2040 (apps/mch2022_coproc).
      "arm-zephyr-eabi"
    ];
  };

  python = zephyr-nix.pythonEnv.override {
    extraPackages = ps: with ps; [
      # The MCH2022 badge's FPGA gateware (gateware/).
      amaranth
      jsonschema
      # Markdown pages in the Sphinx docs (doc/), their tabs and mermaid diagrams.
      myst-parser
      sphinx-design
      sphinxcontrib-mermaid
      furo
      # nanopb's generator (Zephyr's esp-hosted-mcu driver, apps/c6_bootstrap).
      protobuf
      # The MCH2022 badge's console bridge for twister (tests/integration/esdr_fpga/mch2022_pty.py).
      pyusb
    ];
  };

  gnuradio = pkgs.gnuradio.override {
    extraPackages = with pkgs.gnuradioPackages; [
      osmosdr
    ];
    extraPythonPackages = with pkgs.gnuradio.python.pkgs; [
      numpy
      matplotlib
      pyqt5
      # The host tools' serial ports.
      pyserial
      # The host tools' USB devices (chancap_bridge.py, esdr_pcap.py).
      pyusb
    ];
  };

  # The SoapySDR module of apps/osmosdr ("driver=esdr").
  soapy-esdr = pkgs.stdenv.mkDerivation {
    pname = "soapy-esdr";
    inherit version;
    src = lib.fileset.toSource {
      root = ./.;
      fileset = lib.fileset.unions [
        ./apps/osmosdr/soapy
        ./include/esp_sdr/esdr_proto.h
        ./include/esp_sdr/esdr_link.h
        # the transmit stream's core, shared with vrt_tx
        ./apps/vrt_49_2/tools/tx_core.h
        ./apps/vrt_49_2/tools/tx_pace.h
        ./apps/vrt_49_2/src/tx_proto.h
        ./apps/vrt_49_2/src/tx_hold.h
      ];
    };
    cmakeDir = "../apps/osmosdr/soapy";
    nativeBuildInputs = [ pkgs.cmake ];
    buildInputs = [ pkgs.soapysdr pkgs.libusb1 ];
  };

  soapyPlugins = [ pkgs.soapyremote soapy-esdr ];
  soapyPluginPath = lib.makeSearchPath pkgs.soapysdr.passthru.searchPath soapyPlugins;
  # SoapySDRUtil and friends with the plugins.
  soapysdr = pkgs.soapysdr.override { extraPackages = soapyPlugins; };

  # Espressif's RISC-V binutils: their assembler knows the PIE vector instructions, the Zephyr
  # SDK's does not. Each PIE version encodes them differently, -march picks one: xespv2p1 for
  # the ESP32-P4 before v3 (the WHY2025 badge's), xespv2p2 for the ESP32-S31 (CPU1 only),
  # xespv3p0 for the P4 v3. lib/esdr assembles the P4 channelizer's SIMD kernels with it
  # (src/esdr_pfbq_pie.S); a build without it runs the C reference kernels, some 40 times slower.
  riscv32-esp-binutils = pkgs.stdenv.mkDerivation rec {
    pname = "riscv32-esp-elf-binutils";
    version = "16.2.0_20261109";
    src = pkgs.fetchurl {
      url = "https://github.com/espressif/crosstool-NG/releases/download/esp-${version}/riscv32-esp-elf-${version}-x86_64-linux-gnu.tar.xz";
      sha256 = "sha256-PSxCB0IbRuC0QuwpS0/targBn4Lm0MYdfgK5YsdcvMA=";
    };
    nativeBuildInputs = [ pkgs.autoPatchelfHook ];
    buildInputs = [ pkgs.stdenv.cc.cc.lib pkgs.zlib pkgs.zstd ];
    dontConfigure = true;
    dontBuild = true;
    # as and objdump run one binary per PIE version, next to them.
    installPhase = ''
      mkdir -p $out/bin
      cp bin/riscv32-esp-elf-as bin/riscv32-esp-elf-as-xespv* bin/riscv32-esp-elf-objdump \
        bin/riscv32-esp-elf-objdump-xespv* bin/riscv32-esp-elf-readelf $out/bin/
    '';
  };

  # esptool for the ESP32-S31, which nixpkgs' 5.1.0 does not know (5.3 is the first that does).
  # It needs esp-pylib, which nixpkgs does not have.
  esp-pylib = pkgs.python3Packages.buildPythonPackage rec {
    pname = "esp-pylib";
    version = "1.2.1";
    pyproject = true;
    src = pkgs.fetchurl {
      url = "https://files.pythonhosted.org/packages/source/e/esp_pylib/esp_pylib-${version}.tar.gz";
      sha256 = "1xjjv048v6s17ii15brwv71g5ag8spaj1j3skxg79ql6gg2lr1f0";
    };
    build-system = [ pkgs.python3Packages.setuptools ];
    dependencies = with pkgs.python3Packages; [ click pyserial rich rich-click websockets ];
    pythonImportsCheck = [ "esp_pylib" ];
  };

  esptool = pkgs.esptool.overridePythonAttrs (old: rec {
    version = "5.6.0";
    src = pkgs.fetchFromGitHub {
      owner = "espressif";
      repo = "esptool";
      tag = "v${version}";
      sha256 = "1pa551p8zaj9gf2z1f9g247fm5lrnl89kf186rzgjvcfhwkbslnd";
    };
    dependencies = old.dependencies ++ [ esp-pylib ];
    # The tests need softhsm and exercise nothing we use that differs from the release's own CI.
    doCheck = false;
  });

  # Espressif's OpenOCD: nixpkgs-esp-dev's (20250707) has no ESP32-S31.
  openocd-esp32 = pkgs.stdenv.mkDerivation rec {
    pname = "openocd-esp32";
    version = "0.12.0-esp32-20260831";
    src = pkgs.fetchurl {
      url = "https://github.com/espressif/openocd-esp32/releases/download/v${version}/openocd-esp32-linux-amd64-${version}.tar.gz";
      sha256 = "0nkfxrd3clbwh5pggp4wkg718brap1l05yqw3xfgm5i2qgpzip49";
    };
    nativeBuildInputs = [ pkgs.autoPatchelfHook ];
    buildInputs = [ pkgs.libusb1 pkgs.systemdLibs pkgs.zlib ];
    dontConfigure = true;
    dontBuild = true;
    installPhase = ''
      mkdir -p $out
      cp -r bin share $out/
    '';
  };

  # What a firmware build needs.
  build = [
    pkgs.cmake
    esptool
    pkgs.ninja
    pkgs.protobuf
    python
    riscv32-esp-binutils
    zephyr-sdk
  ];

  # The development shell's packages.
  dev = build ++ (with pkgs; [
    black
    ccache
    clang-tools
    dfu-util
    doxygen
    openocd-esp32
    gnuradio
    gqrx
    icestorm
    inspectrum
    librsvg
    libusb1
    mermaid-filter
    nextpnr
    pandoc
    picotool
    pre-commit
    qemu-esp32
    soapyremote
    soapysdr
    sphinx
    tcpdump
    texliveBasic
    west2nix-update
    wireshark-cli
    yosys
  ]);

  env = {
    ZEPHYR_TOOLCHAIN_VARIANT = "zephyr";
    ZEPHYR_SDK_INSTALL_DIR = "${zephyr-sdk}";
  };

  shell = pkgs.mkShell (env // {
    packages = dev;
    CCACHE_MAXSIZE = "4G";
    # gqrx and GNU Radio find the esdr module too.
    SOAPY_SDR_PLUGIN_PATH = soapyPluginPath;
  });

  # Firmware

  yamlPython = pkgs.python3.withPackages (ps: [ ps.pyyaml ]);
  pycFiles = dir: lib.fileset.fileFilter (f: f.hasExt "pyc") dir;

  # The MCH2022 badge's FPGA bitstream from gateware/ (top.bin, nextpnr's report beside it); the
  # build fails when a clock misses its timing.
  gateware = pkgs.stdenvNoCC.mkDerivation {
    name = "esp-sdr-gateware-${version}";
    src = lib.fileset.toSource {
      root = ./gateware;
      fileset = lib.fileset.difference ./gateware/esdr_fpga (pycFiles ./gateware/esdr_fpga);
    };
    nativeBuildInputs = [ (pkgs.python3.withPackages (ps: [ ps.amaranth ])) ]
      ++ (with pkgs; [ yosys nextpnr icestorm ]);
    dontConfigure = true;
    buildPhase = ''
      python3 -m esdr_fpga.build top --out $TMPDIR/gateware
      python3 -m esdr_fpga.build link --out $TMPDIR/gateware
    '';
    installPhase = ''
      install -Dm644 -t $out $TMPDIR/gateware/top/top.bin $TMPDIR/gateware/top/top.tim.json
      install -Dm644 $TMPDIR/gateware/link/top.bin $out/link.bin
      install -Dm644 $TMPDIR/gateware/link/top.tim.json $out/link.tim.json
    '';
  };
  # The MCH2022 images that drive the FPGA (its node in their overlay) embed a bitstream.
  fpgaImages = {
    micropython = "top.bin";
    osmosdr = "link.bin";
  };
  # The WHY2025 badge's P4 images that use its C6 as the radio carry the C6's default image
  # (osmosdr-serial, the one written at flash offset 0: its merged.bin) and write it to the C6 at
  # boot when its MD5 differs (include/esp_sdr/esdr_c6_flash.h). One image of this evaluation embeds
  # another of it.
  c6Carriers = [ "micropython" "pcap" "osmosdr" ];
  imageArgs = img: img.extraArgs
    ++ lib.optional (img.board == "mch2022" && fpgaImages ? ${img.app})
      "CONFIG_ESDR_FPGA_IMAGE=\"${gateware}/${fpgaImages.${img.app}}\""
    ++ lib.optional (img.board == "why2025_badge" && img.chip == "esp32p4" && lib.elem img.name c6Carriers)
      "CONFIG_ESDR_C6_IMAGE=\"${firmware.why2025_badge."osmosdr-serial"}/why2025_badge/osmosdr-serial/merged.bin\"";
  excludedApps = map (app: lib.fileset.maybeMissing (./apps + "/${app}")) excludeApps;

  # The images twister builds, from the sample.yaml files and the Kconfig files that say which
  # of them sign with the project's own key (nix/images.py).
  imageList = builtins.fromJSON (builtins.readFile (pkgs.runCommand "esp-sdr-images.json" {
    nativeBuildInputs = [ yamlPython ];
    samples = lib.fileset.toSource {
      root = ./.;
      fileset = lib.fileset.union
        (lib.fileset.fileFilter (f: lib.elem f.name [ "sample.yaml" "descriptions.yaml" "Kconfig.sysbuild" ]) ./apps)
        ./lib/app_common/sysbuild/Kconfig.signing;
    };
  } "python3 ${./nix/images.py} $samples/apps ${lib.escapeShellArgs excludeApps} > $out"));

  lock = lib.importTOML ./west2nix.toml;
  selfPath = lock.manifest.self.path;

  # A project's source, as the west2nix hook fetches it.
  fetchProject = project: pkgs.fetchgit {
    inherit (project) url;
    inherit (project.nix) hash;
    fetchSubmodules = project.submodules or false;
    rev = project.revision;
  };

  # What west blobs fetch would put into the workspace (nix/blobs.py).
  moduleYmls = [ "${selfPath}=${./zephyr/module.yml}" ] ++ lib.concatMap (project:
    let yml = "${fetchProject project}/zephyr/module.yml"; in
    lib.optional (builtins.pathExists yml) "${project.path or project.name}=${yml}"
  ) lock.manifest.projects;
  blobList = builtins.fromJSON (builtins.readFile (pkgs.runCommand "esp-sdr-blobs.json" {
    nativeBuildInputs = [ yamlPython ];
  } "python3 ${./nix/blobs.py} ${lib.escapeShellArgs moduleYmls} > $out"));

  # This repo, as far as the firmware builds from it (its blobs come from blobList).
  firmwareSrc = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.difference
      (lib.fileset.unions [
        ./CMakeLists.txt
        ./Kconfig
        ./VERSION
        ./west.yml
        ./apps
        # multiapp and osmosdr's C6 apps compile rfprobe and wpan from here.
        ./tests/bench
        # multiapp and osmosdr's C6 apps compile capture from here.
        ./samples
        ./boards
        # The module's own drivers and their bindings (the MCH2022 FPGA).
        ./drivers
        ./dts
        ./include
        ./lib
        # lib/esp_sdr/place.cmake runs place_report.py after each link, and the S31 apps
        # (multiapp, vrt_49_2) check their memory layout with tcm_groups.py.
        ./scripts/place
        ./scripts/tcm_groups.py
        ./scripts/west-commands.yml
        ./scripts/west_commands
        ./zephyr
      ])
      (lib.fileset.unions ([ (pycFiles ./apps) (pycFiles ./tests/bench) (pycFiles ./scripts) (lib.fileset.maybeMissing ./zephyr/blobs/lib) ] ++ excludedApps));
  };

  # The west workspace, made in $out: this repo at its path, the west2nix hook copies the other
  # projects in (each a git repo, which west wants) and runs west init, then the blobs.
  # Projects inside another project's directory (micropython-lib in micropython). The hook
  # copies each project from the read-only store, so it could not create these in their parent:
  # it gets the others, the build phase copies these.
  projectPath = project: project.path or project.name;
  isNested = project: lib.any (other: other != project
    && lib.hasPrefix "${projectPath other}/" (projectPath project)) lock.manifest.projects;
  nestedProjects = lib.filter isNested lock.manifest.projects;
  nanopbProject = lib.findFirst (p: p.name == "nanopb") null lock.manifest.projects;
  hookLock = lock // {
    manifest = lock.manifest // { projects = lib.filter (p: !isNested p) lock.manifest.projects; };
  };

  westWorkspace = pkgs.stdenvNoCC.mkDerivation {
    name = "esp-sdr-west-workspace-${version}";
    src = firmwareSrc;
    # The hook's commits would start git gc in the background, which packs a project's loose
    # objects while the build phase's chmod -R walks them (failed so in CI).
    GIT_CONFIG_COUNT = 2;
    GIT_CONFIG_KEY_0 = "gc.auto";
    GIT_CONFIG_VALUE_0 = "0";
    GIT_CONFIG_KEY_1 = "maintenance.auto";
    GIT_CONFIG_VALUE_1 = "false";
    nativeBuildInputs = [
      (west2nix.mkWest2nixHook { manifest = hookLock; })
      pkgs.gitMinimal
      python
    ];
    unpackPhase = ''
      mkdir -p $out
      cp -r $src $out/${selfPath}
      chmod -R u+w $out
      cd $out
    '';
    buildPhase = ''
      cd $out
      chmod -R u+w .
      # The projects inside another one, now that the tree is writable (in place of the empty
      # directory a submodule leaves).
      ${lib.concatMapStrings (project: ''
        rm -rf ${projectPath project}
        __west2nix_copyProject ${fetchProject project} ${projectPath project}
      '') nestedProjects}
      # Nanopb's generator scripts (protoc, run by the esp_hosted_mcu driver) start with
      # /usr/bin/env, which the build sandbox lacks: this python has their protobuf.
      patchShebangs ${projectPath nanopbProject}/generator
      # West would write this on its first command, read-only later.
      west config zephyr.base modules/zephyr
      ${lib.concatMapStrings (blob: ''
        install -Dm644 ${pkgs.fetchurl { inherit (blob) url sha256; }} ${blob.path}
      '') blobList}
    '';
    dontInstall = true;
    dontFixup = true;
  };

  # MicroPython's cross compiler for the frozen modules, from the pinned MicroPython: the port's
  # build would make it inside the read-only project; MICROPY_MPYCROSS points it here instead.
  micropythonProject = lib.findFirst (p: p.name == "micropython") null lock.manifest.projects;
  mpy-cross = pkgs.stdenv.mkDerivation {
    name = "mpy-cross-${builtins.substring 0 12 micropythonProject.revision}";
    src = fetchProject micropythonProject;
    nativeBuildInputs = [ pkgs.python3 ];
    dontConfigure = true;
    buildPhase = "make -C mpy-cross -j$NIX_BUILD_CORES";
    installPhase = "install -Dm755 mpy-cross/build/mpy-cross $out/bin/mpy-cross";
  };

  # The images that build MicroPython: its port, and multiapp's micropython extension (with the
  # LVGL binding where CONFIG_MULTIAPP_MICROPYTHON_GUI is set).
  usesMicropython = img: lib.elem img.app [ "micropython" "multiapp" ];

  # LVGL's gen_json.py (the MicroPython binding) copies LVGL's sources with their modes and then
  # cannot delete the read-only copy: MicroPython images build with a writable copy of LVGL.
  lvglPath = projectPath (lib.findFirst (p: p.name == "lvgl") null lock.manifest.projects);
  writableLvgl = img: lib.optionalString (usesMicropython img) ''
    cp -r --no-preserve=mode ${westWorkspace}/${lvglPath} $TMPDIR/lvgl
    modules=$(west list -f '{abspath}' | sed "s|^${westWorkspace}/${lvglPath}\$|$TMPDIR/lvgl|" | paste -sd';')
  '';
  lvglArg = img: lib.optionalString (usesMicropython img) "\"-DZEPHYR_MODULES=$modules\"";

  # An image whose app opts into the project's own signing key (img.devKey, nix/images.py) builds
  # with MCUboot's public development key: ESDR_SIGNING_KEY is not set here, as the release has no
  # private key. Anybody can sign what that bootloader boots, so release.py marks these for the
  # bench only (lib/app_common/sysbuild/Kconfig.signing). An app that does not opt in (apps/vrt_49_2)
  # is signed with the same key and is not marked.
  mkImage = img: pkgs.stdenvNoCC.mkDerivation (env // lib.optionalAttrs (usesMicropython img) {
    MICROPY_MPYCROSS = "${mpy-cross}/bin/mpy-cross";
  } // {
    name = "esp-sdr-${img.board}-${img.name}-${version}";
    # A host compiler for MicroPython images: LVGL's gen_json.py preprocesses lvgl.h with gcc and
    # writes an empty description without one, so the binding's callbacks lose their user_data.
    nativeBuildInputs = build ++ [ pkgs.gitMinimal ] ++ lib.optional (usesMicropython img) pkgs.gcc;
    buildCommand = ''
      export HOME=$TMPDIR
      # Zephyr's caches, which it would otherwise put into ZEPHYR_BASE.
      mkdir -p $HOME/.cache
      # West finds its projects (and so west build) by git, in a store path someone else owns.
      git config --global safe.directory '*'
      cd ${westWorkspace}/${selfPath}
      ${writableLvgl img}
      west build -d $TMPDIR/build -b ${img.platform} ${lib.optionalString img.sysbuild "--sysbuild"} \
        apps/${img.app} -o=-j$NIX_BUILD_CORES \
        -- ${lib.escapeShellArgs (map (arg: "-D${arg}") (imageArgs img))} ${lvglArg img}
      python3 ${./nix/collect.py} $TMPDIR/build ${img.app} ${img.chip} $out/${img.board}/${img.name}
    '';
  });

  # firmware.<board>.<app>
  firmware = lib.mapAttrs (board: images: lib.listToAttrs (map (img: lib.nameValuePair img.name (mkImage img)) images))
    (lib.groupBy (img: img.board) imageList);

  # firmwareByBoard.<board>: <board>/<name>/ of each of its images, one derivation (release.yml).
  firmwareByBoard = lib.mapAttrs (board: images: pkgs.symlinkJoin {
    name = "esp-sdr-${board}-${version}";
    paths = lib.attrValues images;
  }) firmware;

  # What every image build shares, without an image: realising it fills the store that CI caches
  # (.github/workflows/nix.yml) for the release's per-board builds.
  ciDeps = pkgs.writeText "esp-sdr-ci-deps-${version}" (lib.concatMapStringsSep "\n" toString
    (build ++ [ westWorkspace mpy-cross gateware yamlPython pkgs.gitMinimal pkgs.gcc ]));

  # Host tools

  apps = lib.filter (app: !(lib.elem app excludeApps)) (lib.attrNames (lib.filterAttrs (n: t: t == "directory") (builtins.readDir ./apps)));
  benchApps = lib.filter (app: !(lib.elem app excludeApps)) (lib.attrNames (lib.filterAttrs (n: t: t == "directory") (builtins.readDir ./tests/bench)));
  toolDirs = lib.filter builtins.pathExists
    (map (app: ./apps + "/${app}/tools") apps ++ map (app: ./tests/bench + "/${app}/tools") benchApps);

  qt = gnuradio.unwrapped.qt;
  toolWrapperArgs = lib.escapeShellArgs [
    "--prefix" "SOAPY_SDR_PLUGIN_PATH" ":" soapyPluginPath
    "--prefix" "QT_PLUGIN_PATH" ":" (lib.makeSearchPath qt.qtbase.qtPluginPrefix (map lib.getBin [ qt.qtbase qt.qtwayland ]))
  ];

  withApp = app: !(lib.elem app excludeApps);

  # libvrt, which the VITA 49.2 tools compile in (their headers give the same command).
  libvrt = fetchProject (lib.findFirst (p: p.name == "libvrt") null lock.manifest.projects);

  # The C programs of the host tools: esdr_usb (osmosdr's USB link), the link simulators, and the
  # VITA 49.2 tools of the Ethernet app (vrt_49_2): vrt_udp and vrt_fake (a stand-in board on
  # the loopback), vrt_tx and tx_fake (built by its Makefile) and udp_tx (rxbench).
  # `portable` makes the programs of the release's tools tarball, which runs on a Linux PC
  # without Nix: libusb is linked in (without udev), the interpreter is the usual loader's and no
  # store path is left. Their libc symbols stay within glibc portableGlibc: Ubuntu 24.04's is
  # 2.39, and the programs' C23 strtol (glibc 2.38) is the newest they need.
  portableGlibc = "2.38";
  libusbStatic = pkgs.libusb1.override { withStatic = true; enableUdev = false; withDocs = false; };
  mkHostPrograms = { usb, usbLink, portable ? false }: pkgs.stdenv.mkDerivation ({
    pname = "esp-sdr-host-programs" + lib.optionalString portable "-portable";
    inherit version;
    src = lib.fileset.toSource {
      root = ./.;
      fileset = lib.fileset.difference
        (lib.fileset.unions ([ ./include ./apps/link/src
          # The sources the transmit tools share with the board.
          ./apps/vrt_49_2/src/tx_hold.h ./apps/vrt_49_2/src/tx_proto.h
          ./apps/vrt_49_2/src/tx_tone_gen.h ./lib/esp_sdr/src/txs/txs_wire.c
          ./lib/esp_sdr/src/txs/txs_wire.h ./tests/bench/rxbench/src/rxb_proto.h
          ./tests/bench/rxbench/src/rxb_seq.h ] ++ toolDirs))
        (lib.fileset.union (pycFiles ./apps) (pycFiles ./tests/bench));
    };
    buildInputs = [ usb ];
    buildPhase = ''
      runHook preBuild
      cc -O2 -Wall -Iinclude -I${lib.getDev usb}/include/libusb-1.0 \
        apps/osmosdr/tools/esdr_usb.c ${usbLink} -lm -o esdr_usb
      (cd apps/link
       cc -O2 -Wall -Isrc -I../../include src/qam.c src/rs.c src/hamming.c tools/qam_sim.c \
         -lm -o ../../qam_sim
       cc -O2 -Wall -Isrc -I../../include src/ofdm.c src/ofdm_frame.c src/qam.c src/rs.c \
         src/bch.c src/hamming.c tools/ofdm_sim.c -lm -o ../../ofdm_sim)
      ${lib.optionalString (withApp "vrt_49_2") ''
        for tool in vrt_udp vrt_fake; do
          cc -O2 -Wall -pthread -I${libvrt}/include -I${libvrt}/src \
            apps/vrt_49_2/tools/$tool.c ${libvrt}/src/vrt_*.c ${libvrt}/src/timestamp_to_calendar.c \
            -lm -o $tool
        done
        make -C apps/vrt_49_2/tools OUT=$PWD all
      ''}
      ${lib.optionalString (withApp "rxbench") ''
        cc -O2 -Wall -Wextra -pthread tests/bench/rxbench/tools/udp_tx.c -lm -o udp_tx
      ''}
      runHook postBuild
    '';
    installPhase = ''
      runHook preInstall
      install -Dm755 -t $out/bin ${lib.escapeShellArgs hostPrograms}
      runHook postInstall
    '';
  } // lib.optionalAttrs portable {
    nativeBuildInputs = [ pkgs.patchelf pkgs.removeReferencesTo ];
    # Fixup would put the Nix loader and rpath back. Removing the rpath leaves its text in the
    # file, which remove-references-to blanks (the reference scan would find it), and the build
    # fails if any store path is left.
    dontFixup = true;
    allowedReferences = [ ];
    postInstall = ''
      for program in $out/bin/*; do
        patchelf --set-interpreter /lib64/ld-linux-x86-64.so.2 --remove-rpath $program
        remove-references-to -t ${pkgs.stdenv.cc.libc} -t ${pkgs.stdenv.cc.cc.lib} -t $out $program
        newest=$(objdump -T $program | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1)
        echo "$program: needs $newest"
        if [ "$(printf '%s\n' $newest GLIBC_${portableGlibc} | sort -V | tail -1)" != GLIBC_${portableGlibc} ]; then
          echo "$program needs $newest, newer than glibc ${portableGlibc}" >&2
          exit 1
        fi
      done
    '';
  });
  host-programs = mkHostPrograms { usb = pkgs.libusb1; usbLink = "-lusb-1.0"; };
  host-programs-portable = mkHostPrograms {
    usb = libusbStatic;
    usbLink = "${libusbStatic}/lib/libusb-1.0.a -pthread";
    portable = true;
  };
  hostPrograms = [ "esdr_usb" "qam_sim" "ofdm_sim" ]
    ++ lib.optionals (withApp "vrt_49_2") [ "vrt_udp" "vrt_fake" "vrt_tx" "tx_fake" ]
    ++ lib.optional (withApp "rxbench") "udp_tx";

  # The apps' tools/*.py with GNU Radio's Python, the C programs above. The tools keep the tree's
  # layout (libexec/esp-sdr/apps/<app>/tools/ and tests/bench/<app>/tools/), as some import their siblings and some another
  # app's tools; modules named _*.py only serve the tools next to them.
  host-tools = pkgs.stdenv.mkDerivation {
    pname = "esp-sdr-host-tools";
    inherit version;
    src = lib.fileset.toSource {
      root = ./.;
      fileset = lib.fileset.difference (lib.fileset.unions toolDirs) (lib.fileset.union (pycFiles ./apps) (pycFiles ./tests/bench));
    };
    nativeBuildInputs = [ pkgs.makeWrapper ];
    dontBuild = true;
    installPhase = ''
      runHook preInstall
      install -Dm755 -t $out/bin ${host-programs}/bin/*
      for tool in apps/*/tools/*.py tests/bench/*/tools/*.py; do
        [ -e "$tool" ] || continue
        name=$(basename $tool)
        install -Dm644 $tool $out/libexec/esp-sdr/$tool
        case $name in _*) continue ;; esac
        makeWrapper ${gnuradio.pythonEnv}/bin/python3 $out/bin/$name \
          --add-flags $out/libexec/esp-sdr/$tool ${toolWrapperArgs}
      done
      runHook postInstall
    '';
  };

  # What the release attaches besides the images and the SoapySDR module (release.yml, "extras"):
  # the host tools for a Linux PC without Nix, and the MCH2022 badge's FPGA bitstreams. The files
  # carry the release's tag, which release.yml checks against VERSION: v<major>.<minor>.<patch>.
  #   esp-sdr-tools-<tag>-x86_64-linux.tar.gz: bin/ the C programs (host-programs-portable),
  #     apps/<app>/tools/ and tests/bench/<app>/tools/ the Python tools as plain files
  #     (host-tools' wrappers would pull GNU Radio's closure into the build), README.txt
  #     (nix/tools-readme.txt)
  #   esp-sdr-gateware-<tag>-mch2022-top.bin: the DSP chain's bitstream (micropython)
  #   esp-sdr-gateware-<tag>-mch2022-link.bin: the link bitstream (osmosdr, serial variant)
  pythonTools = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.intersection
      (lib.fileset.union (lib.fileset.fileFilter (f: f.hasExt "py") ./apps)
                         (lib.fileset.fileFilter (f: f.hasExt "py") ./tests/bench))
      (lib.fileset.unions toolDirs);
  };
  releaseExtras = pkgs.runCommand "esp-sdr-release-extras-${version}" { } ''
    root=$TMPDIR/esp-sdr-tools-v${version}-x86_64-linux
    mkdir -p $root/bin $out
    install -Dm755 -t $root/bin ${host-programs-portable}/bin/*
    (cd ${pythonTools}; for tool in apps/*/tools/*.py tests/bench/*/tools/*.py; do
      [ -e "$tool" ] || continue
      install -Dm644 $tool $root/$tool
    done)
    sed s/@VERSION@/v${version}/ ${./nix/tools-readme.txt} > $root/README.txt
    install -m644 ${./LICENSE} $root/LICENSE
    # The same bytes for the same input.
    tar --sort=name --mtime=@1 --owner=0 --group=0 --numeric-owner -C $TMPDIR \
      -cf - esp-sdr-tools-v${version}-x86_64-linux | gzip -9n > $out/esp-sdr-tools-v${version}-x86_64-linux.tar.gz
    install -m644 ${gateware}/top.bin $out/esp-sdr-gateware-v${version}-mch2022-top.bin
    install -m644 ${gateware}/link.bin $out/esp-sdr-gateware-v${version}-mch2022-link.bin
  '';

  tools = pkgs.symlinkJoin {
    name = "esp-sdr-tools-${version}";
    paths = [ host-tools soapysdr esptool pkgs.dfu-util ];
    nativeBuildInputs = [ pkgs.makeWrapper ];
    postBuild = ''
      makeWrapper ${pkgs.gqrx}/bin/gqrx $out/bin/gqrx --prefix SOAPY_SDR_PLUGIN_PATH : ${soapyPluginPath}
    '';
  };
in
pkgs.symlinkJoin {
  name = "esp-sdr-zephyr-${version}";
  paths = lib.concatMap lib.attrValues (lib.attrValues firmware) ++ [ tools ];
  passthru = {
    inherit pkgs dev shell firmware firmwareByBoard ciDeps gateware releaseExtras tools host-tools
      host-programs-portable soapy-esdr soapysdr westWorkspace riscv32-esp-binutils;
    west2nix = west2nix-update;
  };
}
