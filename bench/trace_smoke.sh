#!/usr/bin/env bash
# Synthetic fixture; no Finnhub connection or raw market capture.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
out=${1:?artifact directory required}
mkdir -p "$out"
out=$(cd -- "$out" && pwd)
task_tmp=$(mktemp -d)
trap 'rm -rf "$task_tmp"' EXIT
docker exec "${KAFKA_CONTAINER:-arrakis-v2-bench-kafka-1}" kafka-topics.sh \
    --bootstrap-server localhost:9092 --create --if-not-exists \
    --topic arrakis.v2.trace.fixture --partitions 6 --replication-factor 1 >/dev/null
jq '.raw_trade_topic="arrakis.v2.trace.fixture" | .metrics_port=19101' \
    "$root/backend/config/ingestion.json" > "$task_tmp/ingestion.json"
cd "$root/backend"
env KAFKA_BOOTSTRAP_SERVERS="${BROKERS:-localhost:9094}" \
    ARRAKIS_INGESTION_CONFIG="$task_tmp/ingestion.json" \
    ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$task_tmp/spool" \
    ARRAKIS_STAGE_TRACE="$out/ingestion.jsonl" \
    ARRAKIS_TRACE_SOURCE=synthetic \
    ./build/release/market-ingestion --fixture tests/fixtures/finnhub_market_e2e.jsonl \
    > "$out/ingestion.stdout" 2> "$out/ingestion.stderr"
./build/release/v2-bench/arrakis-trace-report "$out/ingestion.jsonl" > "$out/report.json"
jq -e '.stages.websocket_receive_to_parse_complete.count > 0 and
       .stages.producer_enqueue_begin_to_produce_ack.count > 0 and
       .trace_records_suppressed == 0' "$out/report.json" >/dev/null
cat "$out/report.json"
