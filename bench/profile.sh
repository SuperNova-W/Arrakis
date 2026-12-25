#!/usr/bin/env bash
# Profile only on a dedicated Linux worker with perf access. No CPU cost claims
# can be made from macOS wall-clock stage timing alone.
set -euo pipefail
out=${1:?output directory required}
shift
[[ ${1:-} == -- ]] && shift
[[ $# -gt 0 ]] || { echo 'usage: bench/profile.sh OUT -- BINARY [ARGS...]' >&2; exit 1; }
[[ $(uname -s) == Linux ]] || { echo 'Linux perf worker required; no profile collected.' >&2; exit 77; }
command -v perf >/dev/null || exit 77
mkdir -p "$out"
printf '%q ' "$@" > "$out/command.txt"
printf '\n' >> "$out/command.txt"
perf record --call-graph dwarf -F 199 -o "$out/perf.data" -- "$@" > "$out/stdout.txt" 2> "$out/stderr.txt"
perf report --stdio -i "$out/perf.data" > "$out/perf-report.txt"
perf script -i "$out/perf.data" > "$out/perf-script.txt"
# FlameGraph scripts must be supplied from a recorded, pinned checkout.
if [[ -n ${FLAMEGRAPH_DIR:-} ]]; then
    git -C "$FLAMEGRAPH_DIR" rev-parse HEAD > "$out/flamegraph-revision.txt"
    "$FLAMEGRAPH_DIR/stackcollapse-perf.pl" "$out/perf-script.txt" > "$out/stacks.folded"
    "$FLAMEGRAPH_DIR/flamegraph.pl" "$out/stacks.folded" > "$out/flamegraph.svg"
fi
