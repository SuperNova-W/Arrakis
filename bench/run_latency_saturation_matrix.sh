#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"
summary=bench/results/2026-12-05-latency-saturation-matrix.tsv
[[ ! -e "$summary" ]] || { echo "refusing to overwrite $summary" >&2; exit 2; }
mkdir -p bench/results
printf 'mode\toffered_trades_per_second\toffered\tacknowledged\tconsumed\tconsumed_over_ack_ratio\tsteady_p99_first_ms\tsteady_p99_last_ms\tdrain_99pct\tp99_non_growing\tsustained\n' > "$summary"
for mode in legacy hybrid; do
  for trades_per_second in 180 360 720 1440 1800; do
    frames_per_second=$((trades_per_second / 18))
    frames=$((frames_per_second * 60))
    profile=0
    frequency=99
    if [[ "$trades_per_second" == 1800 ]]; then profile=1; frequency=999; fi
    artifact="bench/results/2026-12-05-latency-saturation-${mode}-${trades_per_second}"
    ARRAKIS_LATENCY_FRAMES="$frames" ARRAKIS_LATENCY_RATE="$frames_per_second" \
      ARRAKIS_LATENCY_DRAIN_SECONDS=20 ARRAKIS_LATENCY_COLD_START_SECONDS=30 \
      ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS=0 ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS=0 \
      ARRAKIS_LATENCY_PERF_PROFILE="$profile" ARRAKIS_LATENCY_PERF_FREQUENCY="$frequency" \
      "$root/bench/run_latency_isolated.sh" "$mode" "$artifact"
    jq -n --argjson period_seconds 10 -f "$root/bench/latency_bucket_report.jq" \
      "$artifact/ingestion.jsonl" "$artifact/aggregation.jsonl" > "$artifact/10s-buckets.json"
    offered=$(jq -r '.offered_trade_events' "$artifact/environment.json")
    acknowledged=$(jq -r '.producer_acknowledged_trade_events' "$artifact/environment.json")
    consumed=$(jq -r '.aggregator_consumed_trade_events' "$artifact/environment.json")
    jq -n --slurpfile env "$artifact/environment.json" --slurpfile buckets "$artifact/10s-buckets.json" '
      ($env[0]) as $e |
      (if $e.producer_acknowledged_trade_events > 0 then
         $e.aggregator_consumed_trade_events / $e.producer_acknowledged_trade_events else 0 end) as $ratio |
      [$buckets[0][] | select(.interval_start_seconds >= $e.cold_start_window_seconds and .enqueue_to_consume_p99_ms != null)] as $steady |
      (if ($steady|length) >= 2 then $steady[0].enqueue_to_consume_p99_ms else null end) as $first |
      (if ($steady|length) >= 2 then $steady[-1].enqueue_to_consume_p99_ms else null end) as $last |
      {consumed_over_ack_ratio:$ratio,steady_p99_first_ms:$first,steady_p99_last_ms:$last,
       drain_99pct:($ratio >= 0.99),
       p99_non_growing:($first != null and $last != null and $last <= $first * 1.10),
       steady_p99_bucket_count:($steady|length)} |
      . + {sustained:(.drain_99pct and .p99_non_growing)}
    ' > "$artifact/sustained-decision.json"
    ratio=$(jq -r '.consumed_over_ack_ratio' "$artifact/sustained-decision.json")
    first_p99=$(jq -r '.steady_p99_first_ms // "unavailable"' "$artifact/sustained-decision.json")
    last_p99=$(jq -r '.steady_p99_last_ms // "unavailable"' "$artifact/sustained-decision.json")
    drain_ok=$(jq -r '.drain_99pct' "$artifact/sustained-decision.json")
    p99_ok=$(jq -r '.p99_non_growing' "$artifact/sustained-decision.json")
    sustained=$(jq -r '.sustained' "$artifact/sustained-decision.json")
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
      "$mode" "$trades_per_second" "$offered" "$acknowledged" "$consumed" "$ratio" \
      "$first_p99" "$last_p99" "$drain_ok" "$p99_ok" "$sustained" >> "$summary"
    printf 'mode=%s offered_trades_per_s=%s offered=%s ack=%s consumed=%s sustained=%s artifacts=%s\n' \
      "$mode" "$trades_per_second" "$offered" "$acknowledged" "$consumed" "$sustained" "$artifact"
  done
done
