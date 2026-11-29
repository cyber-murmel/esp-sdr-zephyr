#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The esdr module's VRT link against vrt_sim on 127.0.0.1 / ::1 (nothing leaves the machine).
# Usage: loopback_test.sh <vrt_sim> <soapy_capture> <dir with libEsdrSupport.so> [<soapy_tx> <tx_fake> [<soapy_hdx>]]
# With soapy_tx and tx_fake (apps/vrt_49_2/tools) the transmit stream is tested too (no RF, nothing leaves the machine);
# with soapy_hdx also the half duplex image (vrt_sim -H, apps/vrt_49_2): one device that receives and transmits, one
# application at a time.
# Needs SoapySDR's libraries on the path (nix-shell -p soapysdr). Prints ok/FAIL per check. Build the module and the tools
# in one and the same shell (nix-shell -p soapysdr cmake gcc libusb1 gnumake): the Zephyr dev shell mixes a newer libc's
# headers with an older libc, and the module then does not load. The transmit checks are strict (no retries): run them
# on a quiet host (uptime), and build the module as SoapySDR's cmake does by default (optimised).
# ONLY=<case> runs one case; VRTHOST=<host> is the address in the device string (default 127.0.0.1); MS40=info makes the
# 40 and 80 MS/s cases and the one 20 MS/s transmit case at the real board's credit depth (tx-CS8-20) only report (CI: a
# shared runner is too noisy for them).
set -u
SIM=$1
CAP=$2
export SOAPY_SDR_PLUGIN_PATH=$3
STX=${4:-}
FAKE=${5:-}
HDX=${6:-}
fail=0
skip=0
# MS40=info: the 40 and 80 MS/s cases (receive clean40 and clean80*, transmit tx-*-40) and the 20 MS/s transmit case at the
# real board's credit depth (tx-CS8-20) are run and reported but never fail the suite: a shared CI runner stalls a thread for
# milliseconds now and then, and such a case fails about one run in 30 even on a quiet host. Their failed checks print as
# "info", not "FAIL". Without it they are strict like the rest. hot_on/hot_off bracket a case.
FT=FAIL
hot=0
infos=0
bad() { if [ "$hot" = 1 ]; then infos=$((infos + 1)); else fail=1; fi; }
hot_on() { if [ "${MS40:-}" = info ]; then FT=info; hot=1; fi; }
hot_off() { FT=FAIL; hot=0; }
simlog=$(mktemp)
trap 'rm -f "$simlog"' EXIT

# run <name> <sim args> -- <capture args>: module output in $out, what the simulator did in $simlog
run() {
	local name=$1 port=$((${PORTBASE:-20000} + RANDOM % 5000)) sim=()
	shift
	while [ "$1" != "--" ]; do sim+=("$1"); shift; done
	shift
	cur=$name
	skip=0
	if [ -n "${ONLY:-}" ] && [ "$ONLY" != "$name" ]; then skip=1; return; fi
	"$SIM" -p "$port" "${sim[@]}" 2>"$simlog" &
	local sp=$!
	sleep 0.3
	out=$("$CAP" "driver=esdr,vrt=${VRTHOST:-127.0.0.1},vrt_port=$port${DEVX:-}" "$@" 2>&1)
	kill "$sp" 2>/dev/null; wait "$sp" 2>/dev/null
}
# expect <regex>: the module's output of the last run must match
expect() {
	[ "$skip" = 1 ] && return
	if echo "$out" | grep -Eq "$1"; then echo "ok   $cur: $1"; else echo "$FT $cur: $1"; echo "$out"; bad; fi
}
# expect_count <regex> <n>: exactly n lines of the module's output match
expect_count() {
	[ "$skip" = 1 ] && return
	local n
	n=$(echo "$out" | grep -Ec "$1")
	if [ "$n" = "$2" ]; then echo "ok   $cur: $2 x $1"; else echo "$FT $cur: $n x $1, wanted $2"; echo "$out"; bad; fi
}
# expect_le <sed pattern with one group> <max> <what>: the number in the module's output (the group) is at most max
expect_le() {
	[ "$skip" = 1 ] && return
	local v
	v=$(echo "$out" | sed -nE "s/$1/\\1/p" | head -n 1)
	if [ -n "$v" ] && [ "$v" -le "$2" ]; then echo "ok   $cur: $3 $v <= $2"; else echo "$FT $cur: $3 '$v' is not <= $2"; echo "$out"; bad; fi
}
# expect_not <regex>: it must not
expect_not() {
	[ "$skip" = 1 ] && return
	if echo "$out" | grep -Eq "$1"; then echo "$FT $cur: not $1"; echo "$out"; bad; else echo "ok   $cur: not $1"; fi
}
# sim <regex>: the simulator's log (what it was tuned to, what it received) must match
sim() {
	[ "$skip" = 1 ] && return
	if grep -Eq "$1" "$simlog"; then echo "ok   $cur: sim: $1"; else echo "$FT $cur: sim: $1"; cat "$simlog"; echo "$out"; bad; fi
}
# sim_count <regex> <n>: the simulator's log has exactly n lines matching
sim_count() {
	[ "$skip" = 1 ] && return
	local n
	n=$(grep -Ec "$1" "$simlog")
	if [ "$n" = "$2" ]; then echo "ok   $cur: sim: $2 x $1"; else echo "$FT $cur: sim: $n x $1, wanted $2"; cat "$simlog"; bad; fi
}
# sim_le <regex> <n>: at most n lines
sim_le() {
	[ "$skip" = 1 ] && return
	local n
	n=$(grep -Ec "$1" "$simlog")
	if [ "$n" -le "$2" ]; then echo "ok   $cur: sim: $n x $1 (at most $2)"; else echo "$FT $cur: sim: $n x $1, at most $2"; cat "$simlog"; bad; fi
}
# sim_last <regex> <regex>: the last line matching the first also matches the second
sim_last() {
	[ "$skip" = 1 ] && return
	if grep -E "$1" "$simlog" | tail -n 1 | grep -Eq "$2"; then echo "ok   $cur: sim: last $1 is $2"; else echo "$FT $cur: sim: last $1 is not $2"; cat "$simlog"; echo "$out"; bad; fi
}
# sim_not <regex>
sim_not() {
	[ "$skip" = 1 ] && return
	if grep -Eq "$1" "$simlog"; then echo "$FT $cur: sim: not $1"; cat "$simlog"; bad; else echo "ok   $cur: sim: not $1"; fi
}
CLEAN='timeouts 0, END_BURST 0, zero samples 0, breaks 0'

run clean20 -t 15 -- -r 20e6 -t 3 -s
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (19\\.[5-9]|20\\.[0-4])[0-9]* MS/s, $CLEAN"
expect 'sensor vrt_link_up = 1'
hot_on
run clean40 -t 15 -- -r 40e6 -t 3
expect "cycle 0: .* = (39\\.[5-9]|40\\.[0-4])[0-9]* MS/s, $CLEAN"
expect 'kernel dropped 0'
hot_off
# 80 MS/s: the S31's 4+4 bit mode, 4 bit items on the wire (payload format 3/3, one byte a sample, I in the high nibble; the
# simulator's ramp is an 8 bit counter that soapy_capture checks nibble by nibble), as CS8 and as CF32
hot_on
run clean80 -t 15 -- -r 80e6 -t 3 -s
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (79\\.[5-9]|80\\.[0-4])[0-9]* MS/s, $CLEAN"
expect 'kernel dropped 0'
expect 'the board.s rate is now 80000000 S/s \(4 bit items\)'
expect 'sensor vrt_link_up = 1'
sim 'run: freq 2412000000 rate 80000000'
run clean80cf32 -t 15 -- -r 80e6 -t 3 -F CF32
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (79\\.[5-9]|80\\.[0-4])[0-9]* MS/s, $CLEAN"
expect 'the board.s rate is now 80000000 S/s \(4 bit items\)'
# a lost run of packets: 100 packets of 1440 samples are zeros in the file, nothing breaks (a zero where the 8 bit counter wraps
# is not counted as a fill: 144000 less 563)
run gap80 -t 15 -g 1:100 -- -r 80e6 -t 3
expect 'zero samples (1434[0-9][0-9]), breaks 0'
expect 'lost [0-9]+ packets / 144000 samples'
# a jump of the sample index over what the module fills: a restart (1999 packets: not a multiple of the 8 bit counter's 256).
# One time in 256 the first sample after the jump is a 0 of the counter, which soapy_capture takes for a fill (the break
# is then counted at the next sample).
run biggap80 -t 15 -g 1:1999 -- -r 80e6 -t 3
expect 'END_BURST 1, zero samples [01], breaks 1'
hot_off
# The same 4 bit decoding, strict (these fail CI): the packets are paced at a tenth of real time (vrt_sim -x 0.1: the sample
# index still follows the packets), 8 MS/s of 4 bit items that a loaded runner does not stall. A swapped nibble order or a
# wrong sample size breaks the ramp.
run slow80 -t 15 -x 0.1 -- -r 80e6 -t 3
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (7\\.[5-9]|8\\.[0-4])[0-9]* MS/s, $CLEAN"
expect 'the board.s rate is now 80000000 S/s \(4 bit items\)'
sim 'run: freq 2412000000 rate 80000000'
run slow80cf32 -t 15 -x 0.1 -- -r 80e6 -t 3 -F CF32
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (7\\.[5-9]|8\\.[0-4])[0-9]* MS/s, $CLEAN"
run slowgap80 -t 15 -x 0.1 -g 1:100 -- -r 80e6 -t 3
expect 'zero samples (1434[0-9][0-9]), breaks 0'
expect 'lost [0-9]+ packets / 144000 samples'
run slowretune80 -t 25 -x 0.1 -- -r 20e6 -f 2412e6 -t 6 -R 80e6 -E 20e6
expect 'END_BURST 2'
expect 'the board.s rate is now 80000000 S/s \(4 bit items\)'
expect 'the board.s rate is now 20000000 S/s \(8 bit items\)'
sim_count 'run: freq 2412000000 rate 80000000' 1
sim_last 'run: ' 'rate 20000000'
# 80 MS/s discovery at open: a dry run with a validation acknowledge asks the board before the subscription. A board with the
# mode (a normal vrt_sim) answers it clean: 60 MS/s set before the activation is 80 (the nearest), getSampleRate says so.
# A board without it (-n) refuses the rate, the board before the probe (-L) does not answer a host that is not the subscriber:
# 40 MS/s is the nearest, and getSampleRate says 40 MS/s from the start, never 80. The open waits for the old board at most the
# probe's 250 ms (the module logs the probe's time; the rest of the open, the transmit probe, takes about 0.45 s on any board).
# Paced slower than real time, so that the runs are strict.
run open80 -t 10 -x 0.1 -- -r 60e6 -t 2
expect 'device: rate 80000000, '
expect 'offers 80 MS/s'
expect '^rates: 80000000 40000000 20000000 '
expect '^ranges: .* 80000000-80000000$'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (7\\.[5-9]|8\\.[0-4])[0-9]* MS/s, $CLEAN"
expect_le '.*probe: ([0-9]+) ms.*' 100 'the probe takes (ms)'
run opennew -t 10 -n -x 0.25 -- -r 60e6 -t 2
expect 'device: rate 40000000, '
expect 'has no 80 MS/s \(it refuses the rate\)'
expect_not 'the board refuses 80 MS/s'
expect '^rates: 40000000 20000000 '
expect_not '^rates:.* 80000000'
expect '^ranges: .* 40000000-40000000$'
expect_not '^ranges:.*80000000-80000000'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
expect_le '.*probe: ([0-9]+) ms.*' 100 'the probe takes (ms)'
sim 'run: freq 2412000000 rate 40000000'
sim_not 'rate 80000000'
run openold -t 10 -L -x 0.25 -- -r 60e6 -t 2
expect 'device: rate 40000000, '
expect 'has no 80 MS/s \(no answer to the probe'
expect_not 'the board refuses 80 MS/s'
expect '^rates: 40000000 20000000 '
expect_not '^rates:.* 80000000'
expect '^ranges: .* 40000000-40000000$'
expect_not '^ranges:.*80000000-80000000'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
expect_le '.*probe: ([0-9]+) ms.*' 400 'the probe takes (ms)'
sim 'run: freq 2412000000 rate 40000000'
sim_not 'rate 80000000'
# The probe's first answer is lost on the way back (vrt_sim -V 1): the resend, halfway through the wait, gets it (the dry run's
# own budget of two a second is not used up by queries), 80 MS/s is listed.
run openlost -t 10 -V 1 -x 0.1 -- -r 60e6 -t 2
expect 'device: rate 80000000, '
expect 'offers 80 MS/s'
expect '^rates: 80000000 40000000 '
sim_count 'validation acknowledge lost' 1
expect_le '.*probe: ([0-9]+) ms.*' 200 'the probe takes (ms)'
# A slow link (vrt_sim -G 200: every answer leaves 200 ms late): the probe waits twice the state query's round trip, 400 ms,
# not 250; the board that does not answer costs that, and one that answers late is waited for.
run openslow -t 20 -L -G 200 -x 0.25 -- -r 60e6 -t 2
expect 'has no 80 MS/s \(no answer to the probe'
expect 'probe: 4[0-9][0-9] ms of up to 4[0-9][0-9] ms'
expect 'device: rate 40000000, '
run openslownew -t 20 -G 200 -x 0.25 -- -r 60e6 -t 2
expect 'offers 80 MS/s'
expect 'of up to 4[0-9][0-9] ms'
expect 'device: rate 80000000, '
# The old firmware keeps being that over a reboot or a link outage while streaming (vrt_sim -L, -z): it does not offer 80 MS/s
# after the module meets it again, 60 MS/s is 40 (and is never asked of the board as 80, which would be refused).
run oldoutage -t 40 -L -z 2:6 -x 0.25 -- -r 60e6 -t 20 -R 60e6
expect 'device: rate 40000000, '
expect_not 'offered again'
expect_not 'the board refuses 80 MS/s'
expect_not '60000000 S/s requested, 80000000 S/s used'
expect 'switched at .* rate 40000000, freq 2412000000'
sim_count 'subscriber on port' 2
sim_not 'rate 80000000'
# A board with the mode that reboots into an image without it (vrt_sim -B, -z): the worker sends the want, 80 MS/s, refuses
# it, falls back; a rate set right after (no getter between: the capture's -R, and -P keeps it from calling any) is rounded with the
# list as the link has it now
# (setSampleRate's own syncFromLink): no "refused, staying at", 40 MS/s.
run no80worker -t 40 -B -z 2:6 -x 0.25 -- -r 80e6 -t 20 -R 60e6 -P
expect 'offers 80 MS/s'
expect 'the board refuses 80 MS/s'
expect_not 'S/s refused, staying at'
expect 'switched at .* rate 40000000, freq 2412000000'
sim 'run: freq 2412000000 rate 40000000'
# The application sets another rate while the activation waits for the refusal of 80 MS/s (vrt_sim -F 600 delays it; the
# capture's -J sets 20 MS/s 300 ms in): the refusal is learned, nothing of what is wanted is refused, the activation goes
# round again and sends the newer want (20 MS/s, not the 40 that replaced 80), and does not fail.
run no80race -t 20 -n -Y -F 600 -x 0.25 -- -r 60e6 -J 20e6 -Y 300 -t 3
expect 'the board refuses 80 MS/s'
expect_not 'the board refused the settings'
expect_not 'activateStream returned'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = [4-6]\\.[0-9]+ MS/s, $CLEAN"
sim 'run: freq 2412000000 rate 20000000'
sim_not 'rate 40000000'
sim_not 'rate 80000000'
# A run that does not start: the board's ring gives up (vrt_sim -X rate: no data, the context of the failed run once a second with
# the state word's Valid Data indicator enabled and clear, 0x40000000 | epoch). At 80 MS/s the module takes it as an image whose
# 4+4 bit mode does not work, falls back to 40 MS/s as for a refusal (one warning), and the stream runs; paced at a quarter of real
# time (10 MS/s).
run fail80 -t 20 -X 80000000 -x 0.25 -- -r 80e6 -t 3
expect_count "the board.s run at 80 MS/s does not start" 1
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
sim_count 'run: freq 2412000000 rate 80000000 gain -1 \(the start fails' 1
sim_count 'run: freq 2412000000 rate 40000000' 1
expect_not 'activateStream returned'
# at any other rate nothing can be done: the activation fails, no fallback
run fail20 -t 15 -X 20000000 -x 0.25 -- -r 20e6 -t 2
expect 'the board.s receive run at 20000000 S/s does not start'
expect 'activateStream returned'
expect_not 'its rates are 40 MS/s'
sim_not 'rate 40000000'
sim_not 'rate 80000000'
# or while streaming: a stream error from readStream (SOAPY_SDR_STREAM_ERROR), until the application sets other settings
run fail20live -t 20 -X 20000000 -x 0.25 -- -r 40e6 -t 6 -R 20e6
expect 'the board.s receive run at 20000000 S/s does not start'
expect 'readStream: STREAM_ERROR'
expect 'READ ERROR'
sim_not 'rate 80000000'
# The stream error ends: the capture goes on reading after it (-N), and a working rate is set (-E 40e6, a second after the
# switch -R to the failing 20 MS/s). (a) The acknowledge of the new settings clears the error (applyWant), at once: the new run
# starts only 600 ms later (vrt_sim -D 600), and in that time readStream times out, it does not return the error again: no read
# error after the switch. Then the samples flow. (b) The error also ends by itself when a context of the run in force arrives:
# the failed run starts after all (vrt_sim -J 2: its normal context, the same epoch, then data) and the samples flow again.
# Each fails when its clear is removed from the module (mutation checks: done).
run failclear -t 25 -X 20000000 -D 600 -x 0.25 -- -r 40e6 -t 9 -R 20e6 -E 40e6 -N
expect_count 'the board.s receive run at 20000000 S/s does not start' 1
expect 'readStream: STREAM_ERROR'
expect 'errors: [1-9][0-9]* read errors, 0 after the last switch, [0-9]{7,} samples after the last error'
run failclear2 -t 25 -X 20000000 -J 2 -D 600 -x 0.25 -- -r 40e6 -t 9 -R 20e6 -N
expect_count 'the board.s receive run at 20000000 S/s does not start' 1
expect 'readStream: STREAM_ERROR'
expect 'errors: [1-9][0-9]* read errors, [0-9]+ after the last switch, [0-9]{7,} samples after the last error'
sim 'the failed run starts after all'
# the failed context of an older run (vrt_sim -I: another epoch after every context) is ignored, at 20 and at 80 MS/s
run failstale -t 15 -I -x 0.25 -- -r 20e6 -t 3
expect_not 'does not start'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = [4-6]\\.[0-9]+ MS/s, $CLEAN"
run failstale80 -t 15 -I -x 0.1 -- -r 80e6 -t 3
expect_not 'does not start'
expect_not 'refuses 80 MS/s'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (7\\.[5-9]|8\\.[0-4])[0-9]* MS/s, $CLEAN"
sim_not 'rate 40000000'
# A board whose probe is clean but that refuses 80 MS/s when it is executed (-Y; an image without the mode that answers the
# probe wrongly): the refusal is learned at the activation or while streaming and the module takes the next rate down.
# 60 MS/s rounds to 80, the refusal is learned at the activation and the module takes the next rate down, 40 MS/s (the nearest
# rate before 80 existed); while streaming the same. The rate list loses 80 MS/s. Paced at a quarter of real time (10 MS/s).
run no80 -t 15 -n -Y -x 0.25 -- -r 60e6 -t 3
expect 'the board refuses 80 MS/s'
expect 'the board runs 40000000 S/s, not the 80000000 S/s asked for'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
sim 'run: freq 2412000000 rate 40000000'
sim_not 'rate 80000000'
run no80live -t 20 -n -Y -x 0.25 -- -r 20e6 -t 6 -R 60e6
expect 'the board refuses 80 MS/s'
expect 'switched at .* rate 40000000, freq 2412000000'
expect 'END_BURST 1'
sim 'run: freq 2412000000 rate 40000000'
sim_not 'rate 80000000'
# the refusal is learned once: a second activation (the rate set again, -U) rounds 60 MS/s with the rates the link offers by
# then (40 MS/s is the nearest), and does not ask for 80 MS/s again
run no80c2 -t 25 -n -Y -x 0.25 -- -r 60e6 -t 2 -c 2 -U
expect_count 'the board refuses 80 MS/s' 1
expect '60000000 S/s requested, 40000000 S/s used'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
expect "cycle 1: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
# the acknowledge of the command that follows the refusal is lost: the activation sends again, with the rate that replaced 80
run no80lost -t 25 -n -Y -A 1 -x 0.25 -- -r 60e6 -t 3
expect_count 'the board refuses 80 MS/s' 1
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
sim_count 'ack lost' 1
sim 'run: freq 2412000000 rate 40000000'
sim_not 'rate 80000000'
# a refusal of 80 MS/s that is not "out of range" (here: device failure) is no image without the mode: no fallback
run no80code -t 12 -n -Y -e 0x40000000 -x 0.25 -- -r 60e6 -t 2
expect 'the board refused the settings'
expect_not 'the board refuses 80 MS/s'
sim_not 'rate 40000000'
# the out-of-range bit of the error word counts with others set (0x90000000: not executed and out of range): the fallback
run no80bits -t 15 -n -Y -e 0x90000000 -x 0.25 -- -r 60e6 -t 3
expect 'the board refuses 80 MS/s'
expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (9\\.[5-9]|10\\.[0-4])[0-9]* MS/s, $CLEAN"
sim 'run: freq 2412000000 rate 40000000'
sim_not 'rate 80000000'
# a board that reboots into an image with the mode (vrt_sim -z) is asked for 80 MS/s again: 60 MS/s asked for after it came back
run no80reboot -t 40 -n -Y -z 2:6 -x 0.25 -- -r 60e6 -t 20 -R 60e6
expect 'the board refuses 80 MS/s'
expect 'the board came back: 80 MS/s is offered again'
sim 'run: freq 2412000000 rate 80000000'
run gap -t 15 -g 1:100 -- -r 20e6 -t 3
expect 'zero samples (7199[0-9]|7200[0-9]), breaks 0'
expect 'lost [0-9]+ packets / 72000 samples'
# (a jump of the sample index of 2000 packets is over what the module fills, whatever the rate: 20 MS/s is enough)
run biggap -t 15 -g 1:2000 -- -r 20e6 -t 3
expect 'END_BURST 1, zero samples 0, breaks 1'
run restarts -t 15 -- -r 10e6 -t 1 -c 3
expect "cycle 2: [0-9]+ samples .* $CLEAN"
run switch -t 15 -- -r 20e6 -t 4 -R 8e6 -T 2450e6
expect 'switched at .* rate 8000000, freq 2450000000'
expect 'END_BURST 1'
sim 'run: freq 2450000000 rate 8000000'
run dies -t 2 -- -r 20e6 -t 8
expect 'link lost \(renewals go on\)'
expect 'timeouts [1-9]'
run refuse -t 6 -- -r 3e6 -f 5000e6 -t 1
expect '3200000 S/s used'
expect 'outside the board'
sim_not 'freq 5000000000'
run reboot -t 30 -z 1.5:6 -- -r 8e6 -f 2450e6 -t 11
expect 'link lost \(renewals go on\)'
expect 'END_BURST [1-9]'
# the board came back with its defaults: the settings were sent again, and the stream returned at them
sim_count 'run: freq 2450000000 rate 8000000' 2
sim_count 'subscriber on port' 2
run busy -t 8 -b -- -r 20e6 -t 1
expect 'busy: another application has the board \(VRTB\); add vrt_takeover=1'
expect 'stream: activateStream returned -16'
DEVX=,vrt_takeover=1 run takeover -r 8000000 -t 10 -b -- -r 8e6 -t 2
DEVX=
expect "cycle 0: [0-9]+ samples in .* = 8\\.0[0-9]* MS/s, $CLEAN"
sim 'takeover on port'
run stolen -r 8000000 -t 15 -o 1.5 -- -r 8e6 -t 8 -s
expect 'another host has the board.s stream \(VRTB\)'
expect 'link lost \(renewals go on\)'
expect 'sensor vrt_link_up = 0'
run noop -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T 2412e6 -R 8e6 -c 2
expect "cycle 0: [0-9]+ samples .* $CLEAN"
expect "cycle 1: [0-9]+ samples .* $CLEAN"
sim_count 'run: ' 2
run refused -r 8000000 -t 20 -m 2500e6 -- -r 8e6 -f 2412e6 -t 3 -T 2800e6 -c 2
expect 'refused, staying at 2412000000 Hz'
expect 'cycle 1: [0-9]+ samples .* timeouts 0, END_BURST 0'
sim_not 'freq 2800000000'
run refusedfirst -r 8000000 -t 12 -m 2500e6 -- -r 8e6 -f 2800e6 -t 1 -K -c 2
expect 'frequency: out of range'
expect 'sent: 2800000000 Hz gain -1 8000000 S/s'
# the module's own settings are what the board has again, and the second activation works
expect 'cycle 0: activation failed; now rate 8000000, freq 2412000000'
expect "cycle 1: [0-9]+ samples .* $CLEAN"
sim 'run: freq 2412000000'
sim_not 'freq 2800000000'
# contexts that carry another epoch than the board acknowledged: never in force
run wrongepoch -r 8000000 -t 12 -E 7 -- -r 8e6 -t 1
expect 'context does not show the settings epoch acknowledged'
run retunef -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T 2462e6
expect 'switched at .* freq 2462000000'
expect 'timeouts 0, END_BURST 0'
sim 'run: freq 2462000000'
# small retunes are sent (the context's tolerance never swallows them)
for d in 1000 50000 100000; do
	run "retune$d" -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T $((2412000000 + d))
	expect 'timeouts 0, END_BURST 0, zero samples ([0-9]{1,5}|[0-3][0-9]{5}), breaks 0'
	sim "run: freq $((2412000000 + d)) "
done
# the board rounds to a kHz plan: +300 Hz is a change of the request and a new run (as radio.c now)
run retune300 -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T 2412000300
expect 'timeouts 0, END_BURST 0, zero samples ([0-9]{1,5}|[0-3][0-9]{5}), breaks 0'
sim 'run: freq 2412000300 '
# or no new run (-k): accepted, the epoch does not move, nothing is lost
run retune300k -k -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T 2412000300
expect "$CLEAN"
sim_count 'run: ' 1
# a set during the activation is not lost, before and after the command
run actset1 -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 3 -X 2437e6 -Y 20
expect "cycle 0: .*timeouts 0"
sim_count 'run: freq 2437000000' 1
run actset2 -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 3 -X 2437e6 -Y 150
expect "cycle 0: .*timeouts 0"
sim 'run: freq 2437000000'
# a no-op set loses nothing, a real retune the ring restart (30 ms: 240000 samples at 8 MS/s) and no more
run noop2 -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T 2412e6 -R 8e6
expect "$CLEAN"
sim_count 'run: ' 1
run retune30 -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T 2462e6
expect 'zero samples ((2[0-9]|3[0-9])[0-9]{4}), breaks 0'
# a drag: 200 sets in a second reach the board as at most 20 commands a second
run drag -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -Z
expect 'storm: [0-9]+ sets'
sim_le 'change accepted' 26
# the stream is taken while sets come in: no call waits longer than about half a second
run stormsteal -r 8000000 -o 1.8 -t 20 -- -r 8e6 -f 2412e6 -t 5 -Z
expect 'max set call ([0-9]|[1-9][0-9]|[1-5][0-9][0-9]) ms'
run aba -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 6 -T 2412050000 -B 2412e6
expect 'timeouts 0, END_BURST 0'
expect '= (7\.[5-9]|8\.0)[0-9]* MS/s'
sim_count 'run: freq 2412000000' 2
sim_count 'run: freq 2412050000' 1
# a change to the top rate, 40 MS/s: one of the 40 MS/s cases (MS40=info only reports it)
hot_on
run retuner -t 20 -- -r 20e6 -f 2412e6 -t 4 -R 40e6
expect 'END_BURST 1'
sim 'run: freq 2412000000 rate 40000000'
hot_off
# 20 -> 80 -> 20 MS/s: the item width follows the rate (8 bit items, 4 bit ones, 8 bit ones), the ring restarts at each; the
# soapy_capture counter check follows the rate, so its breaks count only the runs (the switch read is not told apart)
hot_on
run retuner80 -t 25 -- -r 20e6 -f 2412e6 -t 6 -R 80e6 -E 20e6
expect 'END_BURST 2'
expect 'switched at .* rate 20000000, freq 2412000000'
expect 'the board.s rate is now 80000000 S/s \(4 bit items\)'
expect 'the board.s rate is now 20000000 S/s \(8 bit items\)'
sim_count 'run: freq 2412000000 rate 80000000' 1
sim_last 'run: ' 'rate 20000000'
# and a stream started after the switch is 4 bit from its first sample (cycle 1 runs at the rate the first one went to)
run switch80 -t 25 -- -r 20e6 -f 2412e6 -t 3 -R 80e6 -c 2
expect "cycle 1: [0-9]+ samples in [0-9.]+ s = (79\\.[5-9]|80\\.[0-4])[0-9]* MS/s, $CLEAN"
hot_off
run lostcmd -r 8000000 -t 20 -C 1 -- -r 8e6 -f 2412e6 -t 4 -T 2462e6
expect 'timeouts 0, END_BURST 0'
sim_count 'command lost' 1
sim 'run: freq 2462000000'
run lostack -r 8000000 -t 20 -A 1 -- -r 8e6 -f 2412e6 -t 4 -T 2462e6
expect 'timeouts 0, END_BURST 0'
sim_count 'ack lost' 1
sim_count 'run: freq 2462000000' 1
run lostrefusal -r 8000000 -t 20 -m 2500e6 -N 1 -- -r 8e6 -f 2412e6 -t 4 -T 2800e6
expect 'refused the settings'
# the settings are not known for the moment of the retry (good unknown: samples do not count): milliseconds, not seconds
expect "timeouts 0, END_BURST 0, zero samples [0-9]{1,5}, breaks 0"
expect 'freq 2412000000'
sim_count 'refusal lost' 1
sim_not 'freq 2800000000'
# every try of the refusal lost: the resend's refusal rolls the settings back, the stream is not left dark
run lostrefusal3 -r 8000000 -t 20 -m 2500e6 -N 3 -- -r 8e6 -f 2412e6 -t 6 -T 2800e6 -s
expect 'refused the settings'
expect '= [5-8]\.[0-9]+ MS/s'
sim_count 'refusal lost' 3
sim_not 'freq 2800000000'
expect 'sensor vrt_link_up = 1'
VRTHOST='[::1]' run ipv6 -r 8000000 -6 -t 15 -- -r 8e6 -t 3
VRTHOST=
expect 'vrt using IPv6'
expect "cycle 0: .* = (7\\.[5-9]|8\\.0)[0-9]* MS/s, $CLEAN"
# name with ::1 first and a board on IPv4 only: the next address is tried
VRTHOST=localhost run fallback -r 8000000 -t 15 -- -r 8e6 -t 2
VRTHOST=
expect 'vrt using IPv4'
expect "cycle 0: .* = (7\\.[5-9]|8\\.0)[0-9]* MS/s, $CLEAN"
run junk -r 8000000 -j -t 15 -- -r 8e6 -t 3 -s
expect "cycle 0: .* = (7\\.[5-9]|8\\.0)[0-9]* MS/s, $CLEAN"
expect 'sensor vrt_bad_packets = [1-9]'
# a frequency the board accepts but cannot tune: it streams nothing; 5 s on (the link is gone) the
# next setting still goes out
run silentfreq -r 8000000 -S 2437000000 -t 30 -- -r 8e6 -f 2412e6 -t 3 -T 2437e6 -W 7 -B 2462e6
sim 'accepted, no stream'
sim 'run: freq 2462000000'
# an executed command whose acknowledge is lost, then back to the old value: the board must not stay at the new one
run lostackback -r 8000000 -U 1 -A 2 -t 20 -- -r 8e6 -f 2412e6 -t 4 -T 2462e6 -W 0.25 -B 2412e6
sim_last 'run: freq' 'freq 2412000000 '
# manual gain 40, automatic, activate, manual again: the 40 is sent
run gainmode -r 8000000 -t 20 -- -r 8e6 -f 2412e6 -t 4 -M
sim_last 'run: freq' 'gain 40'
run nobody -t 0.1 -- -r 8e6 -t 1
expect 'no answer from'
# a receive-only board that answers the handshake but no state query (over its 10 a second, or a lost datagram) is not taken for
# the transmit image: that one is told by a TXPO to a TXPG, which this board does not send
run silentboard -t 15 -Q -- -r 8e6 -t 1
expect 'no answer from'
expect_not 'transmit image'

# ---- the transmit stream against tx_fake (apps/vrt_49_2/tools), when given ----
# trun <name> <tx_fake args> -- <extra device args> -- <soapy_tx args>: module output in $out, the fake's log in $simlog,
# the fake's exit status in $fakerc. One run, no retries: a check that is not clean is a failure.
trun() {
	local name=$1 fargs=() dev targs=() port
	shift
	while [ "$1" != "--" ]; do fargs+=("$1"); shift; done
	shift
	dev=$1; shift; shift
	targs=("$@")
	cur=$name
	skip=0
	if [ -n "${ONLY:-}" ] && [ "$ONLY" != "$name" ]; then skip=1; return; fi
	port=$((${PORTBASE:-20000} + RANDOM % 5000))
	"$FAKE" -p "$port" -d $((port + 1)) -t "${FAKET:-40}" "${fargs[@]}" 2>"$simlog" &
	local fp=$!
	sleep 0.3
	out=$(timeout 60 "$STX" "driver=esdr,vrt=127.0.0.1,vrt_port=$port,vrt_dport=$((port + 1))$dev" "${targs[@]}" 2>&1)
	# the fake ends by itself when the subscriber leaves (its summary line); one that never had a subscriber is killed
	for _ in $(seq 1 "${FAKEWAIT:-20}"); do kill -0 "$fp" 2>/dev/null || break; sleep 0.1; done
	kill "$fp" 2>/dev/null; wait "$fp" 2>/dev/null; fakerc=$?
}
# nz: the nonzero words tx_fake counted are the samples soapy_tx says it wrote: no packet lost or repeated, also
# whole ones (the tone's phase is the same in every packet), and no sample dropped by the module
nz() {
	[ "$skip" = 1 ] && return
	local w f
	w=$(echo "$out" | sed -n 's/^tx: \([0-9]*\) samples.*/\1/p')
	f=$(sed -n 's/.* \([0-9]*\) nonzero words.*/\1/p' "$simlog" | tail -n 1)
	if [ -n "$w" ] && [ "$w" = "$f" ]; then echo "ok   $cur: $w samples written, $f nonzero words on the wire"; else echo "$FT $cur: written '$w', nonzero words on the wire '$f'"; bad; fi
}
# The transmit cases that count underruns, resyncs and slips run against a deep model board and a loopback without a wire:
# a shared 2 vCPU runner stalls the sender thread for a few ms now and then, the real board's credit depth is 19 packets
# (0.67 ms at 20 MS/s, 0.33 ms at 40) and one stall is then an underrun, a resync and a slip (CI: UNDERFLOW 1, TIME_ERROR 1,
# starved 0 packets, board underruns 1). 200 packets are 7 ms at 20 MS/s (3.5 ms at 40), and tx_max_mbps=3000 lets the
# sender catch up after a late wake at line speed. The model board queues 510 packets beyond its window at most (iq8: 358020
# words, 510 packets of 702; w32: 179010 words, so 255 of 702, at any rate), and its data socket holds the catch-up burst, the
# first window and the depth (166 packets at the default net.core.rmem_max of 212992, 3277 at 8 MiB: CI raises it): 200 is
# below both for both formats, a deeper one is clamped by tx_fake and vrt_sim with a message (tx_board.h). Those runs test the
# module's conversion, ring, sender and protocol; the real board's margin is tests/regression's on the hardware. The pacing
# against the real, shallow depth stays covered by one case (tx-CS8-20, reported only under MS40=info). DEEP: tx_fake's
# argument, DEEPSIM: vrt_sim's, NOWIRE: the device's.
DEEP='-H 200'
DEEPSIM='-T 200'
NOWIRE=',tx_max_mbps=3000'
if [ -n "$STX" ] && [ -n "$FAKE" ]; then
	OKRUN='0 bad headers, 0 wrong payloads'
	# the stream index follows the words (no jump, no repeat) and the tone's phase is the one of the index
	OKIDX='nonzero words, 0 gaps, 0 dups, 0 slips'
	TXCLEAN='UNDERFLOW 0, TIME_ERROR 0, END_BURST acks 1'
	# the model board: no window closed short, no word lost or late
	OKBOARD='board: underruns 0, lost 0, late 0'
	for rate in 20 40; do
		for fmt in CS8 CF32; do
			# 40 MS/s: a window is 0.8 ms there, and a shared host stalls a thread for that long now and then (vrt_tx, with the
			# sender of the same core, underruns in more than half of its 3 s runs against the real board's credit depth of
			# 0.33 ms on the loopback). The model board here is deep and the loopback has no wire (see DEEP above): the run tests
			# the module's conversion, ring and sender at 40 MS/s, not the margin of the real board, and it is clean, strictly.
			# 20 MS/s: the same, except tx-CS8-20: the real depth, the pacing against a shallow TXAK depth
			if [ "$rate" = 40 ]; then hot_on; trun "tx-$fmt-$rate" -B $DEEP -- "$NOWIRE" -- -r ${rate}e6 -t 3 -F $fmt
			elif [ "$fmt" = CS8 ]; then hot_on; trun "tx-$fmt-$rate" -B -- "" -- -r ${rate}e6 -t 3 -F $fmt
			else trun "tx-$fmt-$rate" -B $DEEP -- "$NOWIRE" -- -r ${rate}e6 -t 3 -F $fmt; fi
			expect "TX channels 1, RX channels 0"
			expect 'hardware ESP-SDR transmit-only \(DAC stream over UDP\), full duplex 0'
			expect "tx: [0-9]+ samples in [0-9.]+ s, timeouts [0-9]+, $TXCLEAN"
			expect 'sensor vrt_tx_resyncs = 0'
			expect 'sensor vrt_tx_clipped = 0'
			sim "$OKRUN"
			sim "$OKIDX"
			sim "$OKBOARD"
			sim 'peak 1;'
			nz
			sim "tx_fake: run: $rate MS/s, fmt 0"
			hot_off
		done
	done
	trun tx-CS16-20 -B $DEEP -- "$NOWIRE" -- -r 20e6 -t 2 -F CS16
	expect "$TXCLEAN"
	sim "$OKRUN"
	sim "$OKIDX"
	sim "$OKBOARD"
	nz
	# ready DAC words (10 bit), the board's own tone as w32
	trun tx-w32 -B $DEEP -- ",tx_fmt=w32$NOWIRE" -- -r 20e6 -t 2 -F CS16 -W
	expect "$TXCLEAN"
	sim "$OKRUN"
	sim 'tx_fake: run: 20 MS/s, fmt 1'
	sim "$OKIDX"
	sim 'peak 1;'
	nz
	# w32 at 40 MS/s is 1.3 Gb/s on the wire: refused at the activation, unless the cap is lifted
	trun tx-w32-40 -- ",tx_fmt=w32" -- -r 40e6 -t 1 -F CS16
	expect 'over tx_max_mbps'
	expect 'activateStream failed'
	# RF asked, the board refuses TXGO three times (not armed), then accepts: announced once, then clean
	trun tx-rf-wait -B -R 3 $DEEP -- ",tx_rf=1,tx_arm_wait=20$NOWIRE" -- -r 20e6 -t 2
	expect 'waiting for `tx arm <minutes>` on the board.s UART \(subscriber 127\.0\.0\.1\)'
	expect "$TXCLEAN"
	sim "$OKRUN"
	sim 'tx_fake: run: 20 MS/s, fmt 0, flags 1'
	sim "$OKIDX"
	nz
	[ "$skip" = 1 ] || { [ "$(echo "$out" | grep -c 'waiting for `tx arm')" = 1 ] && echo "ok   $cur: announced once" || { echo "$FT $cur: announced once"; bad; }; }
	# RF refused for good: the stream fails to activate with the arming hint
	trun tx-rf-refused -- ",tx_rf=1,tx_arm_wait=2" -- -r 20e6 -t 1
	expect 'activateStream failed'
	expect 'refused RF \(code 5\): not armed within 2 s'
	# a deactivation from another thread while the activation still waits for `tx arm` ends the wait at once, not after
	# tx_arm_wait (60 s here): the activation fails with the reason (soapy_tx -X: deactivateStream 1.5 s in)
	FAKEWAIT=10 trun tx-abort -R 1000 -- ",tx_rf=1,tx_arm_wait=60" -- -r 20e6 -t 1 -X 1500
	expect 'waiting for `tx arm <minutes>` on the board.s UART'
	expect 'stopped while starting'
	expect 'activateStream failed after 1\.[0-9]{2} s'
	# the same soon after it began (setting up, or in its handshake: whichever it is in by then, it ends at once)
	FAKEWAIT=10 trun tx-abort-early -R 1000 -- ",tx_rf=1,tx_arm_wait=60" -- -r 20e6 -t 1 -X 20
	expect 'stopped while starting'
	expect 'activateStream failed after 0\.[0-9]{2} s'
	# a TXAK that allows no whole packet (max_words 0, or 1 for iq8) fails the activation with that reason (not a division
	# by zero in the sender)
	trun tx-badack-iq8 -M 1 -- "" -- -r 20e6 -t 1
	expect 'activateStream failed'
	expect "allows 1 words a packet: no whole packet fits"
	trun tx-badack-w32 -M 0 -- ",tx_fmt=w32" -- -r 20e6 -t 1
	expect 'activateStream failed'
	expect "allows 0 words a packet: no whole packet fits"
	# the amplitude limit: scale 8 over tx_max_amp 4 is clipped and counted, once in the log
	trun tx-clip -- "" -- -r 20e6 -t 2 -A 8
	expect 'samples above 4 iq8 counts are clipped'
	expect 'sensor vrt_tx_clipped = [1-9][0-9]*'
	sim 'peak 4;'
	[ "$skip" = 1 ] || { [ "$(echo "$out" | grep -c 'are clipped')" = 1 ] && echo "ok   $cur: logged once" || { echo "$FT $cur: logged once"; bad; }; }
	trun tx-allowamp -- ",tx_allow_amp=1" -- -r 20e6 -t 2 -A 8
	expect 'sensor vrt_tx_clipped = 0'
	expect_not 'are clipped'
	sim 'peak 8;'
	# two bursts in one activation: END_BURST ends the session, the next write starts another
	FAKET=14 FAKEWAIT=160 trun tx-bursts -B -K $DEEP -- "$NOWIRE" -- -r 20e6 -t 1 -b 2
	expect 'burst 1: '
	expect 'END_BURST acks 2'
	expect_not 'WRITE ERROR'
	sim_count 'tx_fake: run: ' 2
	sim "$OKRUN"
	sim "$OKIDX"
	nz
	# a burst that is not a whole number of packets: the last packet is padded with zeros (1000100 samples are 1424
	# packets of 702 and 452 more: 250 words of padding), none of the samples is lost
	trun tx-tail -B $DEEP -- "$NOWIRE" -- -r 20e6 -n 1000100
	expect "$TXCLEAN"
	sim "$OKRUN"
	sim "$OKIDX"
	sim ' 250 padded words'
	nz
	# a model board deeper than its wait queue (tx_board.h: 510 packets beyond the window) or its data socket holds says so and
	# is clamped to it: the run is clean, no packet the sender put beyond the window is dropped (far), for both wire formats
	trun tx-depth-clamp -B -H 100000 -- "$NOWIRE" -- -r 20e6 -t 1 -F CS16
	expect "$TXCLEAN"
	sim 'tx_fake: -H 100000 is a depth of [0-9]+ words, over the [0-9]+ (the model board queues|the data socket holds .*) for packets of 702 words: clamped'
	sim "$OKRUN"
	sim "$OKIDX"
	sim 'board: underruns 0, lost 0, late 0, far 0,'
	nz
	trun tx-depth-clamp-w32 -B -H 100000 -- ",tx_fmt=w32$NOWIRE" -- -r 20e6 -t 1 -F CS16 -W
	expect "$TXCLEAN"
	sim 'tx_fake: -H 100000 is a depth of [0-9]+ words, over the [0-9]+ (the model board queues|the data socket holds .*) for packets of 351 words: clamped'
	sim "$OKRUN"
	sim "$OKIDX"
	sim 'board: underruns 0, lost 0, late 0, far 0,'
	nz
	# short bursts, one session each: every END_BURST is honoured (it is not lost with the session's restart), each
	# burst's ack arrives, and each burst plays all of its samples (4096 = 5 packets and 586: 116 words of padding)
	FAKET=40 FAKEWAIT=400 trun tx-short -B -K $DEEP -- "$NOWIRE" -- -r 20e6 -n 4096 -b 5
	expect 'END_BURST acks 5'
	expect_not 'WRITE ERROR'
	sim_count 'tx_fake: run: ' 5
	sim "$OKRUN"
	sim "$OKIDX"
	sim ' 580 padded words'
	nz
	# the same without waiting for each burst's end: the next write waits for the old session to end and the new one to
	# be set up; the events of all bursts are still there at the end
	FAKET=40 FAKEWAIT=400 trun tx-quick -B -K $DEEP -- "$NOWIRE" -- -r 20e6 -n 4096 -b 5 -Q
	expect 'END_BURST acks 5'
	expect_not 'WRITE ERROR'
	sim_count 'tx_fake: run: ' 5
	sim "$OKRUN"
	sim "$OKIDX"
	sim ' 580 padded words'
	nz
	# deactivation right after the last write, while the second session is being set up: what was queued is played
	FAKET=30 FAKEWAIT=300 trun tx-deact -B -K $DEEP -- "$NOWIRE" -- -r 20e6 -n 100000 -b 2 -Q -D
	expect_not 'WRITE ERROR'
	expect_not 'were queued and not played'
	sim_count 'tx_fake: run: ' 2
	sim "$OKRUN"
	sim "$OKIDX"
	nz
	# the application stalls for 150 ms (the ring holds 50): zeros are played, UNDERFLOW says so, the data goes on in order
	trun tx-stall -B -- "" -- -r 20e6 -t 2 -P 150
	expect 'UNDERFLOW [1-9]'
	expect 'starved [1-9][0-9]* packets'
	expect_not 'WRITE ERROR'
	sim "$OKRUN"
	# no END_BURST: deactivateStream drains the ring and ends the run
	trun tx-drain -B -- "" -- -r 20e6 -t 2 -E
	expect 'tx stopped: 39999960 samples written'
	sim "$OKRUN"
	# a board that does not run the transmit image (receive-only: vrt_sim answers commands, not TXGO)
	port=$((${PORTBASE:-20000} + RANDOM % 5000))
	"$SIM" -p "$port" -t 15 2>"$simlog" &
	sp=$!
	sleep 0.3
	cur=tx-receive-only
	out=$(timeout 40 "$STX" "driver=esdr,vrt=127.0.0.1,vrt_port=$port" -t 1 2>&1)
	kill "$sp" 2>/dev/null; wait "$sp" 2>/dev/null
	skip=0
	if [ -z "${ONLY:-}" ] || [ "$ONLY" = "$cur" ]; then
		expect 'TX channels 0, RX channels 1'
		expect 'hardware ESP-SDR receive-only \(VITA 49.2 over UDP\), full duplex 0'
		expect 'this board runs the receive-only image: it receives only'
	fi
	# receive from the transmit image: refused with the reason
	port=$((${PORTBASE:-20000} + RANDOM % 5000))
	"$FAKE" -p "$port" -d $((port + 1)) -t 15 2>"$simlog" &
	fp=$!
	sleep 0.3
	cur=tx-image-rx
	out=$("$CAP" "driver=esdr,vrt=127.0.0.1,vrt_port=$port" -r 20e6 -t 1 2>&1)
	kill "$fp" 2>/dev/null; wait "$fp" 2>/dev/null
	if [ -z "${ONLY:-}" ] || [ "$ONLY" = "$cur" ]; then
		expect 'runs the transmit-only image: it does not receive'
	fi
	# nobody there
	cur=tx-nobody
	out=$(timeout 40 "$STX" "driver=esdr,vrt=127.0.0.1,vrt_port=29998" -t 1 2>&1)
	if [ -z "${ONLY:-}" ] || [ "$ONLY" = "$cur" ]; then
		expect 'no answer from'
	fi
fi
# ---- the half duplex image (vrt_sim -H, apps/vrt_49_2): one board, one subscriber, receive and transmit one at a time ----
# hrun <name> <vrt_sim args> -- <client> <extra device args> <client args>: the sim runs with its data port on port + 1.
hrun() {
	local name=$1 sargs=() port bin dev
	shift
	while [ "$1" != "--" ]; do sargs+=("$1"); shift; done
	shift
	bin=$1 dev=$2
	shift 2
	cur=$name
	skip=0
	if [ -n "${ONLY:-}" ] && [ "$ONLY" != "$name" ]; then skip=1; return; fi
	port=$((${PORTBASE:-20000} + RANDOM % 5000))
	"$SIM" -p "$port" -H $((port + 1)) -t "${SIMT:-60}" "${sargs[@]}" 2>"$simlog" &
	local sp=$!
	sleep 0.3
	out=$(timeout 90 "$bin" "driver=esdr,vrt=127.0.0.1,vrt_port=$port,vrt_dport=$((port + 1))$dev" "$@" 2>&1)
	kill "$sp" 2>/dev/null; wait "$sp" 2>/dev/null
}
# one run of the sim's transmit side, clean: its line says so
HDXRUN='over \(TXEN\): .* 0 bad headers, 0 wrong payloads, 0 dropped; [0-9]+ nonzero words, 0 gaps, 0 dups, 0 slips, 0 padded words, [0-9]+ zero packets, peak 1; board: underruns 0, lost 0, late 0, far 0'
if [ -n "$STX" ] && [ -n "$HDX" ]; then
	# the image is told by what it answers: a state query and a TXAK to a TXGO (before it subscribes): both is the half
	# duplex image, with a receive and a transmit channel; it transmits like the transmit-only image
	hrun hdx-detect $DEEPSIM -- "$STX" "$NOWIRE" -r 20e6 -t 2
	expect 'vrt using IPv4; 127\.0\.0\.1:[0-9]+ is the half duplex image \(apps/vrt_49_2\)'
	expect 'TX channels 1, RX channels 1'
	expect 'hardware ESP-SDR vrt_49_2 \(half duplex VITA 49.2 over UDP\), full duplex 0'
	expect "tx: [0-9]+ samples in [0-9.]+ s, timeouts [0-9]+, $TXCLEAN"
	sim "$HDXRUN"
	sim 'nonzero words, 0 gaps, 0 dups, 0 slips'
	nz
	# the same clamp of the half duplex board model's depth (vrt_sim -T)
	hrun hdx-depth-clamp -T 100000 -- "$STX" "$NOWIRE" -r 20e6 -t 1
	expect "tx: [0-9]+ samples in [0-9.]+ s, timeouts [0-9]+, $TXCLEAN"
	sim 'vrt_sim: -T 100000 is a depth of [0-9]+ words, over the [0-9]+ (the model board queues|the data socket holds .*) for packets of 702 words: clamped'
	sim "$HDXRUN"
	sim 'board: underruns 0, lost 0, late 0, far 0'
	# it receives like the receive-only image
	hrun hdx-rx -- "$CAP" "" -r 20e6 -t 2
	expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (19\\.[5-9]|20\\.[0-4])[0-9]* MS/s, $CLEAN"
	# one device, both streams: the transmit stream pauses the receive stream (no samples, timeouts), which resumes by itself
	# after it, the first samples flagged END_BURST (the gap); the other order: the receive stream is activated while the
	# transmit stream is active and starts when it is deactivated. Both runs reach the board clean.
	hrun hdx-roundtrip $DEEPSIM -- "$HDX" "$NOWIRE" -r 20e6 -s 1 -t 1 -Q
	expect 'hdx: TX channels 1, RX channels 1, hardware ESP-SDR vrt_49_2 .*, full duplex 0'
	expect 'hdx: phase 1: RX alone: [1-9][0-9]* samples, timeouts 0, END_BURST 0'
	expect 'hdx: phase 2: TX wrote 19999980 samples; RX meanwhile: 0 samples, timeouts [0-9]+ \(END_BURST acks: 1\)'
	expect 'hdx: phase 2: RX frequency set during TX: took 0\.0[0-9] s'
	expect 'hdx: phase 3: RX resumed after [0-9.]+ s: resumes 1, flagged END_BURST 1'
	sim_last 'run: freq' 'freq 2442000000 rate 20000000'
	expect 'hdx: phase 4: RX again: [1-9][0-9]* samples'
	expect 'hdx: phase 5: RX activated while TX is active: returned 0'
	expect 'hdx: phase 5: TX wrote 19999980 samples; RX meanwhile: 0 samples \(END_BURST acks: 1\)'
	expect 'hdx: phase 6: RX started after the transmit stream: after [0-9.]+ s, [1-9][0-9]* samples'
	expect_not 'link lost \(renewals go on\)'
	expect 'the board transmits: the receive stream of this device pauses'
	expect 'the board transmits: the receive stream starts when the transmit stream is deactivated'
	expect_not 'WRITE ERROR'
	expect 'hdx: done \(RX errors 0\)'
	# the receive stream that was queued during the transmit run starts without a gap (the one that paused has the
	# discontinuity, flagged; the setting made during the pause reaches the board after it, and the board's ring restarts for it)
	expect 'rx stopped: [0-9]+ samples, 0 snapshots, 0 gaps'
	expect 'rx stopped: [0-9]+ samples, 0 snapshots, [12] gaps \([0-9]+ zero filled, 1048576 skipped\)'
	sim_count 'tx run [0-9]+: 20 MS/s' 2
	sim_count "$HDXRUN" 2
	sim_count ' 19999980 nonzero words' 2
	sim_count 'VRTX' 2
	sim_not 'bad command'
	# a transmit stream longer than the silence that means "link lost" (5 s) does not make the paused receive stream
	# report a lost link, and the receive stream resumes after it
	hrun hdx-long -- "$HDX" "" -r 20e6 -s 1 -t 6.5
	expect_not 'link lost \(renewals go on\)'
	expect 'hdx: phase 2: TX wrote [0-9]+ samples; RX meanwhile: 0 samples'
	expect 'hdx: phase 3: RX resumed after [0-9.]+ s: resumes 1, flagged END_BURST 1'
	expect 'hdx: phase 4: RX again: [1-9][0-9]* samples'
	expect 'hdx: done \(RX errors 0\)'
	# a flowgraph starts its source and its sink in their own threads: both activations at once, in both orders and with
	# staggers inside the receive stream's start (the transmit stream waits for it): both succeed, the burst goes through,
	# the receive stream delivers again after it; none of the runs is killed
	hrun hdx-conc $DEEPSIM -- "$HDX" "$NOWIRE" -r 20e6 -X 12
	expect 'hdx: concurrency: 12 rounds, 0 bad'
	expect_not 'conc [0-9]+: activation'
	expect_not 'WRITE ERROR'
	sim_count 'tx run [0-9]+: 20 MS/s' 12
	sim_count "$HDXRUN" 12
	# a flowgraph with a burst sink: the transmit stream stays activated, the receive stream delivers in the pauses between
	# the bursts (the board is back to receiving after each END_BURST) and is told END_BURST on each resume
	hrun hdx-bursts $DEEPSIM -- "$HDX" "$NOWIRE" -r 20e6 -G 4
	expect 'hdx: bursts: 4, resumes 4, flagged END_BURST 4, bad 0'
	sim_count 'tx run [0-9]+: 20 MS/s' 4
	sim_count "$HDXRUN" 4
	# the subscription is let go of when both streams are gone, whatever the order: another application subscribes at once
	# (the sim says VRTB to a second subscriber while the first one is there: 5 s, or until its VRTX)
	howed() {
		local name=$1 mode=$2 port o1 o2
		cur=$name
		skip=0
		if [ -n "${ONLY:-}" ] && [ "$ONLY" != "$name" ]; then skip=1; return; fi
		port=$((${PORTBASE:-20000} + RANDOM % 5000))
		"$SIM" -p "$port" -H $((port + 1)) -t 60 2>"$simlog" &
		local sp=$!
		sleep 0.3
		local d="driver=esdr,vrt=127.0.0.1,vrt_port=$port,vrt_dport=$((port + 1))"
		o1=$(timeout 60 "$HDX" "$d" -r 20e6 -O "$mode" 2>&1)
		out=$(timeout 60 "$CAP" "$d" -r 20e6 -t 1 2>&1)
		kill "$sp" 2>/dev/null; wait "$sp" 2>/dev/null
		[ "$skip" = 1 ] || { echo "$o1" | grep -q "hdx: owed $mode: both streams deactivated" && echo "ok   $cur: both streams were gone" || { echo "FAIL $cur: first client: $o1"; bad; }; }
	}
	howed hdx-owed-1 1
	expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (19\\.[5-9]|20\\.[0-4])[0-9]* MS/s, $CLEAN"
	expect_not 'busy'
	howed hdx-owed-2 2
	expect "cycle 0: [0-9]+ samples in [0-9.]+ s = (19\\.[5-9]|20\\.[0-4])[0-9]* MS/s, $CLEAN"
	expect_not 'busy'
	# the board is held by another application: both activations at once end busy (-EBUSY), or the receive stream armed
	# behind the transmit activation is told by its first read
	hrun hdx-conc-held -b -- "$HDX" "" -r 20e6 -H
	expect 'hdx: held: 6 rounds, 0 bad'
	# the board's switch of the mode is slow (1.5 s from the TXGO to the TXAK, the retries are not answered meanwhile)
	hrun hdx-slowgo -W 1500 $DEEPSIM -- "$HDX" "$NOWIRE" -r 20e6 -s 1 -t 1
	expect 'hdx: phase 2: TX activated after [12]\.[0-9]{2} s'
	expect 'hdx: phase 2: TX wrote [0-9]+ samples; RX meanwhile: 0 samples'
	expect 'hdx: phase 3: RX resumed after [0-9.]+ s: resumes 1, flagged END_BURST 1'
	expect 'hdx: done \(RX errors 0\)'
	sim "$HDXRUN"
	# the state query is lost or over its budget but the TXGO is answered: not the transmit image (it answers the query too):
	# the query is tried again before the module decides (-q 4 loses the first four, three at the open and one more)
	hrun hdx-lostquery -q 4 -- "$STX" "" -r 20e6 -t 1
	expect 'is the half duplex image \(apps/vrt_49_2\)'
	expect 'TX channels 1, RX channels 1'
	# a second application never pauses the first: B asks for the board while A has it, A is not disturbed and B is
	# refused as busy (-EBUSY), whichever direction each of them has. A: a receive stream (5 s) ...
	hbusy() {
		local name=$1 a=$2 adev=$3 b=$4 bdev=$5 wait=$6 port ao=$simlog.a
		shift 6
		cur=$name
		skip=0
		if [ -n "${ONLY:-}" ] && [ "$ONLY" != "$name" ]; then skip=1; return; fi
		port=$((${PORTBASE:-20000} + RANDOM % 5000))
		"$SIM" -p "$port" -H $((port + 1)) -t 60 ${HSIM:-} 2>"$simlog" &
		local sp=$!
		sleep 0.3
		local d="driver=esdr,vrt=127.0.0.1,vrt_port=$port,vrt_dport=$((port + 1))"
		eval "timeout 60 \"$a\" \"$d$adev\" $AARGS" >"$ao" 2>&1 &
		local ap=$!
		sleep "$wait"
		out=$(timeout 60 "$b" "$d$bdev" "$@" 2>&1)
		wait "$ap"
		kill "$sp" 2>/dev/null; wait "$sp" 2>/dev/null
		aout=$(cat "$ao"); rm -f "$ao"
	}
	AARGS='-r 20e6 -t 5'
	hbusy hdx-busy-rx "$CAP" "" "$STX" "" 2.5 -r 20e6 -t 1
	expect 'TX channels 1, RX channels 1'
	expect 'activateStream failed after [0-9.]+ s: -16'
	expect 'busy: another application has the board'
	[ "$skip" = 1 ] || { echo "$aout" | grep -Eq "cycle 0: .* $CLEAN" && echo "ok   $cur: the first application's receive is not disturbed" || { echo "FAIL $cur: the first application's receive: $aout"; bad; }; }
	AARGS='-r 20e6 -t 4'
	HSIM=$DEEPSIM hbusy hdx-busy-tx "$STX" "$NOWIRE" "$CAP" "" 2.5 -r 20e6 -t 1
	expect 'stream: activateStream returned -16'
	expect 'busy: another application has the board'
	[ "$skip" = 1 ] || { echo "$aout" | grep -Eq "tx: [0-9]+ samples in [0-9.]+ s, timeouts [0-9]+, $TXCLEAN" && echo "ok   $cur: the first application's transmit is not disturbed" || { echo "FAIL $cur: the first application's transmit: $aout"; bad; }; }
	sim "$HDXRUN"
	sim_count 'tx run [0-9]+: ' 1
	# the board is held by another host from the start: the module still takes it for the half duplex image (TXAK code 6 to a
	# TXGO of a host that is not the subscriber), and both directions are refused as busy
	hrun hdx-held -b -- "$STX" "" -r 20e6 -t 1
	expect 'TX channels 1, RX channels 1'
	expect 'hardware ESP-SDR vrt_49_2'
	expect 'activateStream failed after [0-9.]+ s: -16'
	expect 'busy: another application has the board'
	hrun hdx-held-rx -b -- "$CAP" "" -r 20e6 -t 1
	expect 'stream: activateStream returned -16'
	expect 'busy: another application has the board'
	# a one core build does not transmit: TXAK code 8 to the subscriber's TXGO
	hrun hdx-onecore -O -- "$STX" "" -r 20e6 -t 1
	expect 'TX channels 1, RX channels 1'
	expect 'activateStream failed'
	expect 'this image does not transmit \(TXAK code 8'
	# 40 MS/s (MS40=info only reports them): the same round trip, the board model's credit deepened as at 20 MS/s
	hot_on
	hrun hdx-roundtrip-40 $DEEPSIM -- "$HDX" "$NOWIRE" -r 40e6 -s 1 -t 2
	expect 'hdx: phase 2: TX wrote [0-9]+ samples; RX meanwhile: 0 samples'
	expect 'hdx: phase 3: RX resumed after [0-9.]+ s: resumes 1, flagged END_BURST 1'
	expect 'hdx: done \(RX errors 0\)'
	sim "$HDXRUN"
	hot_off
fi
[ "$infos" = 0 ] || echo "info: $infos check(s) of the 40 MS/s and real depth cases failed and were only reported (MS40=info)"
exit $fail
