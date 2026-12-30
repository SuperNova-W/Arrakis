#!/usr/bin/env bash
set -euo pipefail

command -v docker >/dev/null && docker info >/dev/null 2>&1 || exit 77
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd "$backend_root"
market_ingestion=${1:?market-ingestion binary is required}
market_fixture=${2:?market-stream-fixture binary is required}
bar_aggregator=${3:?bar-aggregator binary is required}
project="arrakis-ingestion-ack-boundary-${$}"
port_base=$((31000 + ($$ % 12000)))
output_root=${ARRAKIS_ACK_TEST_OUTPUT_DIR:-${TMPDIR:-/tmp}}
mkdir -p "$output_root"
task_tmp=$(mktemp -d "$output_root/arrakis-ack-boundary.XXXXXXXX")
ingestion_pid=''
bar_pid=''
spool_path="$task_tmp/spool"
compose=(docker compose --project-name "$project" --file "$backend_root/docker-compose.yml")

cleanup() {
    local status=$?
    for pid in "$ingestion_pid" "$bar_pid"; do
        if [[ -n "$pid" ]]; then
            kill -TERM "$pid" >/dev/null 2>&1 || true
            wait "$pid" >/dev/null 2>&1 || true
        fi
    done
    "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
    if [[ "$status" -ne 0 || "${ARRAKIS_KEEP_ACK_BOUNDARY_LOGS:-0}" == 1 ]]; then
        echo "Ingestion acknowledgement-boundary logs: $task_tmp" >&2
        if [[ "$status" -ne 0 ]]; then
            for log in "$task_tmp"/*.log; do
                [[ -f "$log" ]] || continue
                echo "--- $(basename "$log") ---" >&2
                tail -n 120 "$log" >&2 || true
            done
        fi
    else
        rm -rf "$task_tmp"
    fi
    exit "$status"
}
trap cleanup EXIT

export KAFKA_INTERNAL_HOST_PORT=$((port_base + 1))
export KAFKA_EXTERNAL_HOST_PORT=$port_base
export POSTGRES_HOST_PORT=$((port_base + 2))
export POSTGRES_PASSWORD=arrakis-ack-boundary-test-only
"${compose[@]}" up -d kafka kafka-init postgres postgres-migrations

wait_for() {
    local description=$1
    local command=$2
    for _ in $(seq 1 90); do
        for child in "$bar_pid" "$ingestion_pid"; do
            [[ -n "$child" ]] || continue
            if ! jobs -pr | grep -qx "$child"; then
                local child_status=0
                wait "$child" || child_status=$?
                echo "child process $child exited with status $child_status before $description" >&2
                for log in "$task_tmp/bar-aggregator.log" "$task_tmp/ingestion-first.log"; do
                    [[ -f "$log" ]] && tail -n 80 "$log" >&2 || true
                done
                return 1
            fi
        done
        if eval "$command"; then return 0; fi
        sleep 1
    done
    echo "Timed out waiting for $description" >&2
    return 1
}

wait_for 'Kafka topics' \
    "\${compose[*]} exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list 2>/dev/null | grep -qx market.raw.trades"
wait_for 'database migrations' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT to_regclass('public.market_aggregation_identity_ledger')\" 2>/dev/null | grep -qx market_aggregation_identity_ledger"

stream_id="$project"
consumer_group="$project-bar-v1"
sed -e "s/\"metrics_port\":9102/\"metrics_port\":$((port_base + 3))/" \
    -e "s/\"consumer_group\":\"bar-aggregator-v1\"/\"consumer_group\":\"$consumer_group\"/" \
    -e "s|\"universe_config\":\"etf_universe.json\"|\"universe_config\":\"$backend_root/config/etf_universe.json\"|" \
    "$backend_root/config/bar_aggregator.json" > "$task_tmp/bar.json"
env KAFKA_BOOTSTRAP_SERVERS="localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$POSTGRES_HOST_PORT" POSTGRES_DB=market_data \
    POSTGRES_USER=market_app POSTGRES_PASSWORD="$POSTGRES_PASSWORD" POSTGRES_SSLMODE=disable \
    ARRAKIS_BAR_CONFIG="$task_tmp/bar.json" ARRAKIS_BAR_AGGREGATION_MODE=hybrid \
    ARRAKIS_STREAM_INCARNATION="$stream_id" ARRAKIS_STREAM_INITIAL_OFFSET=0 \
    ARRAKIS_HYBRID_DEDUP_MODE=bloom_exact \
    ARRAKIS_BLOOM_EXPECTED_IDS_PER_SLICE=128 ARRAKIS_BLOOM_BITS_PER_ID=10 \
    ARRAKIS_BLOOM_ACTIVE_SLICES=15 ARRAKIS_BLOOM_SLICE_DURATION_MS=60000 \
    ARRAKIS_BLOOM_HASH_SEED=42 ARRAKIS_BLOOM_MAX_TOTAL_BYTES=1048576 \
    ARRAKIS_WATERMARK_POLICY=fixed_event_time_lag \
    ARRAKIS_STAGE_TRACE="$task_tmp/bar-trace.jsonl" ARRAKIS_TRACE_SOURCE=synthetic \
    "$bar_aggregator" > "$task_tmp/bar-aggregator.log" 2>&1 &
bar_pid=$!
wait_for 'hybrid aggregator metrics endpoint' \
    "curl -fsS 'http://127.0.0.1:$((port_base + 3))/metrics' >/dev/null 2>&1"

fixture_source="$backend_root/tests/fixtures/finnhub_market_e2e.jsonl"
fixture="$task_tmp/one-frame.jsonl"
head -n 1 "$fixture_source" > "$fixture"
expected_unique_records=18
ingestion_config="$task_tmp/ingestion.json"
sed "s/\"metrics_port\":9101/\"metrics_port\":$((port_base + 4))/" \
    "$backend_root/config/ingestion.json" > "$ingestion_config"
env KAFKA_BOOTSTRAP_SERVERS="localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    ARRAKIS_INGESTION_CONFIG="$ingestion_config" \
    ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$spool_path" \
    ARRAKIS_STAGE_TRACE="$task_tmp/ingestion-trace.jsonl" ARRAKIS_TRACE_SOURCE=synthetic \
    ARRAKIS_TEST_FAILPOINT_AFTER_KAFKA_FLUSH_BEFORE_SPOOL_ACK=1 \
    ARRAKIS_TEST_FAILPOINT_SPOOL_SEQUENCE=18 \
    ARRAKIS_TEST_FAILPOINT_RELEASE_FILE="$task_tmp/release-failpoint" \
    "$market_ingestion" --fixture "$fixture" > "$task_tmp/ingestion-first.log" 2>&1 &
ingestion_pid=$!
wait_for 'nonempty acknowledged flush pause before spool ack' \
    "grep -q '^ARRAKIS_TEST_FAILPOINT_READY after_kafka_flush_before_spool_ack last_sequence=18 ' '$task_tmp/ingestion-first.log'"
kill -KILL "$ingestion_pid"
set +e
wait "$ingestion_pid" >/dev/null 2>&1
ingestion_kill_status=$?
set -e
test "$ingestion_kill_status" -eq 137
ingestion_pid=''
printf 'SIGKILL wait status: %s\n' "$ingestion_kill_status" > "$task_tmp/ingestion-kill-status.txt"

"$market_fixture" capture-spool-manifest "localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    "$spool_path" "$task_tmp/pending.tsv" > "$task_tmp/spool-manifest.log" 2>&1
replay_count=$(wc -l < "$task_tmp/pending.tsv" | tr -d ' ')
test "$replay_count" -gt 0
test "$replay_count" -le "$expected_unique_records"
: > "$task_tmp/empty.jsonl"
env KAFKA_BOOTSTRAP_SERVERS="localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    ARRAKIS_INGESTION_CONFIG="$ingestion_config" \
    ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$spool_path" \
    "$market_ingestion" --fixture "$task_tmp/empty.jsonl" > "$task_tmp/ingestion-restart.log" 2>&1
grep -q "\"event\":\"spool_replay_completed\",\"records\":$replay_count" "$task_tmp/ingestion-restart.log"

"$market_fixture" assert-ingestion-ack-replay "localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    "$project-raw-audit" "$expected_unique_records" "$task_tmp/pending.tsv" | tee "$task_tmp/physical-replay.log"
grep -qx "PASS: physical_records=$((expected_unique_records + replay_count)) replayed_occurrences=$replay_count idempotent_business_effects=$expected_unique_records" \
    "$task_tmp/physical-replay.log"

query="SELECT COUNT(*) FROM market_aggregation_identity_ledger WHERE stream_id='arrakis-bar-aggregator-v2:$stream_id' AND consumer_group='$consumer_group' AND input_topic='market.raw.trades'"
wait_for '18 unique durable downstream business contributions after replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$query\" 2>/dev/null | grep -qx $expected_unique_records"
"${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$query" > "$task_tmp/ledger-after-replay.txt"

# A separate synthetic future event-time batch advances the heuristic watermark
# past the target bar end so the fixture's bars reach durable storage.
progress_fixture="$task_tmp/progress.jsonl"
sed 's/1703791801000/1703792106000/g' "$fixture" > "$progress_fixture"
env KAFKA_BOOTSTRAP_SERVERS="localhost:$KAFKA_EXTERNAL_HOST_PORT" \
    ARRAKIS_INGESTION_CONFIG="$ingestion_config" \
    ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$spool_path" \
    "$market_ingestion" --fixture "$progress_fixture" > "$task_tmp/ingestion-progress.log" 2>&1

wait_for '36 unique durable downstream business contributions including watermark progress' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$query\" 2>/dev/null | grep -qx 36"
"${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$query" > "$task_tmp/ledger-after-progress.txt"
bar_query="SELECT COUNT(*)::text || '|' || SUM(trade_count)::text || '|' || ROUND(SUM(volume)::numeric, 0)::text FROM etf_bars_5m WHERE bar_start='2023-12-28T19:30:00Z'::timestamptz"
wait_for '18 finalized bars with 18 constituents and total volume 1,953' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$bar_query\" 2>/dev/null | grep -qx '18|18|1953'"
"${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$bar_query" > "$task_tmp/target-bars-summary.txt"
metrics=$(curl -fsS "http://127.0.0.1:$((port_base + 3))/metrics")
printf '%s\n' "$metrics" > "$task_tmp/bar-metrics.prom"
for invariant in bar_constituent_count bar_constituent_identity bar_receive_bounds; do
    grep -qx "arrakis_correctness_checked_total{invariant=\"$invariant\"} $((expected_unique_records * 2))" <<<"$metrics"
    grep -qx "arrakis_correctness_audit_available{invariant=\"$invariant\"} 1" <<<"$metrics"
done
if grep -Eq '^arrakis_correctness_violations_total\{.*\} [1-9][0-9]*([.][0-9]+)?$' <<<"$metrics"; then
    echo 'hybrid correctness audit recorded a violation' >&2
    exit 1
fi
echo 'PASS: Kafka acknowledged output was physically replayed with identical IDs/payloads after SIGKILL; hybrid PostgreSQL ledger and finalized bars retained one contribution per occurrence.'
