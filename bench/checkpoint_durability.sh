#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
dry_run=0
if [[ "${1:-}" == --dry-run ]]; then dry_run=1; shift; fi
if [[ "${1:-}" == --help || "${1:-}" == -h ]]; then
  cat <<'HELP'
Usage: bench/checkpoint_durability.sh [--dry-run] [artifact-directory]

Runs the synthetic hybrid checkpoint durability matrix: per-record and batch
sizes 8, 32, 128 crossed with PostgreSQL synchronous_commit on/local. Each
configuration runs the open-loop offered-rate steps from 180 through 1800
trades/s using latency_anatomy.sh, records per-checkpoint-commit p50/p99/p99.9
from monotonic trace spans, and runs one SIGKILL/recovery comparison for each
batch-size/durability pair. Requires the pinned latency image and native
backend/build/v2-verify binaries. --dry-run prints the exact matrix and makes
no service calls or artifacts.

Overrides: ARRAKIS_CHECKPOINT_DURABILITY_RATES (space-separated trades/s),
ARRAKIS_CHECKPOINT_DURABILITY_DURATION_SECONDS (default 60),
ARRAKIS_CHECKPOINT_DURABILITY_DRAIN_SECONDS (default 20),
ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS (default 25).
HELP
  exit 0
fi
out=${1:-"$root/bench/results/checkpoint-durability-$(date -u +%Y%m%dT%H%M%SZ)"}
rates_text=${ARRAKIS_CHECKPOINT_DURABILITY_RATES:-"180 360 720 1440 1800"}
duration=${ARRAKIS_CHECKPOINT_DURABILITY_DURATION_SECONDS:-60}
drain=${ARRAKIS_CHECKPOINT_DURABILITY_DRAIN_SECONDS:-20}
batch_delay=${ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS:-25}
min_offer=0
fixture="$root/backend/tests/fixtures/finnhub_market_e2e.jsonl"
build=${ARRAKIS_BACKEND_BUILD:-"$root/backend/build/v2-verify"}
image=${ARRAKIS_LATENCY_IMAGE:-arrakis-latency:20261205-hybrid-review}
image_prebuilt=${ARRAKIS_LATENCY_IMAGE_PREBUILT:-0}
backlog_threshold_ms=${ARRAKIS_CHECKPOINT_DURABILITY_BACKLOG_THRESHOLD_MS:-1000}
config_filter=${ARRAKIS_CHECKPOINT_DURABILITY_CONFIGS:-all}
read -r -a rates <<< "$rates_text"
[[ ${#rates[@]} -gt 0 ]] || { echo "at least one offered-rate step is required" >&2; exit 2; }
[[ "$duration" =~ ^[1-9][0-9]*$ && "$drain" =~ ^[0-9]+$ && "$batch_delay" =~ ^[1-9][0-9]*$ ]] || {
  echo "duration and checkpoint delay must be positive integers; drain may be zero" >&2; exit 2;
}
trades_per_frame=$(jq -r '(.data // []) | length' "$fixture" | awk 'NR==1 {print; exit}')
trade_count_variants=$(jq -s 'map((.data // []) | length) | unique | length' "$fixture")
[[ "$trade_count_variants" == 1 && "$trades_per_frame" =~ ^[1-9][0-9]*$ ]] || {
  echo "checkpoint durability fixture must have a uniform positive trade count per frame" >&2; exit 2;
}
for rate in "${rates[@]}"; do
  [[ "$rate" =~ ^[1-9][0-9]*$ ]] || { echo "invalid rate step: $rate" >&2; exit 2; }
  (( rate % trades_per_frame == 0 )) || {
    echo "rate step $rate must be divisible by fixture trades/frame ($trades_per_frame)" >&2
    exit 2
  }
done

matrix() {
  local sync mode batch name
  for sync in on local; do
    for batch in per_record 8 32 128; do
      mode=batch
      max_records=$batch
      if [[ "$batch" == per_record ]]; then mode=per_record; max_records=; fi
      name="${mode}${max_records:+-$max_records}-sync-$sync"
      if [[ "$config_filter" == all ]] || [[ " $config_filter " == *" $name "* ]]; then
        printf '%s\t%s\t%s\n' "$sync" "$mode" "$max_records"
      fi
    done
  done
}

printf 'artifact_root=%s\n' "$out"
printf 'source=synthetic Finnhub-format fixture; no provider calls\n'
printf 'measurements=per-commit trace p50/p99/p99.9 + open-loop 10s-bin saturation steps\n'
printf 'rates_trades_per_second=%s\nduration_seconds=%s\ndrain_seconds=%s\nbatch_delay_ms=%s\n' \
  "${rates[*]}" "$duration" "$drain" "$batch_delay"
printf 'config_filter=%s\n' "$config_filter"
printf 'persistent_backlog_rule=two_consecutive_steady_10s_buckets_with_enqueue_to_consume_p50_ms_at_least_%s\n' "$backlog_threshold_ms"

while IFS=$'\t' read -r sync mode max_records; do
  name="${mode}${max_records:+-$max_records}-sync-$sync"
  for offered_trades_per_second in "${rates[@]}"; do
    frames_per_second=$(((offered_trades_per_second + trades_per_frame - 1) / trades_per_frame))
    frames=$((frames_per_second * duration))
    artifact="$out/$name/rate-$offered_trades_per_second"
    cmd=(env
      "ARRAKIS_BAR_AGGREGATION_MODE=hybrid"
      "ARRAKIS_HYBRID_CHECKPOINT_MODE=$mode"
      "ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS=$max_records"
      "ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS=$batch_delay"
      "ARRAKIS_PG_SYNCHRONOUS_COMMIT=$sync"
      "ARRAKIS_LATENCY_FRAMES=$frames"
      "ARRAKIS_LATENCY_RATE=$frames_per_second"
      "ARRAKIS_LATENCY_DRAIN_SECONDS=$drain"
      "ARRAKIS_LATENCY_COLD_START_SECONDS=10"
      "ARRAKIS_LATENCY_SUMMARY_ONLY=1"
      "ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS=$min_offer"
      "ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS=$min_offer"
      "$root/bench/run_latency_isolated.sh" hybrid "$artifact")
    printf '\ncase=%s offered_trades_per_second=%s effective_frame_rate=%s/s frames=%s\n' \
      "$name" "$offered_trades_per_second" "$frames_per_second" "$frames"
    printf '  '; printf '%q ' "${cmd[@]}"; printf '\n'
  done
done < <(matrix)

printf '\nFault recovery checks (one SIGKILL for every configuration, after Kafka commit and before outbox mark):\n'
while IFS=$'\t' read -r sync mode max_records; do
  name="${mode}${max_records:+-$max_records}-sync-$sync"
  cmd=(env
    "ARRAKIS_BACKEND_BUILD=$build"
    "ARRAKIS_HYBRID_CHECKPOINT_MODE=$mode"
    "ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS=$max_records"
    "ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS=$batch_delay"
    "ARRAKIS_PG_SYNCHRONOUS_COMMIT=$sync"
    "ARRAKIS_FAULT_POINT=after_kafka_transaction_commit_before_pg_mark"
    "$root/bench/experiment_hybrid_fault_trials.sh" "$out/fault-$name" 1)
  printf '  %s: ' "$name"; printf '%q ' "${cmd[@]}"; printf '\n'
done < <(matrix)

if (( dry_run )); then
  printf '\ndry_run=true; no services started and no artifacts written\n'
  exit 0
fi

[[ ! -e "$out" ]] || { echo "refusing to overwrite artifact path: $out" >&2; exit 2; }
command -v docker >/dev/null
command -v jq >/dev/null
[[ -x "$build/bar-aggregator" && -x "$build/market-stream-fixture" ]] || {
  echo "build bar-aggregator and market-stream-fixture in $build first" >&2; exit 2;
}
mkdir -p "$out"
out=$(cd "$out" && pwd)
if [[ "$image_prebuilt" == 1 ]]; then
  docker image inspect "$image" > "$out/latency-image-inspect.json"
else
  docker build -f "$root/bench/latency.Dockerfile" -t "$image" "$root" \
    > "$out/latency-image-build.log" 2>&1
fi
summary="$out/checkpoint-durability.tsv"
printf 'sync_commit\tmode\tbatch_records\toffered_trades_per_second\tcheckpoint_commits\tp50_ms\tp99_ms\tp99_9_ms\toffered\tacknowledged\tconsumed\tconsumed_over_ack_ratio\tsteady_p99_first_ms\tsteady_p99_last_ms\tpersistent_backlog\tsustainable\n' > "$summary"
for _iteration in 1; do
  while IFS=$'\t' read -r sync mode max_records; do
    name="${mode}${max_records:+-$max_records}-sync-$sync"
    for offered_trades_per_second in "${rates[@]}"; do
      frames_per_second=$(((offered_trades_per_second + trades_per_frame - 1) / trades_per_frame))
      frames=$((frames_per_second * duration))
      artifact="$out/$name/rate-$offered_trades_per_second"
      mkdir -p "$(dirname "$artifact")"
      ARRAKIS_HYBRID_CHECKPOINT_MODE="$mode" \
      ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS="$max_records" \
      ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS="$batch_delay" \
      ARRAKIS_PG_SYNCHRONOUS_COMMIT="$sync" \
      ARRAKIS_LATENCY_FRAMES="$frames" ARRAKIS_LATENCY_RATE="$frames_per_second" \
      ARRAKIS_LATENCY_DRAIN_SECONDS="$drain" ARRAKIS_LATENCY_COLD_START_SECONDS=10 \
      ARRAKIS_LATENCY_SUMMARY_ONLY=1 \
      ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS="$min_offer" \
      ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS="$min_offer" \
        "$root/bench/run_latency_isolated.sh" hybrid "$artifact" </dev/null > "$artifact.driver.log" 2>&1

      jq -n --argjson period_seconds 10 -f "$root/bench/latency_bucket_report.jq" \
        "$artifact/ingestion.jsonl" "$artifact/aggregation.jsonl" > "$artifact/10s-buckets.json"
      jq -n --argjson backlog_threshold_ms "$backlog_threshold_ms" --slurpfile env "$artifact/environment.json" --slurpfile buckets "$artifact/10s-buckets.json" '
        ($env[0]) as $e |
        (if $e.producer_acknowledged_trade_events > 0 then
           $e.aggregator_consumed_trade_events / $e.producer_acknowledged_trade_events else 0 end) as $ratio |
        [$buckets[0][] | select(.interval_start_seconds >= $e.cold_start_window_seconds and .enqueue_to_consume_p99_ms != null)] as $steady |
        (if ($steady|length) >= 2 then $steady[0].enqueue_to_consume_p99_ms else null end) as $first |
        (if ($steady|length) >= 2 then $steady[-1].enqueue_to_consume_p99_ms else null end) as $last |
        ($buckets[0] | map(select(.interval_start_seconds >= $e.cold_start_window_seconds and .enqueue_to_consume_p50_ms != null))) as $steady_lag |
        {consumed_over_ack_ratio:$ratio,steady_p99_first_ms:$first,steady_p99_last_ms:$last,
         drain_99pct:($ratio >= 0.99),
         p99_non_growing:($first != null and $last != null and $last <= $first * 1.10),
         persistent_backlog:([$steady_lag | to_entries[] | select(.key > 0 and .value.enqueue_to_consume_p50_ms >= $backlog_threshold_ms and $steady_lag[.key-1].enqueue_to_consume_p50_ms >= $backlog_threshold_ms)] | length > 0),
         persistent_backlog_threshold_p50_ms:$backlog_threshold_ms,
         sustainable:($ratio >= 0.99 and $first != null and $last != null and $last <= $first * 1.10 and ([$steady_lag | to_entries[] | select(.key > 0 and .value.enqueue_to_consume_p50_ms >= $backlog_threshold_ms and $steady_lag[.key-1].enqueue_to_consume_p50_ms >= $backlog_threshold_ms)] | length == 0))}
      ' > "$artifact/sustained-decision.json"

      samples="$artifact/operation_spans.samples.tsv"
      count=$(awk -F '\t' '$1=="postgres_checkpoint_transaction" {n++} END {print n+0}' "$samples")
      percentiles=$(awk -F '\t' '$1=="postgres_checkpoint_transaction" {print $2}' "$samples" | sort -n | \
        awk '{values[NR]=$1} END {
          n=NR; if(n==0){print "null null null"; exit}
          p50=values[int((n-1)*0.50)+1]; p99=values[int((n-1)*0.99)+1]; p999=values[int((n-1)*0.999)+1]
          printf "%.6f %.6f %.6f\n",p50,p99,p999
        }')
      read -r p50 p99 p999 <<< "$percentiles"
      offered=$(jq -r '.offered_trade_events' "$artifact/environment.json")
      acknowledged=$(jq -r '.producer_acknowledged_trade_events' "$artifact/environment.json")
      consumed=$(jq -r '.aggregator_consumed_trade_events' "$artifact/environment.json")
      ratio=$(jq -r '.consumed_over_ack_ratio' "$artifact/sustained-decision.json")
      first_p99=$(jq -r '.steady_p99_first_ms // "unavailable"' "$artifact/sustained-decision.json")
      last_p99=$(jq -r '.steady_p99_last_ms // "unavailable"' "$artifact/sustained-decision.json")
      sustainable=$(jq -r '.sustainable' "$artifact/sustained-decision.json")
      persistent_backlog=$(jq -r '.persistent_backlog' "$artifact/sustained-decision.json")
      printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$sync" "$mode" "${max_records:-1}" "$offered_trades_per_second" "$count" \
        "$p50" "$p99" "$p999" "$offered" "$acknowledged" "$consumed" "$ratio" \
        "$first_p99" "$last_p99" "$persistent_backlog" "$sustainable" >> "$summary"
    done
  done < <(matrix)
done

while IFS=$'\t' read -r sync mode max_records; do
  name="${mode}${max_records:+-$max_records}-sync-$sync"
  ARRAKIS_BACKEND_BUILD="$build" \
  ARRAKIS_HYBRID_CHECKPOINT_MODE="$mode" \
  ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS="$max_records" \
  ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS="$batch_delay" \
  ARRAKIS_PG_SYNCHRONOUS_COMMIT="$sync" \
  ARRAKIS_FAULT_POINT=after_kafka_transaction_commit_before_pg_mark \
    "$root/bench/experiment_hybrid_fault_trials.sh" "$out/fault-$name" 1 </dev/null \
    > "$out/fault-$name.driver.log" 2>&1
done < <(matrix)

printf 'checkpoint durability matrix complete; summary=%s\n' "$summary"
