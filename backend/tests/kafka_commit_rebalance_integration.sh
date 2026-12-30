#!/usr/bin/env bash
set -euo pipefail

command -v docker >/dev/null && docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd "$backend_root"
fixture_binary=${1:?market stream fixture binary is required}
market_ingestion=${2:?market ingestion binary is required}
project="arrakis-commit-rebalance-${$}"
port_base=$((26000 + ($$ % 12000)))
task_tmp=$(mktemp -d)
backpressure_pid=''
ingestion_pid=''
spool_path="$task_tmp/market-ingestion-spool"
compose=(docker compose --project-name "$project" --file "$backend_root/docker-compose.yml" \
    --file "$backend_root/tests/kafka_fast_retention_override.yml")

cleanup() {
    for pid in "$backpressure_pid" "$ingestion_pid"; do
        if [[ -n "$pid" ]]; then
            kill "$pid" >/dev/null 2>&1 || true
            wait "$pid" >/dev/null 2>&1 || true
        fi
    done
    "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
    rm -rf "$task_tmp"
}
trap cleanup EXIT

export KAFKA_INTERNAL_HOST_PORT=$((port_base + 1))
export KAFKA_EXTERNAL_HOST_PORT=$port_base
"${compose[@]}" up -d kafka

wait_for_kafka() {
    local attempts=${1:-60}
    for _ in $(seq 1 "$attempts"); do
        if "${compose[@]}" exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list >/dev/null 2>&1; then
            return 0
        fi
        sleep 1
    done
    echo 'Timed out waiting for the test Kafka broker' >&2
    return 1
}
wait_for_kafka
"${compose[@]}" exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 \
    --create --topic market.transaction.visibility.fixture --partitions 1 --replication-factor 1 >/dev/null
"$fixture_binary" publish-aborted-transaction "localhost:$KAFKA_EXTERNAL_HOST_PORT" | tee "$task_tmp/aborted-tx-publish.log"
grep -qx 'PASS: aborted Kafka transaction completed' "$task_tmp/aborted-tx-publish.log"
"$fixture_binary" assert-transaction-visibility "localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    | tee "$task_tmp/aborted-tx-visibility.log"
grep -qx 'PASS: default downstream isolation hides aborted Kafka transaction output' "$task_tmp/aborted-tx-visibility.log"
"$fixture_binary" assert-delivery-observer "localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    | tee "$task_tmp/delivery-observer.log"
grep -qx 'PASS: observer exception counted separately; acknowledged Kafka record remains visible' \
    "$task_tmp/delivery-observer.log"
"${compose[@]}" exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 \
    --create --topic market.raw.trades --partitions 6 --replication-factor 1 >/dev/null
"$fixture_binary" publish-trades "localhost:$KAFKA_EXTERNAL_HOST_PORT" 1893456000000
"$fixture_binary" rebalance-commit-probe \
    "localhost:$KAFKA_EXTERNAL_HOST_PORT" "commit-ack-fixture-${$}" | tee "$task_tmp/commit.log"
grep -qx 'PASS: synchronous commit acknowledged an owned partition and deferred a revoked partition' \
    "$task_tmp/commit.log"

retention_topic='market.offset.retention.fixture'
"${compose[@]}" exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 \
    --create --topic "$retention_topic" --partitions 1 --replication-factor 1 >/dev/null
"$fixture_binary" publish-offset-retention-records "localhost:$KAFKA_EXTERNAL_HOST_PORT"
retention_group="retention-gap-fixture-${$}"
retention_prepare=$(
    "$fixture_binary" prepare-offset-retention-gap \
        "localhost:$KAFKA_EXTERNAL_HOST_PORT" "$retention_group"
)
read -r retention_partition retention_delete_before <<<"$retention_prepare"
if [[ ! "$retention_partition" =~ ^[0-9]+$ || ! "$retention_delete_before" =~ ^[1-9][0-9]*$ ]]; then
    echo "invalid retention-gap fixture coordinates: $retention_prepare" >&2
    exit 1
fi
cat >"$task_tmp/delete-records.json" <<JSON
{"partitions":[{"topic":"$retention_topic","partition":$retention_partition,"offset":$retention_delete_before}],"version":1}
JSON
"${compose[@]}" cp "$task_tmp/delete-records.json" kafka:/tmp/arrakis-delete-records.json
"${compose[@]}" exec -T kafka kafka-delete-records.sh \
    --bootstrap-server kafka:9092 --offset-json-file /tmp/arrakis-delete-records.json \
    >"$task_tmp/delete-records.log"
"$fixture_binary" assert-offset-retention-gap-rejected \
    "localhost:$KAFKA_EXTERNAL_HOST_PORT" "$retention_group" | tee "$task_tmp/retention-gap.log"
grep -qx 'PASS: consumer failed closed when its committed offset expired from retention' \
    "$task_tmp/retention-gap.log"

physical_topic='market.offset.physical-retention.fixture'
"${compose[@]}" exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 \
    --create --topic "$physical_topic" --partitions 1 --replication-factor 1 >/dev/null
"${compose[@]}" exec -T kafka kafka-configs.sh --bootstrap-server kafka:9092 \
    --entity-type topics --entity-name "$physical_topic" --alter \
    --add-config 'retention.ms=5000,segment.ms=1000,segment.jitter.ms=0' >/dev/null
physical_config=$("${compose[@]}" exec -T kafka kafka-configs.sh --bootstrap-server kafka:9092 \
    --entity-type topics --entity-name "$physical_topic" --describe)
grep -q 'retention.ms=5000' <<<"$physical_config"
grep -q 'segment.ms=1000' <<<"$physical_config"
physical_group="physical-retention-gap-fixture-${$}"
"$fixture_binary" publish-physical-retention-initial "localhost:$KAFKA_EXTERNAL_HOST_PORT"
"$fixture_binary" prepare-physical-retention-gap \
    "localhost:$KAFKA_EXTERNAL_HOST_PORT" "$physical_group" | tee "$task_tmp/physical-prepare.log"
grep -qx 'PASS: committed an offset inside the first physical-retention segment' \
    "$task_tmp/physical-prepare.log"
sleep 2
"$fixture_binary" publish-physical-retention-roll "localhost:$KAFKA_EXTERNAL_HOST_PORT"
"$fixture_binary" assert-physical-retention-gap-rejected \
    "localhost:$KAFKA_EXTERNAL_HOST_PORT" "$physical_group" | tee "$task_tmp/physical-retention.log"
grep -qx 'PASS: time-based segment retention advanced the log start beyond the committed offset' \
    "$task_tmp/physical-retention.log"

backpressure_topic='market.producer.backpressure.fixture'
"${compose[@]}" exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 \
    --create --topic "$backpressure_topic" --partitions 1 --replication-factor 1 >/dev/null
"${compose[@]}" stop kafka >/dev/null
env ARRAKIS_KAFKA_PRODUCER_MAX_MESSAGES=1 ARRAKIS_KAFKA_PRODUCER_MAX_KBYTES=1024 \
    "$fixture_binary" publish-backpressure-probe "localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    >"$task_tmp/backpressure.log" 2>&1 &
backpressure_pid=$!
backpressure_ready=0
for _ in $(seq 1 100); do
    if grep -qx 'BACKPRESSURE_FIRST_QUEUED' "$task_tmp/backpressure.log" 2>/dev/null; then
        backpressure_ready=1
        break
    fi
    if ! kill -0 "$backpressure_pid" 2>/dev/null; then break; fi
    sleep 0.1
done
if [[ "$backpressure_ready" -ne 1 ]]; then
    cat "$task_tmp/backpressure.log" >&2
    wait "$backpressure_pid" || true
    backpressure_pid=''
    echo 'Producer did not reach the bounded backpressure point while Kafka was stopped' >&2
    exit 1
fi
"${compose[@]}" start kafka >/dev/null
if ! wait_for_kafka 25; then
    cat "$task_tmp/backpressure.log" >&2
    exit 1
fi
if ! wait "$backpressure_pid"; then
    cat "$task_tmp/backpressure.log" >&2
    backpressure_pid=''
    exit 1
fi
backpressure_pid=''
grep -qx 'PASS: producer resumed after broker recovery and delivered both queued records' \
    "$task_tmp/backpressure.log"
"$fixture_binary" verify-backpressure-probe \
    "localhost:$KAFKA_EXTERNAL_HOST_PORT" "producer-backpressure-fixture-${$}"

"${compose[@]}" stop kafka >/dev/null
sed "s/\"metrics_port\":9101/\"metrics_port\":$((port_base + 2))/" \
    "$backend_root/config/ingestion.json" >"$task_tmp/ingestion.json"
env KAFKA_BOOTSTRAP_SERVERS="localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    ARRAKIS_INGESTION_CONFIG="$task_tmp/ingestion.json" \
    ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$spool_path" \
    ARRAKIS_KAFKA_PRODUCER_MAX_MESSAGES=1 ARRAKIS_KAFKA_PRODUCER_MAX_KBYTES=1024 \
    ARRAKIS_KAFKA_PRODUCER_QUEUE_FULL_TIMEOUT_MS=1500 \
    "$market_ingestion" --fixture "$backend_root/tests/fixtures/finnhub_market_e2e.jsonl" \
    >"$task_tmp/ingestion-failure.log" 2>&1 &
ingestion_pid=$!
ingestion_failure_seen=0
reconnect_seen=0
for _ in $(seq 1 120); do
    if grep -q '"event":"kafka_publish_failed"' "$task_tmp/ingestion-failure.log" 2>/dev/null; then
        ingestion_failure_seen=1
    fi
    if grep -q '"retry_ms":' "$task_tmp/ingestion-failure.log" 2>/dev/null; then
        reconnect_seen=1
    fi
    if [[ "$ingestion_failure_seen" -eq 1 && "$reconnect_seen" -eq 1 ]]; then break; fi
    if ! kill -0 "$ingestion_pid" 2>/dev/null; then break; fi
    sleep 0.1
done
if [[ "$ingestion_failure_seen" -ne 1 || "$reconnect_seen" -ne 1 ]]; then
    cat "$task_tmp/ingestion-failure.log" >&2
    exit 1
fi
if grep -q '"error_code":"invalid_trade"' "$task_tmp/ingestion-failure.log"; then
    cat "$task_tmp/ingestion-failure.log" >&2
    echo 'Kafka publication failure was misclassified as malformed input' >&2
    exit 1
fi
if ! grep -q '"spooled_records":18' "$task_tmp/ingestion-failure.log"; then
    cat "$task_tmp/ingestion-failure.log" >&2
    echo 'failed Finnhub frame was not durably staged as one complete batch' >&2
    exit 1
fi
kill "$ingestion_pid" >/dev/null 2>&1 || true
wait "$ingestion_pid" >/dev/null 2>&1 || true
ingestion_pid=''
"$fixture_binary" capture-spool-manifest "localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    "$spool_path" "$task_tmp/spool-identities.tsv"
"${compose[@]}" start kafka >/dev/null
wait_for_kafka
env KAFKA_BOOTSTRAP_SERVERS="localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    ARRAKIS_INGESTION_CONFIG="$task_tmp/ingestion.json" \
    ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$spool_path" \
    "$market_ingestion" --fixture "$backend_root/tests/fixtures/finnhub_market_e2e.jsonl" \
    >"$task_tmp/ingestion-replay.log" 2>&1
grep -q '"event":"spool_replay_completed","records":18' "$task_tmp/ingestion-replay.log"
grep -q '"event_id"' "$task_tmp/ingestion-replay.log"
"$fixture_binary" assert-spool-replay "localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    "market-ingestion-spool-replay-${$}" \
    "$backend_root/tests/fixtures/finnhub_market_e2e.jsonl" \
    "$task_tmp/spool-identities.tsv" | tee "$task_tmp/spool-replay.log"
grep -qx 'PASS: 18 original spool IDs and payloads preserved; 18 identical-content fixture trades used distinct occurrence IDs' \
    "$task_tmp/spool-replay.log"
echo 'PASS: market ingestion preserves original spooled occurrence identities and payloads before fresh fixture publications'

echo 'PASS: new-group initialization, retention gaps, and producer backpressure recovery verified'
