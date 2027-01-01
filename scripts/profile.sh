#!/usr/bin/env bash
# Usage: scripts/profile.sh [cpu_list]   e.g. scripts/profile.sh 2,4
# Set FLAMEGRAPH_DIR to a clone of brendangregg/FlameGraph for SVG output.
set -euo pipefail
cd "$(dirname "$0")/.."
CPUS=${1:-2,4}
OUT=profile_out
command -v perf >/dev/null || { echo "perf not installed"; exit 1; }
cmake -S . -B build >/dev/null
cmake --build build -j --target bench replay >/dev/null
mkdir -p "$OUT"
EVENTS=task-clock,cycles,instructions,branches,branch-misses,L1-dcache-loads,L1-dcache-load-misses,LLC-loads,LLC-load-misses,minor-faults,major-faults

# 1. Hawkes microburst run. Counts include setup and busy-wait spinning,
#    so IPC and miss RATES here do not describe the book alone.
taskset -c "$CPUS" perf stat -e "$EVENTS" -o "$OUT/bench_stat.txt" -- ./build/bench > "$OUT/bench.txt"
# 100 ms intervals, to line up counter changes with bursts.
taskset -c "$CPUS" perf stat -I 100 -x, -e "$EVENTS" -o "$OUT/bench_intervals.csv" -- ./build/bench >/dev/null

# 2. Deterministic replay: same input each time, for before/after comparisons.
./build/replay gen "$OUT/capture.bin" 5000000
taskset -c "$CPUS" perf stat -r 5 -e "$EVENTS" -o "$OUT/replay_stat.txt" -- ./build/replay run "$OUT/capture.bin" >/dev/null

# 3. Where the time goes.
taskset -c "$CPUS" perf record -F 9999 -g -o "$OUT/perf.data" -- ./build/replay run "$OUT/capture.bin" >/dev/null
perf report -i "$OUT/perf.data" --stdio > "$OUT/perf_report.txt"
if [[ -n "${FLAMEGRAPH_DIR:-}" ]]; then
  perf script -i "$OUT/perf.data" | "$FLAMEGRAPH_DIR/stackcollapse-perf.pl" | "$FLAMEGRAPH_DIR/flamegraph.pl" > "$OUT/flame.svg"
fi
echo "Results in $OUT/. Check for <not supported> counters (common in VMs)."
