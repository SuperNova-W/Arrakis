#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
dry_run=0
if [[ "${1:-}" == --dry-run ]]; then dry_run=1; shift; fi
out=${1:-"$root/bench/results/2026-12-05-trace-overhead"}
rates=(360 720 1440 1800)
pinned_image=arrakis-latency:20261205-durability-pinned
resume=${ARRAKIS_TRACE_OVERHEAD_RESUME:-0}
if (( dry_run )); then
  printf 'artifact_root=%s\nsource=synthetic fixture; no provider calls\n' "$out"
  for mode in legacy hybrid; do
    for trace in 0 1; do
      printf 'baseline mode=%s trace=%s offered=180 reps=3 perf_frequency=999Hz\n' "$mode" "$trace"
      for rate in "${rates[@]}"; do printf 'step mode=%s trace=%s offered=%s reps=1 perf_frequency=off\n' "$mode" "$trace" "$rate"; done
    done
  done
  exit 0
fi
if (( resume )); then
  [[ -d "$out" && -r "$out/run-index.tsv" ]] || { echo "resume requires an existing run-index.tsv: $out" >&2; exit 2; }
else
  [[ ! -e "$out" ]] || { echo "refusing to overwrite artifact path: $out" >&2; exit 2; }
fi
run_case() {
  local mode="$1" trace="$2" rate="$3" rep="$4" category="$5"
  if awk -F '\t' -v category="$category" -v mode="$mode" -v trace="$trace" -v rate="$rate" -v rep="$rep" 'NR>1 && $1==category && $2==mode && $3==trace && $4==rate && $5==rep {found=1} END {exit !found}' "$out/run-index.tsv"; then
    return 0
  fi
  local frames=$(((rate / 18) * 60))
  local frame_rate=$((rate / 18))
  local artifact="$out/$category/$mode/trace-$trace/rate-$rate/rep-$rep"
  local perf_profile=0
  if [[ "$category" == baseline ]]; then perf_profile=1; fi
  [[ ! -e "$artifact" ]] || { echo "refusing to overwrite incomplete artifact: $artifact" >&2; return 2; }
  mkdir -p "$(dirname "$artifact")"
  ARRAKIS_BAR_AGGREGATION_MODE="$mode" \
  ARRAKIS_LATENCY_IMAGE="$pinned_image" \
  ARRAKIS_LATENCY_SUMMARY_ONLY=1 \
  ARRAKIS_HYBRID_CHECKPOINT_MODE=per_record \
  ARRAKIS_PG_SYNCHRONOUS_COMMIT=on \
  ARRAKIS_LATENCY_STAGE_TRACE="$trace" \
  ARRAKIS_LATENCY_FRAMES="$frames" ARRAKIS_LATENCY_RATE="$frame_rate" \
  ARRAKIS_LATENCY_DRAIN_SECONDS=20 ARRAKIS_LATENCY_COLD_START_SECONDS=10 \
  ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS=0 ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS=0 \
  ARRAKIS_LATENCY_PERF_PROFILE="$perf_profile" ARRAKIS_LATENCY_PERF_FREQUENCY=999 \
  ARRAKIS_LATENCY_METRICS_SAMPLE_SECONDS=5 \
    "$root/bench/run_latency_isolated.sh" "$mode" "$artifact" > "$artifact.driver.log" 2>&1
  printf '%s\t%s\t%s\t%s\t%s\n' "$category" "$mode" "$trace" "$rate" "$rep" >> "$out/run-index.tsv"
}
mkdir -p "$out"
out=$(cd "$out" && pwd)
if (( ! resume )); then
  printf 'category\tmode\ttrace_enabled\toffered_trades_per_second\trepetition\n' > "$out/run-index.tsv"
  printf 'artifact_root=%s\nsource=synthetic fixture; no provider calls\nshared_host=recorded per run in environment.json\npinned_image=%s\npinned_image_id=sha256:57f77e28c0df2d663cdcd86e51bb2b8364de15fc397c18741188b64e0eb9e3b0\npinned_source_tree_sha256=e404727508bbf3cddde5e50398a8d7419b3d063005520f6781fc5bba15394968\n' "$out" "$pinned_image" > "$out/manifest.txt"
fi
for mode in legacy hybrid; do
  for trace in 0 1; do
    for rep in 1 2 3; do run_case "$mode" "$trace" 180 "$rep" baseline; done
    for rate in "${rates[@]}"; do run_case "$mode" "$trace" "$rate" 1 step; done
  done
done
printf 'trace overhead matrix complete; index=%s\n' "$out/run-index.tsv"
