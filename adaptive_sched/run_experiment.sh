#!/usr/bin/env bash
# Runs the full before/after experiment inside the VM.
#
#   sudo ./run_experiment.sh [hogs] [duration_s] [warmup_s]
#
# 1. idle      : interactive probe alone (reference)
# 2. baseline  : probe + CPU hogs, module NOT loaded  -> the problem
# 3. adaptive  : probe + CPU hogs, module loaded      -> the fix
#
# Set NO_MODULE=1 to test the scripts without loading the kernel module.
set -u
cd "$(dirname "$0")"

[ "$EUID" -eq 0 ] || { echo "Run as root: sudo $0"; exit 1; }

HOGS=${1:-$(( $(nproc) * 3 ))}
DUR=${2:-20}
WARM=${3:-6}
MOD=adaptive_sched
OUT=results
CSV=$OUT/results.csv

[ -x ./lat ] && [ -x ./hog ] || make tools || exit 1
if [ -z "${NO_MODULE:-}" ]; then
	[ -f $MOD.ko ] || make module || exit 1
fi

mkdir -p "$OUT"
: > "$CSV"
rm -f "$OUT"/ps_*.txt "$OUT"/proc_*.txt "$OUT"/dmesg_*.txt

if grep -q "^$MOD " /proc/modules; then rmmod $MOD; fi

echo "CPUs: $(nproc)   hogs: $HOGS   probe duration: ${DUR}s   warmup: ${WARM}s"

run_case() {
	local label=$1 hogs=$2 hp=""
	if [ "$hogs" -gt 0 ]; then
		./hog "$hogs" $(( WARM + DUR + 2 )) "$label" "$CSV" > "$OUT/hog_$label.txt" &
		hp=$!
		sleep "$WARM"
		ps -C hog -o pid=,ni=,pcpu=,comm= > "$OUT/ps_$label.txt" 2>/dev/null
		echo "  hog nice values after warmup: $(awk '{print $2}' "$OUT/ps_$label.txt" | sort -n | uniq -c | tr '\n' ' ')"
	fi
	./lat "$DUR" 10 3 "$label" "$CSV" | tee "$OUT/lat_$label.txt"
	if [ -r /proc/adaptive_sched ]; then
		cp /proc/adaptive_sched "$OUT/proc_$label.txt"
		dmesg | grep adaptive_sched | tail -n 40 > "$OUT/dmesg_$label.txt"
	fi
	if [ -n "$hp" ]; then
		wait "$hp"
		cat "$OUT/hog_$label.txt"
	fi
}

echo; echo "== 1/3 reference: no hogs =="
run_case idle 0

echo; echo "== 2/3 THE PROBLEM: $HOGS hogs, no module =="
run_case baseline "$HOGS"

echo; echo "== 3/3 THE FIX: $HOGS hogs, $MOD loaded =="
if [ -z "${NO_MODULE:-}" ]; then
	insmod $MOD.ko || { echo "insmod failed (see dmesg)"; exit 1; }
	sleep 1
else
	echo "  (NO_MODULE set: module not loaded, this run is only a script test)"
fi
run_case adaptive "$HOGS"
if [ -z "${NO_MODULE:-}" ]; then rmmod $MOD; fi

echo; echo "== RESULTS =="
python3 compare.py "$CSV"
