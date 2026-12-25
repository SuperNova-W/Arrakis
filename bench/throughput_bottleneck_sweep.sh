#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
if [[ $# != 3 ]]; then
  echo "usage: $0 BEFORE|AFTER IMAGE ARTIFACT-DIRECTORY" >&2
  exit 2
fi
build=$1
image=$2
out=$3
[[ "$build" == BEFORE || "$build" == AFTER ]] || { echo "build must be BEFORE or AFTER" >&2; exit 2; }
[[ ! -e "$out" ]] || { echo "refusing to overwrite artifact path: $out" >&2; exit 2; }
[[ "$out" == /* ]] || out="$root/$out"
mkdir -p "$out"
out=$(cd "$out" && pwd)

rates=(180 270 360 540 720 1080 1440 2160)
duration=60
drain=20
cold=10
batch_delay=25
sync=on
fixture="$root/backend/tests/fixtures/finnhub_market_e2e.jsonl"
trades_per_frame=$(jq -r '(.data // []) | length' "$fixture" | awk 'NR==1{print; exit}')
uniform_frames=$(jq -s 'map((.data // []) | length) | unique | length' "$fixture")
[[ "$uniform_frames" == 1 && "$trades_per_frame" == 18 ]] || {
  echo "expected the pinned Finnhub fixture to have 18 trades per frame" >&2; exit 2;
}
for rate in "${rates[@]}"; do
  if (( rate % trades_per_frame != 0 )); then echo "rate $rate is not divisible by trades/frame $trades_per_frame" >&2; exit 2; fi
done

image_id=$(docker image inspect --format '{{.Id}}' "$image")
if [[ "$build" == BEFORE ]]; then
  build_dir=before
else
  build_dir=${ARRAKIS_BOTTLENECK_BUILD_DIR:-fixed}
fi
cat > "$out/sweep-manifest.txt" <<EOF
build=$build
image=$image
image_id=$image_id
platform=$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")
source_tree_hash=$(cat "$root/bench/results/2026-12-06-bottleneck-${build_dir}-build/source-tree.sha256" | awk '{print $1}')
fixture=$fixture
fixture_sha256=$(shasum -a 256 "$fixture" | awk '{print $1}')
rates_trades_per_second=${rates[*]}
scheduled_load_seconds=$duration
drain_seconds=$drain
cold_start_seconds=$cold
aggregation_partitions=6
trades_per_frame=$trades_per_frame
postgres_synchronous_commit=$sync
hybrid_max_delay_ms=$batch_delay
stage_trace=1
summary_only=1
sustainability=consumed/acknowledged>=0.99;steady_10s_p99_last<=1.10*first;no_two_consecutive_steady_10s_buckets_with_p50>=1000ms
host=$(uname -a)
docker_vm_arch=$(docker info --format '{{.Architecture}}')
docker_vm_cpus=$(docker info --format '{{.NCPU}}')
docker_vm_memory_bytes=$(docker info --format '{{.MemTotal}}')
co_resident_containers=$(docker ps --format '{{.Names}}' | tr '\n' ',')
command=$(printf '%q ' "$root/bench/throughput_bottleneck_sweep.sh" "$build" "$image" "$out")
runner_sha256=$(shasum -a 256 "$root/bench/throughput_bottleneck_sweep.sh" | awk '{print $1}')
isolated_runner_sha256=$(shasum -a 256 "$root/bench/run_latency_isolated.sh" | awk '{print $1}')
anatomy_runner_sha256=$(shasum -a 256 "$root/bench/latency_anatomy.sh" | awk '{print $1}')
EOF

summary="$out/summary.tsv"
printf 'build\tmode\tbatch_records\toffered_trades_per_second\toffered\tacknowledged\tconsumed\tconsumed_per_second\tconsumed_over_ack_ratio\tfirst_steady_p99_ms\tlast_steady_p99_ms\tpersistent_backlog\tsustainable\tpg_checkpoint_p50_ms\tpg_checkpoint_p99_ms\thybrid_kafka_txn_p50_ms\thybrid_kafka_txn_p99_ms\n' > "$summary"

for spec in 'legacy legacy 1' 'hybrid per_record 1' 'hybrid batch 8' 'hybrid batch 32'; do
  read -r aggregation_mode checkpoint_mode batch_records <<< "$spec"
  mode_label="$aggregation_mode-$checkpoint_mode"
  [[ "$checkpoint_mode" != batch ]] || mode_label="$aggregation_mode-batch-$batch_records"
  for rate in "${rates[@]}"; do
    frame_rate=$((rate / trades_per_frame))
    frames=$((frame_rate * duration))
    artifact="$out/$mode_label/$rate"
    mkdir -p "$(dirname "$artifact")"
    echo "[$build] start mode=$mode_label rate=$rate trades/s frames=$frames frame_rate=$frame_rate/s $(date -u +%Y-%m-%dT%H:%M:%SZ)" | tee -a "$out/progress.log"
    common_env=(
      "ARRAKIS_LATENCY_IMAGE=$image"
      "ARRAKIS_LATENCY_FRAMES=$frames"
      "ARRAKIS_LATENCY_RATE=$frame_rate"
      "ARRAKIS_LATENCY_DRAIN_SECONDS=$drain"
      "ARRAKIS_LATENCY_COLD_START_SECONDS=$cold"
      "ARRAKIS_LATENCY_STAGE_TRACE=1"
      "ARRAKIS_LATENCY_SUMMARY_ONLY=1"
      "ARRAKIS_LATENCY_METRICS_SAMPLE_SECONDS=5"
      "ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS=1"
      "ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS=1"
      "ARRAKIS_PG_SYNCHRONOUS_COMMIT=$sync"
      "ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS=$batch_delay"
    )
    run_env=("${common_env[@]}")
    if [[ "$aggregation_mode" == hybrid ]]; then
      run_env+=("ARRAKIS_HYBRID_CHECKPOINT_MODE=$checkpoint_mode")
      if [[ "$checkpoint_mode" == batch ]]; then
        run_env+=("ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS=$batch_records")
      else
        run_env+=("ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS=")
      fi
    fi
    env "${run_env[@]}" \
      bash "$root/bench/run_latency_isolated.sh" "$aggregation_mode" "$artifact" \
      > "$artifact.driver.log" 2>&1 || {
        status=$?
        echo "[$build] FAILED mode=$mode_label rate=$rate status=$status $(date -u +%Y-%m-%dT%H:%M:%SZ)" | tee -a "$out/progress.log"
        exit "$status"
      }

    jq -n --argjson period_seconds 10 -f "$root/bench/latency_bucket_report.jq" \
      "$artifact/ingestion.jsonl" "$artifact/aggregation.jsonl" > "$artifact/10s-buckets.json"
    jq -n --slurpfile env "$artifact/environment.json" --slurpfile buckets "$artifact/10s-buckets.json" \
      --argjson backlog_threshold_ms 1000 --argjson cold_start_seconds "$cold" '
      ($env[0]) as $e |
      [$buckets[0][] | select(.interval_start_seconds >= $cold_start_seconds and .enqueue_to_consume_p99_ms != null)] as $steady |
      (if ($steady|length)>0 then $steady[0].enqueue_to_consume_p99_ms else null end) as $first |
      (if ($steady|length)>0 then $steady[-1].enqueue_to_consume_p99_ms else null end) as $last |
      [$steady | to_entries[] | select(.key>0 and .value.enqueue_to_consume_p50_ms >= $backlog_threshold_ms and $steady[.key-1].enqueue_to_consume_p50_ms >= $backlog_threshold_ms)] | length>0 as $persistent |
      (if $e.producer_acknowledged_trade_events>0 then $e.aggregator_consumed_trade_events/$e.producer_acknowledged_trade_events else 0 end) as $ratio |
      {offered:$e.offered_trade_events,acknowledged:$e.producer_acknowledged_trade_events,consumed:$e.aggregator_consumed_trade_events,
       consumed_over_ack_ratio:$ratio,consumed_trades_per_second:($e.aggregator_consumed_trade_events/$e.offered_load_process_elapsed_seconds),
       steady_bucket_count:($steady|length),steady_p99_first_ms:$first,steady_p99_last_ms:$last,persistent_backlog:$persistent,
       sustainable:($ratio>=0.99 and $first!=null and $last!=null and $last<=$first*1.10 and ($steady|length)>=2 and ($persistent|not))}
      ' > "$artifact/sustained-decision.json"

    spans="$artifact/operation_spans.json"
    jq -nr --arg build "$build" --arg mode "$mode_label" --argjson rate "$rate" \
      --slurpfile e "$artifact/environment.json" --slurpfile s "$spans" \
      --slurpfile d "$artifact/sustained-decision.json" '
      def span($name;$field): ([ $s[0][] | select(.span==$name) ][0][$field] // "");
      [$build,$mode,(if $mode=="hybrid-per_record" then 1 elif $mode=="hybrid-batch-8" then 8 elif $mode=="hybrid-batch-32" then 32 else 1 end),$rate,
       $d[0].offered,$d[0].acknowledged,$d[0].consumed,$d[0].consumed_trades_per_second,
       $d[0].consumed_over_ack_ratio,$d[0].steady_p99_first_ms,$d[0].steady_p99_last_ms,
       $d[0].persistent_backlog,$d[0].sustainable,
       span("postgres_checkpoint_transaction";"p50_ms"),span("postgres_checkpoint_transaction";"p99_ms"),
       span("hybrid_kafka_transaction_including_offset_commit";"p50_ms"),span("hybrid_kafka_transaction_including_offset_commit";"p99_ms")]
      | @tsv' >> "$summary"
    echo "[$build] done mode=$mode_label rate=$rate sustainable=$(jq -r .sustainable "$artifact/sustained-decision.json") consumed=$(jq -r .consumed "$artifact/sustained-decision.json") $(date -u +%Y-%m-%dT%H:%M:%SZ)" | tee -a "$out/progress.log"
    rm -f "$artifact/ingestion.jsonl" "$artifact/aggregation.jsonl" \
      "$artifact/10s-buckets.json" "$artifact/operation_spans.samples.tsv"
  done
done
echo "complete build=$build summary=$summary $(date -u +%Y-%m-%dT%H:%M:%SZ)" | tee -a "$out/progress.log"
