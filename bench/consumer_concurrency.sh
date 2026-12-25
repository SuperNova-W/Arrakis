#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
dry_run=0
if [[ "${1:-}" == --dry-run ]]; then dry_run=1; shift; fi
if [[ "${1:-}" == --help || "${1:-}" == -h ]]; then
  cat <<'HELP'
Usage: bench/consumer_concurrency.sh [--dry-run] [artifact-directory]

Prepared hybrid aggregator concurrency sweep. Crosses worker counts 1, 2, 3,
and 6 with per_record and batch 32. Each configuration runs the open-loop
trade-rate steps from throughput_bottleneck_sweep.sh through latency_anatomy.sh,
then runs one existing SIGKILL/recovery trial after the Kafka transaction and
before the PostgreSQL outbox mark. A measured run requires the pinned latency
image, Docker, and backend/build/v2-verify binaries. --dry-run prints all
commands and writes no files or starts services.

Overrides: ARRAKIS_CONSUMER_CONCURRENCY_RATES (trades/s, default:
180 270 360 540 720 1080 1440 2160),
ARRAKIS_CONSUMER_CONCURRENCY_DURATION_SECONDS (default 60),
ARRAKIS_CONSUMER_CONCURRENCY_DRAIN_SECONDS (default 20),
ARRAKIS_CONSUMER_CONCURRENCY_BATCH_DELAY_MS (default 25),
ARRAKIS_LATENCY_IMAGE (default arrakis-latency:20261206-consumer-concurrency).
HELP
  exit 0
fi

out=${1:-"$root/bench/results/consumer-concurrency-$(date -u +%Y%m%dT%H%M%SZ)"}
rates_text=${ARRAKIS_CONSUMER_CONCURRENCY_RATES:-"180 270 360 540 720 1080 1440 2160"}
duration=${ARRAKIS_CONSUMER_CONCURRENCY_DURATION_SECONDS:-60}
drain=${ARRAKIS_CONSUMER_CONCURRENCY_DRAIN_SECONDS:-20}
batch_delay=${ARRAKIS_CONSUMER_CONCURRENCY_BATCH_DELAY_MS:-25}
build=${ARRAKIS_BACKEND_BUILD:-"$root/backend/build/v2-verify"}
image=${ARRAKIS_LATENCY_IMAGE:-arrakis-latency:20261206-consumer-concurrency}
fixture="$root/backend/tests/fixtures/finnhub_market_e2e.jsonl"
min_offer=1
backlog_threshold_ms=1000
read -r -a rates <<< "$rates_text"
[[ ${#rates[@]} -gt 0 ]] || { echo "at least one offered-rate step is required" >&2; exit 2; }
[[ "$duration" =~ ^[1-9][0-9]*$ && "$drain" =~ ^[0-9]+$ && "$batch_delay" =~ ^[1-9][0-9]*$ ]] || {
  echo "duration and batch delay must be positive integers; drain may be zero" >&2; exit 2;
}
trades_per_frame=$(jq -r '(.data // []) | length' "$fixture" | awk 'NR==1 {print; exit}')
uniform_frames=$(jq -s 'map((.data // []) | length) | unique | length' "$fixture")
[[ "$uniform_frames" == 1 && "$trades_per_frame" =~ ^[1-9][0-9]*$ ]] || {
  echo "fixture must have a uniform positive number of trades per frame" >&2; exit 2;
}
for rate in "${rates[@]}"; do
  [[ "$rate" =~ ^[1-9][0-9]*$ ]] || { echo "invalid rate step: $rate" >&2; exit 2; }
  (( rate % trades_per_frame == 0 )) || {
    echo "rate $rate must be divisible by fixture trades/frame ($trades_per_frame)" >&2
    exit 2
  }
done

matrix() {
  local workers mode
  for workers in 1 2 3 6; do
    for mode in per_record batch; do
      printf '%s\t%s\t%s\n' "$workers" "$mode" "$([[ "$mode" == batch ]] && echo 32 || echo 1)"
    done
  done
}

config_name() {
  local workers=$1 mode=$2
  if [[ "$mode" == batch ]]; then
    printf 'workers-%s-batch32' "$workers"
  else
    printf 'workers-%s-per_record' "$workers"
  fi
}

printf 'artifact_root=%s\n' "$out"
printf 'source=synthetic Finnhub-format fixture; no provider calls\n'
printf 'workers=1 2 3 6\ncheckpoint_modes=per_record batch-32\nrates_trades_per_second=%s\n' "${rates[*]}"
printf 'duration_seconds=%s\ndrain_seconds=%s\nbatch_delay_ms=%s\n' "$duration" "$drain" "$batch_delay"
printf 'sustainability=consumed/acknowledged>=0.99;last steady 10s p99<=1.10*first steady p99;no two adjacent steady 10s p50 buckets>=%sms\n' "$backlog_threshold_ms"
printf 'commit_behavior=workers own partition state and postgres connection; Kafka offset commits serialized by the committer with poll-thread group metadata\n'

while IFS=$'\t' read -r workers mode batch_records; do
  name=$(config_name "$workers" "$mode")
  checkpoint_mode=$mode
  [[ "$mode" != batch ]] || checkpoint_mode=batch
  for offered_trades_per_second in "${rates[@]}"; do
    frames_per_second=$((offered_trades_per_second / trades_per_frame))
    frames=$((frames_per_second * duration))
    artifact="$out/$name/rate-$offered_trades_per_second"
    cmd=(env
      "ARRAKIS_BAR_AGGREGATION_MODE=hybrid"
      "ARRAKIS_HYBRID_WORKERS=$workers"
      "ARRAKIS_HYBRID_CHECKPOINT_MODE=$checkpoint_mode"
      "ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS=$([[ "$mode" == batch ]] && echo "$batch_records" || echo '')"
      "ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS=$batch_delay"
      "ARRAKIS_PG_SYNCHRONOUS_COMMIT=on"
      "ARRAKIS_LATENCY_FRAMES=$frames"
      "ARRAKIS_LATENCY_RATE=$frames_per_second"
      "ARRAKIS_LATENCY_DRAIN_SECONDS=$drain"
      "ARRAKIS_LATENCY_COLD_START_SECONDS=10"
      "ARRAKIS_LATENCY_SUMMARY_ONLY=1"
      "ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS=$min_offer"
      "ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS=$min_offer"
      "ARRAKIS_LATENCY_IMAGE=$image"
      "$root/bench/run_latency_isolated.sh" hybrid "$artifact")
    printf '\ncase=%s offered_trades_per_second=%s frame_rate=%s/s frames=%s\n  ' \
      "$name" "$offered_trades_per_second" "$frames_per_second" "$frames"
    printf '%q ' "${cmd[@]}"
    printf '\n'
  done
  fault_cmd=(env
    "ARRAKIS_BACKEND_BUILD=$build"
    "ARRAKIS_HYBRID_WORKERS=$workers"
    "ARRAKIS_HYBRID_CHECKPOINT_MODE=$checkpoint_mode"
    "ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS=$([[ "$mode" == batch ]] && echo "$batch_records" || echo '')"
    "ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS=$batch_delay"
    "ARRAKIS_PG_SYNCHRONOUS_COMMIT=on"
    "ARRAKIS_FAULT_POINT=after_kafka_transaction_commit_before_pg_mark"
    "$root/bench/experiment_hybrid_fault_trials.sh" "$out/fault-$name" 1)
  printf 'fault-recovery case=%s SIGKILL=after_kafka_transaction_commit_before_pg_mark\n  ' "$name"
  printf '%q ' "${fault_cmd[@]}"
  printf '\n'
done < <(matrix)

if (( dry_run )); then
  printf '\ndry_run=true; no Docker commands or artifact files created\n'
  exit 0
fi

[[ ! -e "$out" ]] || { echo "refusing to overwrite artifact path: $out" >&2; exit 2; }
command -v docker >/dev/null
command -v jq >/dev/null
[[ -x "$build/bar-aggregator" && -x "$build/market-stream-fixture" ]] || {
  echo "build bar-aggregator and market-stream-fixture in $build first" >&2; exit 2;
}
if ! strings "$build/bar-aggregator" | rg -q 'ARRAKIS_HYBRID_WORKERS' ||
   ! strings "$build/bar-aggregator" | rg -q 'ARRAKIS_HYBRID_WORKER_QUEUE_CAPACITY' ||
   ! strings "$build/bar-aggregator" | rg -q 'arrakis_hybrid_committer_queue_depth'; then
  echo "bar-aggregator binary lacks the opt-in worker runtime and queue metrics; refusing a serial false-comparison sweep" >&2
  exit 2
fi
docker image inspect "$image" >/dev/null || {
  echo "build the pinned latency image first: $image" >&2; exit 2;
}
mkdir -p "$out"
out=$(cd "$out" && pwd)
summary="$out/consumer-concurrency.tsv"
printf 'workers\tcheckpoint_mode\tbatch_records\toffered_trades_per_second\toffered\tacknowledged\tconsumed\tconsumed_over_ack_ratio\tsteady_p99_first_ms\tsteady_p99_last_ms\tpersistent_backlog\tsustainable\n' > "$summary"

while IFS=$'\t' read -r workers mode batch_records; do
  name=$(config_name "$workers" "$mode")
  checkpoint_mode=$mode
  [[ "$mode" != batch ]] || checkpoint_mode=batch
  for offered_trades_per_second in "${rates[@]}"; do
    frames_per_second=$((offered_trades_per_second / trades_per_frame))
    frames=$((frames_per_second * duration))
    artifact="$out/$name/rate-$offered_trades_per_second"
    mkdir -p "$(dirname "$artifact")"
    ARRAKIS_HYBRID_WORKERS="$workers" \
    ARRAKIS_HYBRID_CHECKPOINT_MODE="$checkpoint_mode" \
    ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS="$([[ "$mode" == batch ]] && echo "$batch_records" || echo '')" \
    ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS="$batch_delay" \
    ARRAKIS_PG_SYNCHRONOUS_COMMIT=on \
    ARRAKIS_LATENCY_FRAMES="$frames" ARRAKIS_LATENCY_RATE="$frames_per_second" \
    ARRAKIS_LATENCY_DRAIN_SECONDS="$drain" ARRAKIS_LATENCY_COLD_START_SECONDS=10 \
    ARRAKIS_LATENCY_SUMMARY_ONLY=1 \
    ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS="$min_offer" \
    ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS="$min_offer" \
    ARRAKIS_LATENCY_IMAGE="$image" \
      "$root/bench/run_latency_isolated.sh" hybrid "$artifact" \
      >"$artifact.driver.log" 2>&1

    jq -n --argjson period_seconds 10 -f "$root/bench/latency_bucket_report.jq" \
      "$artifact/ingestion.jsonl" "$artifact/aggregation.jsonl" > "$artifact/10s-buckets.json"
    jq -n --argjson backlog_threshold_ms "$backlog_threshold_ms" \
      --slurpfile env "$artifact/environment.json" --slurpfile buckets "$artifact/10s-buckets.json" '
      ($env[0]) as $e |
      (if $e.producer_acknowledged_trade_events>0 then $e.aggregator_consumed_trade_events/$e.producer_acknowledged_trade_events else 0 end) as $ratio |
      [$buckets[0][] | select(.interval_start_seconds >= $e.cold_start_window_seconds and .enqueue_to_consume_p99_ms != null)] as $steady |
      (if ($steady|length)>=2 then $steady[0].enqueue_to_consume_p99_ms else null end) as $first |
      (if ($steady|length)>=2 then $steady[-1].enqueue_to_consume_p99_ms else null end) as $last |
      [$buckets[0][] | select(.interval_start_seconds >= $e.cold_start_window_seconds and .enqueue_to_consume_p50_ms != null)] as $lag |
      {ratio:$ratio,first:$first,last:$last,
       persistent_backlog:([$lag|to_entries[]|select(.key>0 and .value.enqueue_to_consume_p50_ms >= $backlog_threshold_ms and $lag[.key-1].enqueue_to_consume_p50_ms >= $backlog_threshold_ms)]|length>0),
       sustainable:($ratio>=0.99 and $first!=null and $last!=null and $last<=$first*1.10 and ($steady|length)>=2 and
         ([$lag|to_entries[]|select(.key>0 and .value.enqueue_to_consume_p50_ms >= $backlog_threshold_ms and $lag[.key-1].enqueue_to_consume_p50_ms >= $backlog_threshold_ms)]|length==0))}
      ' > "$artifact/sustained-decision.json"
    offered=$(jq -r '.offered_trade_events' "$artifact/environment.json")
    acknowledged=$(jq -r '.producer_acknowledged_trade_events' "$artifact/environment.json")
    consumed=$(jq -r '.aggregator_consumed_trade_events' "$artifact/environment.json")
    decision="$artifact/sustained-decision.json"
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$workers" "$checkpoint_mode" "$batch_records" "$offered_trades_per_second" \
      "$offered" "$acknowledged" "$consumed" "$(jq -r .ratio "$decision")" \
      "$(jq -r '.first // "unavailable"' "$decision")" \
      "$(jq -r '.last // "unavailable"' "$decision")" \
      "$(jq -r .persistent_backlog "$decision")" "$(jq -r .sustainable "$decision")" >> "$summary"
  done
  ARRAKIS_BACKEND_BUILD="$build" \
  ARRAKIS_HYBRID_WORKERS="$workers" \
  ARRAKIS_HYBRID_CHECKPOINT_MODE="$checkpoint_mode" \
  ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS="$([[ "$mode" == batch ]] && echo "$batch_records" || echo '')" \
  ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS="$batch_delay" \
  ARRAKIS_PG_SYNCHRONOUS_COMMIT=on \
  ARRAKIS_FAULT_POINT=after_kafka_transaction_commit_before_pg_mark \
    "$root/bench/experiment_hybrid_fault_trials.sh" "$out/fault-$name" 1 \
    >"$out/fault-$name.driver.log" 2>&1
done < <(matrix)

printf 'consumer concurrency sweep complete; summary=%s\n' "$summary"
