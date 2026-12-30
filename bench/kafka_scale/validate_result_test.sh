#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
validator="$root/bench/kafka_scale/validate_result.jq"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cat >"$tmp/pass.json" <<'JSON'
{"measurement_valid":true,"unique_consumed":12,"missing_sequence_ids":0,"duplicate_sequence_ids":0,"invalid_records":0,"producer_delivery_failures":0,"producer_acked_records":12,"latency_sample_count":10,"ack_latency_sample_count":10,"percentile_method":"nearest-rank ceil(p*n)","p50_latency_ms":1.0,"p95_latency_ms":2.0,"p99_latency_ms":3.0,"ack_latency_p50_ms":0.5,"ack_latency_p95_ms":0.8,"ack_latency_p99_ms":1.1,"measured_source_timeline_s":5.0,"wall_elapsed_to_consumption_s":6.0,"configured_record_bytes_minimum":512,"configured_topic_partitions":3,"consumers":2,"input_source":"synthetic sequence payloads","consumer_assigned_partitions":[2,1],"consumer_partition_sets":[[0,2],[1]],"consumer_assignment_changes_after_initial":[0,0]}
JSON
jq -e --argjson events 10 --argjson warmup 2 -f "$validator" "$tmp/pass.json" >/dev/null
for mutation in bad_unique bad_assignment bad_rebalance bad_samples; do
  case "$mutation" in
    bad_unique) jq '.unique_consumed=11' "$tmp/pass.json" >"$tmp/$mutation.json" ;;
    bad_assignment) jq '.consumer_partition_sets=[[0,1],[1]]' "$tmp/pass.json" >"$tmp/$mutation.json" ;;
    bad_rebalance) jq '.consumer_assignment_changes_after_initial=[1,0]' "$tmp/pass.json" >"$tmp/$mutation.json" ;;
    bad_samples) jq '.latency_sample_count=9' "$tmp/pass.json" >"$tmp/$mutation.json" ;;
  esac
  if jq -e --argjson events 10 --argjson warmup 2 -f "$validator" "$tmp/$mutation.json" >/dev/null; then
    echo "validator accepted invalid fixture: $mutation" >&2; exit 1
  fi
done
echo "kafka-scale result predicate self-test: PASS (one valid, four rejected fixtures)"
