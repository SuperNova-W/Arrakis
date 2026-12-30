#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
build="${1:-$root/backend/build/v2-experiments}"
if [[ -n "${2:-}" ]]; then
  tmp="$2"; mkdir -p "$tmp"; keep=1
else
  tmp="$(mktemp -d)"; keep=0
fi
if [[ "$keep" -eq 0 ]]; then trap 'rm -rf "$tmp"' EXIT; fi
cmake -S "$root/experiments" -B "$build" >"$tmp/experiments-configure.log" 2>&1
cmake --build "$build" --target arrakis-streaming-experiments arrakis-generate-synthetic arrakis-streaming-domain-test arrakis-bar-snapshot-trials \
  --parallel 4 >"$tmp/experiments-build.log" 2>&1
"$build/arrakis-streaming-domain-test" >"$tmp/domain-test.log"
grep -q 'domain_property_seed=0x5eed1234 bloom_insertions=50000 seeded_unseen_queries=50000' "$tmp/domain-test.log"
"$build/arrakis-bar-snapshot-trials" >"$tmp/snapshot-trials.log"
java_home="${JAVA_HOME:-${BEAM_JAVA_HOME:-}}"
if [[ -z "$java_home" ]]; then
  if [[ -x /opt/homebrew/opt/openjdk@21/bin/java ]]; then java_home=/opt/homebrew/opt/openjdk@21
  else java_home="$(java -XshowSettings:properties -version 2>&1 | sed -n 's/^[[:space:]]*java.home = //p')"; fi
fi
java_home_real="$("$java_home/bin/java" -XshowSettings:properties -version 2>&1 | sed -n 's/^[[:space:]]*java.home = //p')"
run_beam() {
  printf 'JAVA_HOME=%q PATH=%q mvn -f %q -q compile exec:java -Dexec.args=%q\n' "$java_home" "$java_home/bin:$PATH" "$root/beam_oracle/pom.xml" "$*" >>"$tmp/commands.txt"
  JAVA_HOME="$java_home" PATH="$java_home/bin:$PATH" mvn -f "$root/beam_oracle/pom.xml" -q compile exec:java -Dexec.args="$*" 
}
input="$root/beam_oracle/fixtures/differential.jsonl"
expected="$root/beam_oracle/fixtures/differential.expected.jsonl"
printf '%q ' "$build/arrakis-streaming-experiments" --input "$input" --output "$tmp/sweep.jsonl" --source synthetic --replay-factor 1 --mode sweep >"$tmp/commands.txt"; printf '\n' >>"$tmp/commands.txt"
"$build/arrakis-streaming-experiments" --input "$input" --output "$tmp/sweep.jsonl" --source synthetic --replay-factor 1 --mode sweep >"$tmp/sweep-dedup.jsonl"
jq -S 'with_entries(if (.value|type)=="number" then .value=((.value*1000000000|round)/1000000000) else . end)' "$expected" >"$tmp/hand-expected.canonical.jsonl"
jq -S 'with_entries(if (.value|type)=="number" then .value=((.value*1000000000|round)/1000000000) else . end)' "$tmp/sweep.jsonl.bars-5s.jsonl" >"$tmp/cpp-bars.canonical.jsonl"
diff -u "$tmp/hand-expected.canonical.jsonl" "$tmp/cpp-bars.canonical.jsonl"
late="$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==5) | .late_side_output' "$tmp/sweep.jsonl")"
[[ "$late" -eq 2 ]]
run_beam --input "$input" --expected "$tmp/sweep.jsonl.bars-5s.jsonl" --symbol XLK --watermark-lag-ms 5000 --watermark-mode heuristic >"$tmp/beam-heuristic.log" 2>&1
grep -q 'canonical comparison: MATCH' "$tmp/beam-heuristic.log"

tie_input="$root/beam_oracle/fixtures/ties.jsonl"
tie_expected="$root/beam_oracle/fixtures/ties.expected.jsonl"
printf '%q ' "$build/arrakis-streaming-experiments" --input "$tie_input" --output "$tmp/oracle.jsonl" --source synthetic --replay-factor 1 --mode oracle >>"$tmp/commands.txt"; printf '\n' >>"$tmp/commands.txt"
"$build/arrakis-streaming-experiments" --input "$tie_input" --output "$tmp/oracle.jsonl" --source synthetic --replay-factor 1 --mode oracle >"$tmp/oracle-dedup.jsonl"
jq -S 'with_entries(if (.value|type)=="number" then .value=((.value*1000000000|round)/1000000000) else . end)' "$tie_expected" >"$tmp/tie-hand.canonical.jsonl"
jq -S 'with_entries(if (.value|type)=="number" then .value=((.value*1000000000|round)/1000000000) else . end)' "$tmp/oracle.jsonl.bars.jsonl" >"$tmp/tie-cpp.canonical.jsonl"
diff -u "$tmp/tie-hand.canonical.jsonl" "$tmp/tie-cpp.canonical.jsonl"
run_beam --input "$tie_input" --expected "$tmp/oracle.jsonl.bars.jsonl" --symbol XLK --watermark-mode explicit >"$tmp/beam-explicit.log" 2>&1
grep -q 'canonical comparison: MATCH' "$tmp/beam-explicit.log"

# Unequal-scale noninteger arithmetic can diverge if volume follows OHLC's
# event-time sort instead of the C++ aggregator's original receive order.
volume_input="$root/beam_oracle/fixtures/volume_rounding.jsonl"
volume_expected="$root/beam_oracle/fixtures/volume_rounding.expected.jsonl"
"$build/arrakis-streaming-experiments" --input "$volume_input" --output "$tmp/volume.jsonl" \
  --source synthetic --replay-factor 1 --mode oracle >"$tmp/volume-dedup.jsonl"
jq -S 'with_entries(if (.value|type)=="number" then .value=((.value*1000000000|round)/1000000000) else . end)' "$volume_expected" >"$tmp/volume-hand.canonical.jsonl"
jq -S 'with_entries(if (.value|type)=="number" then .value=((.value*1000000000|round)/1000000000) else . end)' "$tmp/volume.jsonl.bars.jsonl" >"$tmp/volume-cpp.canonical.jsonl"
diff -u "$tmp/volume-hand.canonical.jsonl" "$tmp/volume-cpp.canonical.jsonl"
run_beam --input "$volume_input" --expected "$tmp/volume.jsonl.bars.jsonl" --symbol XLK \
  --watermark-mode explicit >"$tmp/beam-volume.log" 2>&1
grep -q 'canonical comparison: MATCH' "$tmp/beam-volume.log"

# Hierarchical 5m parity: Beam first finalizes the minute bars under the same
# finite source watermark, then folds those finalized bars into 5m. A direct
# raw-trade 5m GroupByKey would incorrectly admit events rejected by finalized
# 1m windows.
hierarchical_input="$root/beam_oracle/fixtures/hierarchical_5m.jsonl"
"$build/arrakis-streaming-experiments" --input "$hierarchical_input" --output "$tmp/hierarchical.jsonl" \
  --source synthetic --replay-factor 1 --mode sweep --canonical-lag-s 5 \
  --lateness-max-s 5 --lateness-step-s 5 --terminal-eos false >"$tmp/hierarchical-dedup.jsonl"
[[ "$(wc -l < "$tmp/hierarchical.jsonl.bars-5s.jsonl" | tr -d ' ')" -eq 5 ]]
[[ "$(wc -l < "$tmp/hierarchical.jsonl.bars-5m.jsonl" | tr -d ' ')" -eq 1 ]]
run_beam --input "$hierarchical_input" --expected "$tmp/hierarchical.jsonl.bars-5s.jsonl" \
  --symbol XLK --watermark-mode heuristic --watermark-lag-ms 5000 \
  >"$tmp/beam-hierarchical-1m.log" 2>&1
grep -q 'canonical comparison: MATCH' "$tmp/beam-hierarchical-1m.log"
run_beam --input "$hierarchical_input" --expected "$tmp/hierarchical.jsonl.bars-5m.jsonl" \
  --symbol XLK --watermark-mode heuristic --watermark-lag-ms 5000 --interval-seconds 300 \
  >"$tmp/beam-hierarchical-5m.log" 2>&1
grep -q 'canonical comparison: MATCH' "$tmp/beam-hierarchical-5m.log"

printf '%q ' "$build/arrakis-streaming-experiments" --input "$root/experiments/fixtures/dedup_ttl_boundary.jsonl" --output "$tmp/ttl.jsonl" --source synthetic --replay-factor 1 --mode oracle --bloom-bits-per-event 1 --bloom-fpr-queries 100000 >>"$tmp/commands.txt"; printf '\n' >>"$tmp/commands.txt"
"$build/arrakis-streaming-experiments" --input "$root/experiments/fixtures/dedup_ttl_boundary.jsonl" --output "$tmp/ttl.jsonl" --source synthetic --replay-factor 1 --mode oracle --bloom-bits-per-event 1 --bloom-fpr-queries 100000 >"$tmp/ttl-dedup.jsonl"
[[ "$(jq -r .confirmed_active_occurrence_redeliveries "$tmp/ttl-dedup.jsonl")" -eq 1 ]]
[[ "$(jq -r .expired_exact_occurrence_ids "$tmp/ttl-dedup.jsonl")" -eq 1 ]]
[[ "$(jq -r .expired_occurrence_replays "$tmp/ttl-dedup.jsonl")" -eq 1 ]]
[[ "$(jq -r .unseen_occurrence_bloom_positives_cumulative "$tmp/ttl-dedup.jsonl")" -eq 0 ]]
[[ "$(jq -r .unseen_occurrence_bloom_positives_epoch "$tmp/ttl-dedup.jsonl")" -eq 0 ]]
[[ "$(jq -r .active_ttl_bloom_false_negatives_epoch "$tmp/ttl-dedup.jsonl")" -eq 0 ]]
[[ "$(jq -r .cumulative_bloom_seeded_unseen_query_fp "$tmp/ttl-dedup.jsonl")" -gt 0 ]]
[[ "$(jq -r .epoch_bloom_seeded_unseen_query_fp "$tmp/ttl-dedup.jsonl")" -gt 0 ]]

# Feed-idleness is a separate candidate from fixed event-time lag. A gap in A's
# own recorded receive clock advances only A; A's regressing resume is late.
"$build/arrakis-streaming-experiments" --input "$root/experiments/fixtures/feed_idle_resume_regression.jsonl" \
  --source synthetic --replay-factor 1 --output "$tmp/feed-idle.jsonl" --mode sweep \
  --watermark-policy feed-idleness --source-clock-domain synthetic:feed-idle-resume --idle-timeout-ms 5 --lateness-max-s 0.5 \
  --lateness-step-s 0.5 --terminal-eos false >"$tmp/feed-idle-dedup.jsonl"
[[ "$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==0.5) | .late_side_output' "$tmp/feed-idle.jsonl")" -eq 1 ]]
[[ "$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==0.5) | .feed_idle_watermark_promotions' "$tmp/feed-idle.jsonl")" -eq 2 ]]
[[ "$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==0.5) | .late_resumes_after_idle_promotion' "$tmp/feed-idle.jsonl")" -eq 1 ]]
"$build/arrakis-streaming-experiments" --input "$root/experiments/fixtures/feed_idle_duplicate_clock.jsonl" \
  --source synthetic --replay-factor 1 --output "$tmp/feed-idle-duplicate.jsonl" --mode sweep \
  --watermark-policy feed-idleness --source-clock-domain synthetic:feed-idle-duplicate --idle-timeout-ms 5 --lateness-max-s 0.5 \
  --lateness-step-s 0.5 --terminal-eos false >"$tmp/feed-idle-duplicate-dedup.jsonl"
[[ "$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==0.5) | .feed_idle_watermark_promotions' "$tmp/feed-idle-duplicate.jsonl")" -eq 1 ]]
[[ "$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==0.5) | .duplicate_occurrences' "$tmp/feed-idle-duplicate.jsonl")" -eq 1 ]]
[[ "$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==0.5) | .unique_capture_occurrence_count' "$tmp/feed-idle-duplicate.jsonl")" -eq 2 ]]
[[ "$(jq -r 'select(.kind=="watermark_sweep" and .allowed_lateness_s==0.5) | .delivery_record_count' "$tmp/feed-idle-duplicate.jsonl")" -eq 3 ]]
if "$build/arrakis-streaming-experiments" --input "$root/beam_oracle/fixtures/conflicting_occurrence.jsonl" --output "$tmp/conflict.jsonl" --source synthetic --replay-factor 1 --mode oracle >"$tmp/conflict.log" 2>&1; then
  echo "conflicting occurrence unexpectedly accepted by C++" >&2; exit 1
fi
if run_beam --input "$root/beam_oracle/fixtures/conflicting_occurrence.jsonl" --expected "$expected" --symbol XLK --watermark-mode heuristic >"$tmp/beam-conflict.log" 2>&1; then
  echo "conflicting occurrence unexpectedly accepted by Beam adapter" >&2; exit 1
fi

printf 'cmake -S %q -B %q -DBUILD_TESTING=OFF\n' "$root/bench" "$root/backend/build/v2-bench-capture" >>"$tmp/commands.txt"
cmake -S "$root/bench" -B "$root/backend/build/v2-bench-capture" -DBUILD_TESTING=OFF >"$tmp/capture-build.log" 2>&1
cmake --build "$root/backend/build/v2-bench-capture" --target arrakis-capture-replay --parallel 4 >>"$tmp/capture-build.log" 2>&1
"$root/backend/build/v2-bench-capture/arrakis-capture-replay" pack "$root/experiments/fixtures/finnhub_capture.jsonl" "$tmp/finnhub-smoke.arrcap" synthetic parser-smoke >"$tmp/capture-pack.json"
printf '%q ' "$build/arrakis-streaming-experiments" --capture "$tmp/finnhub-smoke.arrcap" --output "$tmp/capture-analysis.jsonl" --replay-factor 1 --mode sweep >>"$tmp/commands.txt"; printf '\n' >>"$tmp/commands.txt"
"$build/arrakis-streaming-experiments" --capture "$tmp/finnhub-smoke.arrcap" --output "$tmp/capture-analysis.jsonl" --replay-factor 1 --mode sweep >"$tmp/capture-dedup.jsonl"
[[ "$(jq -s '.[0].trade_count' "$tmp/capture-analysis.jsonl.bars-5s.jsonl")" -eq 2 ]]

printf '%q ' "$build/arrakis-generate-synthetic" "$tmp/stress-input.jsonl" 100000 16 100 20261203 900000 50 >>"$tmp/commands.txt"; printf '\n' >>"$tmp/commands.txt"
"$build/arrakis-generate-synthetic" "$tmp/stress-input.jsonl" 100000 16 100 20261203 900000 50 >"$tmp/stress-generator.json"
printf '%q ' "$build/arrakis-streaming-experiments" --input "$tmp/stress-input.jsonl" --source synthetic --replay-factor 1 --output "$tmp/stress.jsonl" --mode oracle --dedup-ttl-ms 900000 --bloom-bits-per-event 12 --bloom-fpr-queries 100000 >>"$tmp/commands.txt"; printf '\n' >>"$tmp/commands.txt"
"$build/arrakis-streaming-experiments" --input "$tmp/stress-input.jsonl" --source synthetic --replay-factor 1 --output "$tmp/stress.jsonl" --mode oracle --dedup-ttl-ms 900000 --bloom-bits-per-event 12 --bloom-fpr-queries 100000 >"$tmp/stress-dedup.jsonl"
[[ "$(jq -r .delivery_records "$tmp/stress-generator.json")" -eq 103000 ]]
[[ "$(jq -r .distinct_content_candidate_repeats "$tmp/stress-generator.json")" -eq 1000 ]]
[[ "$(jq -r .same_occurrence_redeliveries "$tmp/stress-generator.json")" -eq 2000 ]]
[[ "$(jq -r .candidate_content_repeat_occurrences_distinct_IDs "$tmp/stress-dedup.jsonl")" -eq 1000 ]]
[[ "$(jq -r .confirmed_active_occurrence_redeliveries "$tmp/stress-dedup.jsonl")" -eq 2000 ]]
[[ "$(jq -r .active_ttl_bloom_false_negatives_epoch "$tmp/stress-dedup.jsonl")" -eq 0 ]]
shasum -a 256 "$tmp/stress-input.jsonl" >"$tmp/stress-input-SHA256SUMS"
rm "$tmp/stress-input.jsonl"

{
  echo "capture_source=synthetic"
  echo "execution_mode=offline_trace_simulation"
  echo "declared_replay_factor=1 (metadata only; no pacing)"
  uname -a
  echo "java=$("$java_home/bin/java" -version 2>&1 | head -1)"
  echo "java_home=$java_home_real"
  "$java_home/bin/javac" -version 2>&1
  JAVA_HOME="$java_home" PATH="$java_home/bin:$PATH" mvn -version | head -3
  cmake --version | head -1
  c++ --version | head -1
  pkg-config --modversion openssl 2>/dev/null || true
  pkg-config --modversion jsoncpp 2>/dev/null || true
  shasum -a 256 "$root/beam_oracle/pom.xml" "$input" "$expected" "$tie_input" "$tie_expected" "$build/arrakis-streaming-experiments" \
    "$java_home_real/lib/server/libjvm.dylib" "$HOME/.m2/repository/org/apache/beam/beam-sdks-java-core/2.78.0/beam-sdks-java-core-2.78.0.jar" \
    "$HOME/.m2/repository/org/apache/beam/beam-runners-direct-java/2.78.0/beam-runners-direct-java-2.78.0.jar"
  shasum -a 256 "$root/experiments/fixtures/dedup_ttl_boundary.jsonl" "$root/experiments/fixtures/feed_idle_resume_regression.jsonl" "$root/experiments/fixtures/feed_idle_duplicate_clock.jsonl"
  shasum -a 256 "$volume_input" "$volume_expected"
  shasum -a 256 "$hierarchical_input"
  shasum -a 256 "$root/experiments/fixtures/finnhub_capture.jsonl"
  shasum -a 256 "$root/experiments/streaming_experiments.cpp" "$root/experiments/streaming_domain_test.cpp" "$root/experiments/bar_aggregator_snapshot_trials.cpp" "$root/beam_oracle/src/main/java/org/arrakis/oracle/BeamOracle.java" "$root/beam_oracle/run_differential.sh"
  shasum -a 256 "$root/experiments/generate_synthetic.cpp" "$build/arrakis-generate-synthetic" "$tmp/stress-input-SHA256SUMS"
  shasum -a 256 "$tmp/domain-test.log" "$tmp/snapshot-trials.log" "$tmp/sweep.jsonl" "$tmp/sweep.jsonl.bars-5s.jsonl" "$tmp/oracle.jsonl" "$tmp/oracle.jsonl.bars.jsonl" "$tmp/volume.jsonl.bars.jsonl" "$tmp/beam-volume.log" "$tmp/ttl-dedup.jsonl" "$tmp/feed-idle.jsonl" "$tmp/feed-idle-dedup.jsonl" "$tmp/feed-idle-duplicate.jsonl" "$tmp/feed-idle-duplicate-dedup.jsonl" "$tmp/capture-pack.json" "$tmp/stress-dedup.jsonl"
  shasum -a 256 "$tmp/hierarchical.jsonl" "$tmp/hierarchical.jsonl.bars-5s.jsonl" "$tmp/hierarchical.jsonl.bars-5m.jsonl" "$tmp/beam-hierarchical-1m.log" "$tmp/beam-hierarchical-5m.log"
  git -C "$root" rev-parse --show-toplevel
} >"$tmp/manifest.txt"
cat "$tmp/beam-heuristic.log" "$tmp/beam-explicit.log" "$tmp/beam-volume.log" "$tmp/beam-hierarchical-1m.log" "$tmp/beam-hierarchical-5m.log"
cat "$tmp/sweep-dedup.jsonl" "$tmp/oracle-dedup.jsonl" "$tmp/ttl-dedup.jsonl" "$tmp/capture-pack.json" "$tmp/capture-dedup.jsonl" "$tmp/stress-generator.json" "$tmp/stress-dedup.jsonl"
echo "artifact_dir=$tmp"
