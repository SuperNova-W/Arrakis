#!/usr/bin/env bash
set -euo pipefail
printf '| Artifact | Source | Events | Events/s | p50 ms | p99 ms | p99.9 ms |\n'
printf '|---|---|---:|---:|---:|---:|---:|\n'
for file in "$@"; do
    jq -r --arg artifact "$file" '
        if .stages then
          "| \($artifact) | \(.load_source), \(.transport) | \(.events) | \(.throughput_events_per_second) | \(.stages.scheduled_to_complete.p50_us/1000) | \(.stages.scheduled_to_complete.p99_us/1000) | \(.stages.scheduled_to_complete.p99_9_us/1000) |"
        else
          "| \($artifact) | synthetic, legacy Kafka | \(.events) | \(.throughput_events_per_second) | \(.latency_p50_ms) | \(.latency_p99_ms) | unavailable |"
        end' "$file"
done
