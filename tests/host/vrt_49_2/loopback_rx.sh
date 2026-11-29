#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# vrt_udp against vrt_fake on 127.0.0.1: a clean stream (exit 0, an unbroken ramp), packets lost on
# the network (exit 1, zeros where they were, the file as long as the time), samples dropped by
# the board (exit 1), the over-range flag against the samples (vrt_fake -O: exact false and
# missed counts). Usage: loopback_rx.sh <vrt_udp> <vrt_fake>   (nothing leaves the machine)
set -u
UDP=$1
FAKE=$2
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
fail=0

run() { # name fake-args udp-args expected-exit
	local name=$1 fargs=$2 uargs=$3 want=$4 port=$((20000 + RANDOM % 20000))
	"$FAKE" -p "$port" $fargs 2>"$dir/$name.fake.log" &
	local fp=$!
	sleep 0.3
	timeout 40 "$UDP" 127.0.0.1 -p "$port" -o "$( [ "$name" = diskfull ] && echo /dev/full || echo "$dir/$name.cs8")" -b 16 $uargs 2>"$dir/$name.log"
	local got=$?
	kill "$fp" 2>/dev/null; wait "$fp" 2>/dev/null
	if [ "$got" != "$want" ]; then
		echo "FAIL $name: exit $got, wanted $want"; tail -5 "$dir/$name.log"; fail=1
	else
		echo "ok   $name: exit $got"
	fi
}

run clean "-t 8 -r 2000000" "-t 2.5" 0
run netloss "-t 8 -r 2000000 -d 40" "-t 2.5" 1
run boardloss "-t 8 -r 2000000 -l 60" "-t 2.5" 1
grep -q "dropped by the board: [1-9][0-9]* packets / [1-9][0-9]* samples" "$dir/boardloss.log" && echo "ok   boardloss: packets and samples" ||
	{ echo "FAIL boardloss: summary"; tail -2 "$dir/boardloss.log"; fail=1; }
# the settings: a command, its acknowledge, a new rate and a new time axis, then the clean capture
run settings "-t 12 -r 1000000" "-r 1000000 -f 2412000000 -g auto -t 2.5" 0
# the settings restart the run inside the subscription, and the board (vrt_fake too) flags the new run's first packet with
# sample loss: that is about samples before the capture, not a board loss of it
grep -q "dropped by the board: 0 packets / 0 samples" "$dir/settings.log" && echo "ok   settings: no board loss" ||
	{ echo "FAIL settings: board loss in the summary"; tail -2 "$dir/settings.log"; fail=1; }
# the first command is lost: the tool sends it again
run lostcmd "-t 12 -r 1000000 -k 1" "-r 1000000 -f 2412000000 -t 2.5" 0
# the VRTK is lost: the first context packet or data says the board has us
run lostk "-t 12 -r 1000000 -K 1" "-r 1000000 -f 2412000000 -t 2.5" 0
# a new subscription right after the stop of the last one, from the same host, with other settings
(
	port=$((20000 + RANDOM % 20000))
	"$FAKE" -p "$port" -t 20 -r 2000000 2>"$dir/resub.fake.log" &
	fp=$!
	sleep 0.3
	timeout 30 "$UDP" 127.0.0.1 -p "$port" -r 2000000 -t 1.5 -o "$dir/resub1.cs8" -b 16 2>"$dir/resub1.log"; r1=$?
	timeout 30 "$UDP" 127.0.0.1 -p "$port" -r 1000000 -t 2 -o "$dir/resub2.cs8" -b 16 2>"$dir/resub2.log"; r2=$?
	kill "$fp" 2>/dev/null; wait "$fp" 2>/dev/null
	if [ "$r1$r2" = 00 ]; then echo "ok   resub: both runs exit 0"; else echo "FAIL resub: $r1 $r2"; tail -3 "$dir/resub2.log"; exit 1; fi
) || fail=1
# a dead board: nothing for 5 s, the tool ends with an error and does not hang
# the board refuses the settings: the tool says so and exits 4, it does not carry on as if executed
run refused "-t 12 -r 1000000 -x" "-r 1000000 -f 2412000000 -t 2" 4
# a dead board:
run dead "-t 20 -r 2000000 -D 2" "-t 30" 1
# a board that reboots: the cookie is gone, the tool subscribes again, the time axis restarts: a loss
run reboot "-t 20 -r 2000000 -R 2" "-t 6" 1
# 80 MS/s: the board's 4 bit items (the context's payload format says so): int8 I,Q pairs in the file, or with --raw the packets'
# bytes (one a sample); packets lost on the network are zeros of the samples' size either way
run clean80 "-t 8 -r 80000000" "-t 0.4" 0
run raw80 "-t 8 -r 80000000" "-t 0.4 --raw" 0
run netloss80 "-t 8 -r 80000000 -d 400" "-t 0.5" 1
run rawloss80 "-t 8 -r 80000000 -d 400" "-t 0.5 --raw" 1
# a change of the rate from 20 to 80 MS/s by a command: the new context has the 4 bit format, the file goes on as int8 pairs
run to80 "-t 12 -r 20000000" "-r 80000000 -f 2412000000 -t 0.4" 0
# a run that does not start (vrt_fake -X): the board's context says so (Valid Data enabled and clear) once a second and no data
# follows: vrt_udp warns once, not each second, and writes no sample; and when the rate is set to another it flows again
port=$((20000 + RANDOM % 20000))
"$FAKE" -p "$port" -t 14 -r 80000000 -X 80000000 2>"$dir/failed.fake.log" &
fp=$!
sleep 0.3
timeout 4.5 "$UDP" 127.0.0.1 -p "$port" -o "$dir/failed.cs8" -b 16 2>"$dir/failed.log"
kill "$fp" 2>/dev/null; wait "$fp" 2>/dev/null
w=$(grep -c 'does not start' "$dir/failed.log")
sz=$(stat -c %s "$dir/failed.cs8")
if [ "$w" = 1 ] && [ "$sz" = 0 ]; then echo "ok   failedrun: one warning in 4.5 s (3 failed contexts), no samples"; else echo "FAIL failedrun: $w warnings, $sz bytes"; cat "$dir/failed.log"; fail=1; fi
run failedfix "-t 12 -r 80000000 -X 80000000" "-r 40000000 -f 2412000000 -t 0.4" 0
# the over-range flag against the samples (vrt_fake -O: a cycle of 4 packets: flag+0x7f, flag alone, 0x80 alone, neither):
# "false" and "missed" are each a quarter of the packets (a floor or ceiling of it), "overrange packets" half
run overflag "-t 8 -r 2000000 -O" "-t 2.5" 0
if sum=$(grep 'overrange packets' "$dir/overflag.log" | tail -1) && [ -n "$sum" ]; then
	pk=$(echo "$sum" | sed -n 's/.*vrt_udp: \([0-9]*\) packets,.*/\1/p')
	ov=$(echo "$sum" | sed -n 's/.*overrange packets: \([0-9]*\) (false.*/\1/p')
	fa=$(echo "$sum" | sed -n 's/.*(false \([0-9]*\), missed.*/\1/p')
	mi=$(echo "$sum" | sed -n 's/.*, missed \([0-9]*\)).*/\1/p')
	if [ "${pk:-0}" -gt 100 ] && [ $((fa * 4)) -le $((pk + 3)) ] && [ $((fa * 4)) -ge $((pk - 3)) ] &&
	   [ $((mi * 4)) -le $((pk + 3)) ] && [ $((mi * 4)) -ge $((pk - 3)) ] && [ $((ov * 2)) -le $((pk + 3)) ] && [ $((ov * 2)) -ge $((pk - 3)) ]; then
		echo "ok   overflag: $pk packets, overrange $ov, false $fa, missed $mi"
	else
		echo "FAIL overflag: $pk packets, overrange $ov, false $fa, missed $mi"; fail=1
	fi
else
	echo "FAIL overflag: no summary"; tail -3 "$dir/overflag.log"; fail=1
fi
# the file system is full
if [ -w /dev/full ]; then
	run diskfull "-t 8 -r 2000000" "-t 2.5" 1
fi
python3 -I - "$dir" <<'PY' || fail=1
import sys
d = sys.argv[1]
# the 80 MS/s files: the fake's byte ramp (byte k of its stream is k modulo 256) as 4 bit samples, I high nibble and Q low
ramp = bytes(range(256))
ITAB = bytes(b & 0xF0 for b in range(256))
QTAB = bytes((b << 4) & 0xFF for b in range(256))


def ramp_from(first, n):
    r = ramp[first:] + ramp[:first]
    return (r * (n // 256 + 1))[:n]


def check80(name, raw, lossy, rate=80e6, secs=0.4):
    f = open(f"{d}/{name}.cs8", "rb").read()
    unit = 1 if raw else 2
    n = len(f) // unit
    if raw:
        first = f[0]
    else:
        first = (f[0] & 0xF0) | (f[1] >> 4)
    long_enough = 0.9 * rate * secs <= n <= 1.3 * rate * (secs + 0.1)
    if lossy:
        # a packet is 1440 samples; every 400th was lost: runs of zeros of that size, the rest is the ramp
        z = bytes(1440 * unit)
        runs, k = 0, 0
        while True:
            k = f.find(z, k)
            if k < 0:
                break
            runs += 1
            k += len(z)
        want = n // 1440 // 400
        ok = long_enough and 0.7 * want <= runs <= 1.3 * want
        print(f"{'ok  ' if ok else 'FAIL'} {name}: {n} samples, {runs} packets of zeros (want about {want})")
        return ok
    want = ramp_from(first, n)
    if raw:
        same = f == want
    else:
        same = f[0::2] == want.translate(ITAB) and f[1::2] == want.translate(QTAB)
    print(f"{'ok  ' if long_enough and same else 'FAIL'} {name}: {n} samples, length {'right' if long_enough else 'WRONG'}, "
          f"{'the 4 bit ramp' if same else 'NOT the ramp'} ({'bytes as they are' if raw else 'int8 pairs'})")
    return long_enough and same


good = check80("clean80", False, False)
good = check80("raw80", True, False) and good
good = check80("netloss80", False, True, secs=0.5) and good
good = check80("rawloss80", True, True, secs=0.5) and good
# to80: the first part is 8 bit items at 20 MS/s (a ramp of bytes) and the file goes on as pairs: the tail is the 4 bit ramp as pairs
f = open(d + "/to80.cs8", "rb").read()
tail = f[-2 * 2000000:]
first = (tail[0] & 0xF0) | (tail[1] >> 4)
want = ramp_from(first, len(tail) // 2)
same = tail[0::2] == want.translate(ITAB) and tail[1::2] == want.translate(QTAB)
print(f"{'ok  ' if same else 'FAIL'} to80: {len(f)} bytes, the last 2 M samples are the 4 bit ramp as int8 pairs")
good = same and good
if not good:
    sys.exit(1)
clean = open(d + "/clean.cs8", "rb").read()
n = len(clean)
bad = sum(1 for k in range(1, n) if (clean[k] - clean[k - 1]) & 255 != 1)
# 2.5 s at 2 MS/s of 2 bytes: the file is as long as the time
long_enough = 0.9 * 2e6 * 2.5 * 2 <= n <= 1.2 * 2e6 * 2.6 * 2
print(f"{'ok  ' if long_enough and bad == 0 else 'FAIL'} clean ramp: {n} bytes, {bad} breaks, length {'right' if long_enough else 'WRONG'}")
if not (long_enough and bad == 0):
    sys.exit(1)
# lost packets leave zeros of the packet's length, the file keeps the time: one packet is 1440 bytes
for name, every in (("netloss", 40), ("boardloss", 60)):
    b = open(f"{d}/{name}.cs8", "rb").read()
    zeros = b.count(0)
    runs = 0
    k = 0
    while True:
        k = b.find(bytes(1440), k)
        if k < 0:
            break
        runs += 1
        k += 1440
    # 2.5 s at 2 MS/s in 720 pair packets is about 6900 packets: every 40th is about 173, every 60th about 115
    want = 6944 // every
    ok = len(b) > 1000000 and 0.8 * want <= runs <= 1.2 * want
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {len(b)} bytes, {runs} packets of zeros (every {every}th lost, want about {want})")
    if not ok:
        sys.exit(1)
PY
exit $fail
