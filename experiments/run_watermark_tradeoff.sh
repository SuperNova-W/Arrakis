#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="${1:-}"
if [[ -z "$out" ]]; then echo "usage: $0 NEW_OUTPUT_DIR" >&2; exit 2; fi
[[ ! -e "$out" ]] || { echo "refusing to overwrite existing output directory: $out" >&2; exit 2; }
mkdir -p "$out"
build="${ARRAKIS_EXPERIMENT_BUILD:-$root/backend/build/v2-experiments}"
cmake --build "$build" --parallel 4 >"$out/build.log" 2>&1
input="$out/seeded-15m.jsonl"
"$build/arrakis-generate-synthetic" "$input" 100000 16 100 20261203 900000 50 >"$out/generator.json"
shasum -a 256 "$input" >"$out/input.sha256"
common=(--input "$input" --source synthetic --source-clock-domain synthetic:seed:20261203 --replay-factor 1 --mode sweep --lateness-max-s 30 --lateness-step-s 1 --canonical-lag-s 5 --terminal-eos true --dedup-ttl-ms 900000 --bloom-fpr-queries 10000)
"$build/arrakis-streaming-experiments" "${common[@]}" --watermark-policy fixed-lag --output "$out/fixed-lag.jsonl" >"$out/fixed-lag-dedup.jsonl"
"$build/arrakis-streaming-experiments" "${common[@]}" --watermark-policy feed-idleness --idle-timeout-ms 5 --output "$out/feed-idleness.jsonl" >"$out/feed-idleness-dedup.jsonl"
printf 'policy\tallowed_lateness_s\tunique_occurrence_completeness_pct\ttrace_p50_s\ttrace_p99_s\tlate_occurrences\tright_censored_windows\tidle_promotions\tidle_resume_late\n' >"$out/watermark-tradeoff.tsv"
jq -r 'select(.kind=="watermark_sweep") | [.watermark_policy,(.allowed_lateness_s|tostring),(.unique_occurrence_completeness_before_terminal_eos_pct|tostring),(.trace_finalization_delay_after_last_contributing_receive_before_terminal_eos_ns_p50/1000000000|tostring),(.trace_finalization_delay_after_last_contributing_receive_before_terminal_eos_ns_p99/1000000000|tostring),(.late_side_output|tostring),(.right_censored_windows_before_terminal_eos|tostring),(.feed_idle_watermark_promotions|tostring),(.late_resumes_after_idle_promotion|tostring)] | @tsv' "$out/fixed-lag.jsonl" "$out/feed-idleness.jsonl" >>"$out/watermark-tradeoff.tsv"
Rscript "$root/experiments/plot_watermark_tradeoff.R" "$out/watermark-tradeoff.tsv" "$out/watermark-tradeoff.svg"
{
  echo "execution_mode=offline_trace_simulation"
  echo "source_label=synthetic seeded 15-minute event-time workload; no capture/provider data"
  Rscript --version
  echo "generator base unique IDs=100000; plus 1000 distinct-ID same-content occurrences = 101000 actual unique capture occurrences; 2000 same-occurrence redelivery rows = 103000 total delivery rows"
  echo "virtual input receive deltas=1ms; replay factor is metadata only, not paced"
  echo "source_clock_domain=synthetic:seed:20261203 (generator receive timeline); policies=fixed-lag; feed-idleness promotion at 5ms canonical source-occurrence receive gap, monotonic per-symbol watermark"
  echo "terminal_eos=true: after recording pre-EOS censored windows, finite progress advances each symbol through the end of its latest observed one-minute window"
  echo "figure_y=unique occurrence completeness before terminal EOS; figure_x=p99 trace finalization delay before terminal EOS for that same finalized-window cohort; terminal EOS flush delays reported separately in policy JSON"
  echo "no production operating point selected; synthetic inputs do not establish real feed disorder or clock skew"
  uname -a
  cmake --version | head -1
  c++ --version | head -1
  openssl version
  shasum -a 256 "$root/experiments/streaming_experiments.cpp" "$root/experiments/generate_synthetic.cpp" "$root/experiments/plot_watermark_tradeoff.R" "$root/experiments/CMakeLists.txt" "$root/experiments/run_watermark_tradeoff.sh" "$build/arrakis-streaming-experiments" "$build/arrakis-generate-synthetic" "$out/fixed-lag.jsonl" "$out/feed-idleness.jsonl" "$out/watermark-tradeoff.tsv" "$out/watermark-tradeoff.svg"
} >"$out/manifest.txt"
rm "$input"
echo "artifact_dir=$out"
