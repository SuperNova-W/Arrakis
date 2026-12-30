#!/usr/bin/env bash
set -euo pipefail
printf '| Stage | p50 ms | p99 ms | p99.9 ms | Samples |\n'
printf '|---|---:|---:|---:|---:|\n'
jq -r '.stages | to_entries[] |
  "| \(.key) | \(if .value.p50_us == null then "unmeasured" else (.value.p50_us/1000|tostring) end) | \(if .value.p99_us == null then "unmeasured" else (.value.p99_us/1000|tostring) end) | \(if .value.p99_9_us == null then "unmeasured" else (.value.p99_9_us/1000|tostring) end) | \(.value.count) |"' "${1:?result JSON required}"
