#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# build.yml "Twister": west twister with the given arguments (paths relative to this repo),
# into twister-out-pre-commit/. NSI_OPT as in run-unit-tests.sh. Passed images are deleted,
# /home is short of space.
set -eu
cd "$(dirname "$0")/../.."
# A build-only run builds in short symbolic links of twister's build directories (--short-build-path): their
# paths are long, and the frozen modules of apps/multiapp do not build in one over 255 bytes for the longest.
short=
for a in "$@"; do
  case $a in --build-only|-b) short=--short-build-path ;; esac
done
NSI_OPT=${NSI_OPT:--O2} exec west twister "$@" $short -O twister-out-pre-commit \
  --runtime-artifact-cleanup pass --inline-logs
