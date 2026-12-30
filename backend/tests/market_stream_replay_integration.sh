#!/usr/bin/env bash
set -euo pipefail

command -v docker >/dev/null && docker info >/dev/null 2>&1 || exit 77
command -v jq >/dev/null || { echo 'jq is required for JSON config patching' >&2; exit 77; }
backend_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
aggregator_binary=${1:?bar-aggregator binary is required}
feature_binary=${2:?feature-engine binary is required}
fixture_binary=${3:?market-stream-fixture binary is required}
project="arrakis-replay-${$}"
port_base=$((20000 + ($$ % 20000)))
kafka_internal_port=$port_base
kafka_external_port=$((port_base + 1))
postgres_port=$((port_base + 2))
bar_metrics_port=$((port_base + 3))
feature_metrics_port=$((port_base + 4))
task_tmp=$(mktemp -d)
aggregator_pid=''
feature_pid=''
rebalance_probe_pid=''
compose=(docker compose --project-name "$project" --file "$backend_root/docker-compose.yml")

cleanup() {
    if [ -n "$rebalance_probe_pid" ]; then kill -TERM "$rebalance_probe_pid" 2>/dev/null || true; wait "$rebalance_probe_pid" 2>/dev/null || true; fi
    if [ -n "$feature_pid" ]; then kill -TERM "$feature_pid" 2>/dev/null || true; wait "$feature_pid" 2>/dev/null || true; fi
    if [ -n "$aggregator_pid" ]; then kill -TERM "$aggregator_pid" 2>/dev/null || true; wait "$aggregator_pid" 2>/dev/null || true; fi
    "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
    if [ "${ARRAKIS_KEEP_REPLAY_LOGS:-0}" = 1 ]; then
        echo "Replay integration logs: $task_tmp" >&2
    else
        rm -rf "$task_tmp"
    fi
}
trap cleanup EXIT

export KAFKA_INTERNAL_HOST_PORT=$kafka_internal_port
export KAFKA_EXTERNAL_HOST_PORT=$kafka_external_port
export POSTGRES_HOST_PORT=$postgres_port
export POSTGRES_PASSWORD=arrakis-replay-test-only
"${compose[@]}" up -d kafka kafka-init postgres postgres-migrations

wait_for() {
    local description=$1
    local command=$2
    for _ in $(seq 1 60); do
        if eval "$command"; then return 0; fi
        sleep 1
    done
    echo "Timed out waiting for $description" >&2
    return 1
}

bar_window_snapshot() {
    local base_time_ms=$1
    local query
    query="SELECT concat_ws('|', bar_kind, symbol, offset_ms, open, high, low, close, volume, trade_count, first_offset_ms, last_offset_ms, source) FROM (\
        SELECT '1m'::text AS bar_kind, symbol,\
               (EXTRACT(EPOCH FROM bar_start) * 1000)::bigint - $base_time_ms AS offset_ms,\
               open, high, low, close, volume, trade_count,\
               (EXTRACT(EPOCH FROM first_trade_timestamp) * 1000)::bigint - $base_time_ms AS first_offset_ms,\
               (EXTRACT(EPOCH FROM last_trade_timestamp) * 1000)::bigint - $base_time_ms AS last_offset_ms, source\
        FROM etf_bars_1m\
        WHERE bar_start >= to_timestamp($base_time_ms::double precision / 1000.0)\
          AND bar_start < to_timestamp(($base_time_ms::double precision / 1000.0) + 300)\
        UNION ALL\
        SELECT '5m'::text AS bar_kind, symbol,\
               (EXTRACT(EPOCH FROM bar_start) * 1000)::bigint - $base_time_ms AS offset_ms,\
               open, high, low, close, volume, trade_count,\
               (EXTRACT(EPOCH FROM first_trade_timestamp) * 1000)::bigint - $base_time_ms AS first_offset_ms,\
               (EXTRACT(EPOCH FROM last_trade_timestamp) * 1000)::bigint - $base_time_ms AS last_offset_ms, source\
        FROM etf_bars_5m\
        WHERE bar_start >= to_timestamp($base_time_ms::double precision / 1000.0)\
          AND bar_start < to_timestamp(($base_time_ms::double precision / 1000.0) + 300)\
    ) AS bars ORDER BY bar_kind, symbol, offset_ms"
    "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$query"
}

all_bar_tables_snapshot() {
    local query
    query="SELECT concat_ws('|', bar_kind, bar_id, symbol, bar_start, bar_end, open, high, low, close, volume, trade_count, first_trade_timestamp, last_trade_timestamp, source) FROM (\
        SELECT '1m'::text AS bar_kind, bar_id, symbol, bar_start, bar_end, open, high, low, close, volume, trade_count, first_trade_timestamp, last_trade_timestamp, source\
        FROM etf_bars_1m\
        UNION ALL\
        SELECT '5m'::text AS bar_kind, bar_id, symbol, bar_start, bar_end, open, high, low, close, volume, trade_count, first_trade_timestamp, last_trade_timestamp, source\
        FROM etf_bars_5m\
    ) AS bars ORDER BY bar_kind, symbol, bar_start"
    "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$query"
}

stop_aggregator() {
    if [ -n "$aggregator_pid" ]; then
        kill -TERM "$aggregator_pid" 2>/dev/null || true
        for _ in $(seq 1 10); do
            if ! kill -0 "$aggregator_pid" 2>/dev/null; then break; fi
            sleep 0.5
        done
        if kill -0 "$aggregator_pid" 2>/dev/null; then
            kill -KILL "$aggregator_pid" 2>/dev/null || true
        fi
        wait "$aggregator_pid" 2>/dev/null || true
        aggregator_pid=''
    fi
}

start_aggregator() {
    local log_name=$1
    local failpoint=${2:-}
    local bar_start_ms=${3:-}
    local db_failpoint=${4:-}
    local db_bar_start_ms=${5:-}
    local pause_failpoint=${6:-}
    local pause_bar_start_ms=${7:-}
    local pause_release_file=${8:-}
    local db_release_file=${9:-}
    local bar_config=${10:-$task_tmp/bar.json}
    ARRAKIS_TEST_FAILPOINT="$failpoint" ARRAKIS_TEST_FAILPOINT_BAR_START_MS="$bar_start_ms" \
    ARRAKIS_TEST_DB_FAILPOINT="$db_failpoint" \
    ARRAKIS_TEST_DB_FAILPOINT_BAR_START_MS="$db_bar_start_ms" \
    ARRAKIS_TEST_DB_FAILPOINT_RELEASE_FILE="$db_release_file" \
    ARRAKIS_TEST_TRACE_OFFSETS="${ARRAKIS_TEST_TRACE_OFFSETS:-0}" \
    ARRAKIS_TEST_PAUSE_FAILPOINT="$pause_failpoint" \
    ARRAKIS_TEST_PAUSE_FAILPOINT_BAR_START_MS="$pause_bar_start_ms" \
    ARRAKIS_TEST_PAUSE_RELEASE_FILE="$pause_release_file" \
    KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
    POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
    POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
    ARRAKIS_BAR_CONFIG="$bar_config" "$aggregator_binary" > "$task_tmp/$log_name" 2>&1 &
    aggregator_pid=$!
}

expect_failpoint_exit() {
    local expected_status=${1:-86}
    local expected_pid=$aggregator_pid
    for _ in $(seq 1 60); do
        if ! kill -0 "$expected_pid" 2>/dev/null; then break; fi
        sleep 1
    done
    if kill -0 "$expected_pid" 2>/dev/null; then
        echo 'bar-aggregator did not reach the requested crash failpoint' >&2
        return 1
    fi
    local exit_status=0
    wait "$expected_pid" || exit_status=$?
    aggregator_pid=''
    if [ "$exit_status" -ne "$expected_status" ]; then
        echo "bar-aggregator exited with $exit_status instead of failpoint status $expected_status" >&2
        return 1
    fi
}

expect_runtime_failure() {
    local description=${1:-runtime failure}
    local expected_pid=$aggregator_pid
    for _ in $(seq 1 90); do
        if ! kill -0 "$expected_pid" 2>/dev/null; then break; fi
        sleep 1
    done
    if kill -0 "$expected_pid" 2>/dev/null; then
        echo "bar-aggregator did not exit after $description" >&2
        return 1
    fi
    local exit_status=0
    wait "$expected_pid" || exit_status=$?
    aggregator_pid=''
    if [ "$exit_status" -eq 0 ] || [ "$exit_status" -eq 86 ]; then
        echo "bar-aggregator exited with $exit_status instead of a runtime failure" >&2
        return 1
    fi
}

expect_feature_runtime_failure() {
    local description=${1:-feature-engine runtime failure}
    local expected_pid=$feature_pid
    for _ in $(seq 1 90); do
        if ! kill -0 "$expected_pid" 2>/dev/null; then break; fi
        sleep 1
    done
    if kill -0 "$expected_pid" 2>/dev/null; then
        echo "feature-engine did not exit after $description" >&2
        return 1
    fi
    local exit_status=0
    wait "$expected_pid" || exit_status=$?
    feature_pid=''
    if [ "$exit_status" -eq 0 ]; then
        echo "feature-engine exited successfully instead of failing after $description" >&2
        return 1
    fi
}

wait_for 'Kafka topics' \
    "\${compose[*]} exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list 2>/dev/null | grep -qx market.bars.5m"
wait_for '72-hour raw trade retention configuration' \
    "\${compose[*]} exec -T kafka kafka-configs.sh --bootstrap-server kafka:9092 --entity-type topics --entity-name market.raw.trades --describe 2>/dev/null | grep -q 'retention.ms=259200000'"
wait_for 'PostgreSQL migration' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"SELECT to_regclass('public.feature_engine_processed_bars')\" 2>/dev/null | grep -qx feature_engine_processed_bars"
"${compose[@]}" exec -T postgres psql -U market_app -d market_data -v ON_ERROR_STOP=1 -c \
    "INSERT INTO feature_engine_processed_bars(event_id,symbol,event_time) VALUES('expired-feature-marker-fixture','XLK',NOW()-INTERVAL '31 days')"

# The local replay adapter parses each captured frame once, preserving receive
# order and emitting indexed TradeEvents without duplicating a multi-trade frame.
capture_path="$task_tmp/parser-smoke.arrcap"
capture_session=parser-smoke-session
capture_speed=1000000
"$fixture_binary" pack-capture "localhost:$kafka_external_port" \
    "$backend_root/tests/fixtures/capture_replay_two_trade_frames.jsonl" "$capture_path" synthetic "$capture_session"
"$fixture_binary" publish-capture "localhost:$kafka_external_port" "$capture_path" "$capture_speed" \
    market.capture.replay.fixture
"$fixture_binary" assert-capture-occurrences "localhost:$kafka_external_port" \
    "arrakis-capture-inspector-$project" "$capture_session" "$capture_speed" "$capture_path"

jq --argjson port "$bar_metrics_port" '.metrics_port = $port' \
    "$backend_root/config/bar_aggregator.json" > "$task_tmp/bar.json"
cp "$backend_root/config/etf_universe.json" "$task_tmp/etf_universe.json"
jq --argjson port "$feature_metrics_port" \
    '.metrics_port = $port | .context_wait_timeout_seconds = 30' \
    "$backend_root/config/feature_engine.json" > "$task_tmp/feature.json"
if ! jq -e --argjson port "$bar_metrics_port" '.metrics_port == $port' "$task_tmp/bar.json" >/dev/null ||
   ! jq -e --argjson port "$feature_metrics_port" '.metrics_port == $port' "$task_tmp/feature.json" >/dev/null; then
    echo 'integration config did not receive its dynamically allocated metrics ports' >&2
    exit 1
fi
jq '.maximum_processed_bar_ids = 1' "$task_tmp/feature.json" > "$task_tmp/feature-capacity.json"
jq '.maximum_seen_event_ids = 1' "$task_tmp/feature.json" > "$task_tmp/feature-seen-capacity.json"
if ! jq -e '.maximum_processed_bar_ids == 1' "$task_tmp/feature-capacity.json" >/dev/null ||
   ! jq -e '.maximum_seen_event_ids == 1' "$task_tmp/feature-seen-capacity.json" >/dev/null; then
    echo 'integration capacity config preflight failed' >&2
    exit 1
fi

KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_BAR_CONFIG="$task_tmp/bar.json" "$aggregator_binary" > "$task_tmp/bar.log" 2>&1 &
aggregator_pid=$!
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_FEATURE_CONFIG="$task_tmp/feature-capacity.json" "$feature_binary" > "$task_tmp/feature.log" 2>&1 &
feature_pid=$!

# Force the aggregator deduplication-state bound with a one-entry test
# configuration. It must stop before accepting the next unique trade or
# committing past the first held bar. A later fixture forces both feature ID
# caches to capacity and verifies restart replay after raising their bounds.
capacity_base_time=1893452400000
capacity_config="$task_tmp/bar-capacity.json"
jq '.maximum_deduplication_entries = 1' "$task_tmp/bar.json" > "$capacity_config"
if ! jq -e '.maximum_deduplication_entries == 1' "$capacity_config" >/dev/null; then
    echo 'deduplication capacity config preflight failed' >&2
    exit 1
fi
stop_aggregator
start_aggregator 'bar-dedup-capacity-fail.log' '' '' '' '' '' '' '' '' "$capacity_config"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$capacity_base_time"
expect_runtime_failure 'deduplication cache capacity exhaustion'
if ! grep -q 'trade deduplication cache reached its configured capacity' \
    "$task_tmp/bar-dedup-capacity-fail.log"; then
    cat "$task_tmp/bar-dedup-capacity-fail.log" >&2
    echo 'bar-aggregator did not report its deduplication capacity failure' >&2
    exit 1
fi
capacity_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$capacity_base_time'"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
    "$capacity_bar_query" 2>/dev/null | grep -qx 0; then
    echo 'bar-aggregator published bars after reaching its deduplication capacity' >&2
    exit 1
fi
jq '.maximum_deduplication_entries = 1000000' \
    "$capacity_config" > "$task_tmp/bar-capacity-recovered.json"
start_aggregator 'bar-dedup-capacity-recovered.log' '' '' '' '' '' '' '' '' \
    "$task_tmp/bar-capacity-recovered.json"
capacity_marker_time=$((capacity_base_time + 300000))
capacity_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp($capacity_marker_time::double precision/1000.0)"
expect_feature_runtime_failure 'processed-bar ID cache capacity exhaustion'
if ! grep -q 'processed-bar ID cache reached its configured capacity' "$task_tmp/feature.log"; then
    cat "$task_tmp/feature.log" >&2
    echo 'feature-engine did not report its processed-bar ID cache capacity failure' >&2
    exit 1
fi
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
    "$capacity_marker_query" 2>/dev/null | grep -qx 0; then
    echo 'feature-engine marked source bars processed after reaching its cache capacity' >&2
    exit 1
fi
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
    "SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_id='expired-feature-marker-fixture'" \
    2>/dev/null | grep -qx 0; then
    echo 'feature-engine startup did not prune an expired processed-bar marker' >&2
    exit 1
fi
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_FEATURE_CONFIG="$task_tmp/feature-seen-capacity.json" "$feature_binary" > "$task_tmp/feature-seen-capacity.log" 2>&1 &
feature_pid=$!
expect_feature_runtime_failure 'in-flight deduplication cache capacity exhaustion'
if ! grep -q 'feature seen-event ID cache reached its configured capacity' \
    "$task_tmp/feature-seen-capacity.log"; then
    cat "$task_tmp/feature-seen-capacity.log" >&2
    echo 'feature-engine did not report its in-flight deduplication capacity failure' >&2
    exit 1
fi
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
    "$capacity_marker_query" 2>/dev/null | grep -qx 0; then
    echo 'feature-engine marked source bars processed after in-flight cache exhaustion' >&2
    exit 1
fi
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_FEATURE_CONFIG="$task_tmp/feature.json" "$feature_binary" > "$task_tmp/feature-capacity-recovered.log" 2>&1 &
feature_pid=$!
wait_for 'all bars replayed after raising deduplication capacity' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$capacity_bar_query\" 2>/dev/null | grep -qx 18"
wait_for 'all feature checkpoints replayed after raising deduplication capacity' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$capacity_marker_query\" 2>/dev/null | grep -qx 18"

"$fixture_binary" publish-trades-with-carry "localhost:$kafka_external_port" 1893456000000
bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:1893456000000'"
wait_for '18 persisted 5-minute bars' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$bar_query\" 2>/dev/null | grep -qx 18"
marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(1893456300)"
wait_for '18 durably processed feature inputs' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$marker_query\" 2>/dev/null | grep -qx 18"
clean_bar_snapshot="$task_tmp/clean-ingestion-bars.txt"
bar_window_snapshot 1893456000000 > "$clean_bar_snapshot"
if [ "$(wc -l < "$clean_bar_snapshot" | tr -d '[:space:]')" -ne 108 ]; then
    echo 'clean-ingestion snapshot did not contain all 90 one-minute and 18 five-minute bars' >&2
    exit 1
fi
wait_for 'bar-aggregator lag estimate' \
    "curl -fsS http://127.0.0.1:$bar_metrics_port/metrics 2>/dev/null | grep -qx 'kafka_consumer_lag_available 1'"
wait_for 'feature-engine lag estimate' \
    "curl -fsS http://127.0.0.1:$feature_metrics_port/metrics 2>/dev/null | grep -qx 'kafka_consumer_lag_available 1'"
wait_for 'aggregator processing histogram' \
    "curl -fsS http://127.0.0.1:$bar_metrics_port/metrics 2>/dev/null | grep -q '^bar_aggregator_processing_seconds_count [1-9]'"
wait_for 'feature-engine processing histogram' \
    "curl -fsS http://127.0.0.1:$feature_metrics_port/metrics 2>/dev/null | grep -q '^feature_engine_processing_seconds_count [1-9]'"
wait_for 'feature source-to-checkpoint latency histogram' \
    "curl -fsS http://127.0.0.1:$feature_metrics_port/metrics 2>/dev/null | grep -q '^feature_source_last_receive_to_checkpoint_seconds_count [1-9]'"

kill -TERM "$feature_pid"
wait "$feature_pid"
feature_pid=''
sleep 1
"$fixture_binary" republish-bars "localhost:$kafka_external_port"
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_FEATURE_CONFIG="$task_tmp/feature.json" "$feature_binary" > "$task_tmp/feature-restarted.log" 2>&1 &
feature_pid=$!
wait_for 'duplicate replay recognition after restart' \
    "curl -fsS http://127.0.0.1:$feature_metrics_port/metrics 2>/dev/null | grep -qx 'feature_duplicate_bars_total 18'"

# Break the database boundary while new trades are being finalized. The
# aggregator must stop with those input offsets uncommitted; after PostgreSQL
# returns, a fresh process replays the held trades and persists the same bars.
"${compose[@]}" stop postgres
recovery_base_time=1893456600000
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$recovery_base_time"
for _ in $(seq 1 60); do
    if ! kill -0 "$aggregator_pid" 2>/dev/null; then break; fi
    sleep 1
done
if kill -0 "$aggregator_pid" 2>/dev/null; then
    echo 'bar-aggregator did not stop after bounded PostgreSQL retries' >&2
    exit 1
fi
if wait "$aggregator_pid"; then
    echo 'bar-aggregator unexpectedly succeeded while PostgreSQL was stopped' >&2
    exit 1
fi
aggregator_pid=''
"${compose[@]}" start postgres >/dev/null
wait_for 'PostgreSQL recovery' \
    "\${compose[*]} exec -T postgres pg_isready -U market_app -d market_data >/dev/null 2>&1"
# Compose restarts both stateful services after PostgreSQL returns. Recreate
# that supervisor behavior explicitly in this binary-level integration test.
if [ -n "$feature_pid" ]; then
    kill -TERM "$feature_pid" 2>/dev/null || true
    wait "$feature_pid" 2>/dev/null || true
    feature_pid=''
fi
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_BAR_CONFIG="$task_tmp/bar.json" "$aggregator_binary" > "$task_tmp/bar-recovered.log" 2>&1 &
aggregator_pid=$!
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_FEATURE_CONFIG="$task_tmp/feature.json" "$feature_binary" > "$task_tmp/feature-recovered.log" 2>&1 &
feature_pid=$!
recovery_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$recovery_base_time'"
wait_for '18 bars persisted after PostgreSQL recovery and Kafka replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$recovery_bar_query\" 2>/dev/null | grep -qx 18"
recovery_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(1893456900)"
wait_for '18 feature inputs processed after PostgreSQL recovery' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$recovery_marker_query\" 2>/dev/null | grep -qx 18"

# A DLQ publish must be acknowledged before the malformed source offset can be
# committed. Crash after that acknowledgement, then restart the same consumer
# group and require the source record to replay with the same deterministic
# DLQ event ID and original source coordinates.
stop_aggregator
"$fixture_binary" publish-malformed "localhost:$kafka_external_port"
start_aggregator 'bar-dlq-publish-before-commit.log' after_dead_letter_publish_before_source_commit
expect_failpoint_exit 86
if ! grep -qx 'ARRAKIS_TEST_FAILPOINT after_dead_letter_publish_before_source_commit' \
    "$task_tmp/bar-dlq-publish-before-commit.log"; then
    cat "$task_tmp/bar-dlq-publish-before-commit.log" >&2
    echo 'bar-aggregator did not crash after durable DLQ publication' >&2
    exit 1
fi
start_aggregator 'bar-dlq-replay.log'
"$fixture_binary" assert-dead-letter-replay "localhost:$kafka_external_port" \
    "arrakis-dlq-replay-inspector-$project"

"$fixture_binary" publish-malformed "localhost:$kafka_external_port"
"$fixture_binary" assert-dead-letter "localhost:$kafka_external_port" "arrakis-dlq-inspector-$project"
"$fixture_binary" publish-unsupported-symbol "localhost:$kafka_external_port"
"$fixture_binary" assert-dead-letter "localhost:$kafka_external_port" \
    "arrakis-unsupported-symbol-inspector-$project" "NOT_AN_ETF" "unsupported_symbol"
"$fixture_binary" publish-oversized-trade-id "localhost:$kafka_external_port"
"$fixture_binary" assert-dead-letter "localhost:$kafka_external_port" \
    "arrakis-oversized-id-inspector-$project" "integration-oversized-id" "invalid_trade_event"

# Exercise event-time ordering before the broker restart case. For every
# configured symbol, an event at +58s arrives after +61s but before the
# watermark finalizes the +0..60s minute. Its volume and high/close must be
# reflected in the stored five-minute bar. A second +58s trade after the
# +310s watermark must instead reach the dedicated source-aware late stream.
ordering_base_time=1893457200000
"$fixture_binary" publish-ordering-trades "localhost:$kafka_external_port" "$ordering_base_time"
ordering_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$ordering_base_time' AND symbol='XLK' AND open=100 AND high=104 AND low=100 AND close=104 AND volume=6 AND trade_count=6"
wait_for 'XLK bar includes the out-of-order trade inside the lateness window' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$ordering_bar_query\" 2>/dev/null | grep -qx 1"
ordering_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(1893457500)"
wait_for 'feature engine processes the ordering fixture bars' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$ordering_marker_query\" 2>/dev/null | grep -qx 18"
"$fixture_binary" assert-late-trades "localhost:$kafka_external_port" "arrakis-late-inspector-$project"

# Exercise durable intent-before-publication and acknowledged-publication-before-offset
# crash windows independently.
stop_aggregator
# Keep this crash/replay exercise chronological: it advances the durable
# finalized frontier before the subsequent broker and database recovery cases.
late_replay_base_time=1893457500000
ARRAKIS_TEST_TRACE_OFFSETS=1 start_aggregator 'bar-late-intent-before-publish.log' after_late_intent_commit_before_publish
"$fixture_binary" publish-single-late "localhost:$kafka_external_port" "$late_replay_base_time"
expect_failpoint_exit 86
if ! grep -qx 'ARRAKIS_TEST_FAILPOINT after_late_intent_commit_before_publish' \
    "$task_tmp/bar-late-intent-before-publish.log"; then
    cat "$task_tmp/bar-late-intent-before-publish.log" >&2
    echo 'bar-aggregator did not crash after durable late-intent commit' >&2
    exit 1
fi
ARRAKIS_TEST_TRACE_OFFSETS=1 start_aggregator 'bar-late-intent-replay.log'
"$fixture_binary" assert-late-replay "localhost:$kafka_external_port" \
    "arrakis-late-intent-inspector-$project" "late-replay:event:$late_replay_base_time"

stop_aggregator
late_publish_base_time=1893457800000
ARRAKIS_TEST_TRACE_OFFSETS=1 start_aggregator 'bar-late-publish-before-commit.log' after_late_publish_before_source_commit
"$fixture_binary" publish-single-late "localhost:$kafka_external_port" "$late_publish_base_time"
expect_failpoint_exit 86
if ! grep -qx 'ARRAKIS_TEST_FAILPOINT after_late_publish_before_source_commit' \
    "$task_tmp/bar-late-publish-before-commit.log"; then
    cat "$task_tmp/bar-late-publish-before-commit.log" >&2
    echo 'bar-aggregator did not crash after late side-output acknowledgement' >&2
    exit 1
fi
ARRAKIS_TEST_TRACE_OFFSETS=1 start_aggregator 'bar-late-replay.log'
"$fixture_binary" assert-late-replay "localhost:$kafka_external_port" \
    "arrakis-late-replay-inspector-$project" "late-replay:event:$late_publish_base_time"

# Stop and restart the broker while both stateful consumers remain alive. They
# must tolerate transient transport errors, reconnect in place, and process a
# fresh bar/checkpoint window without Compose or the test restarting them.
broker_recovery_base_time=1893458400000
if ! kill -0 "$aggregator_pid" 2>/dev/null || ! kill -0 "$feature_pid" 2>/dev/null; then
    echo 'stateful consumers exited before the in-place broker restart test' >&2
    exit 1
fi
"${compose[@]}" stop kafka >/dev/null
sleep 4
if ! kill -0 "$aggregator_pid" 2>/dev/null || ! kill -0 "$feature_pid" 2>/dev/null; then
    echo 'a stateful consumer exited while Kafka was unavailable' >&2
    exit 1
fi
wait_for 'bar-aggregator transient Kafka poll-error metric' \
    "curl -fsS http://127.0.0.1:$bar_metrics_port/metrics 2>/dev/null | grep -Eq '^kafka_consumer_transient_errors_total [1-9][0-9]*$'"
wait_for 'feature-engine transient Kafka poll-error metric' \
    "curl -fsS http://127.0.0.1:$feature_metrics_port/metrics 2>/dev/null | grep -Eq '^kafka_consumer_transient_errors_total [1-9][0-9]*$'"
"${compose[@]}" start kafka >/dev/null
wait_for 'Kafka broker after restart' \
    "\${compose[*]} exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list >/dev/null 2>&1"
wait_for 'topics after Kafka restart' \
    "\${compose[*]} exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list 2>/dev/null | grep -qx market.bars.5m"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$broker_recovery_base_time"
broker_recovery_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$broker_recovery_base_time'"
wait_for '18 bars persisted after Kafka restart' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$broker_recovery_bar_query\" 2>/dev/null | grep -qx 18"
broker_recovery_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(1893458700)"
wait_for '18 feature inputs processed after Kafka restart' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$broker_recovery_marker_query\" 2>/dev/null | grep -qx 18"
if ! kill -0 "$aggregator_pid" 2>/dev/null || ! kill -0 "$feature_pid" 2>/dev/null; then
    echo 'a stateful consumer exited instead of recovering in place after Kafka restart' >&2
    exit 1
fi

# Add a temporary second member to the aggregator group, then publish while
# ownership is split. The probe consumes its assigned records but never commits
# them; after it leaves, the original aggregator must replay/finish the held
# bars and persist the complete symbol window.
rebalance_probe_log="$task_tmp/rebalance-probe.log"
"$fixture_binary" rebalance-probe "localhost:$kafka_external_port" bar-aggregator-v1 6 > "$rebalance_probe_log" 2>&1 &
rebalance_probe_pid=$!
wait_for 'temporary aggregator-group assignment' \
    "grep -qx 'REBALANCE_PROBE_READY' '$rebalance_probe_log'"
if ! kill -0 "$aggregator_pid" 2>/dev/null; then
    echo 'bar-aggregator exited while a second consumer joined its group' >&2
    exit 1
fi
rebalance_recovery_base_time=1893459000000
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$rebalance_recovery_base_time"
if ! wait "$rebalance_probe_pid"; then
    rebalance_probe_pid=''
    cat "$rebalance_probe_log" >&2
    echo 'temporary aggregator-group member failed' >&2
    exit 1
fi
rebalance_probe_pid=''
if ! grep -Eq '^PASS: temporary group member left without committing; records consumed=[1-9][0-9]*$' "$rebalance_probe_log"; then
    cat "$rebalance_probe_log" >&2
    echo 'rebalance probe did not consume any test records before leaving' >&2
    exit 1
fi
sleep 1
rebalance_recovery_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$rebalance_recovery_base_time'"
wait_for '18 bars persisted after consumer-group reassignment' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$rebalance_recovery_bar_query\" 2>/dev/null | grep -qx 18"
rebalance_recovery_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp($((rebalance_recovery_base_time / 1000 + 300)))"
wait_for '18 feature inputs processed after consumer-group reassignment' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$rebalance_recovery_marker_query\" 2>/dev/null | grep -qx 18"
if ! kill -0 "$aggregator_pid" 2>/dev/null; then
    echo 'bar-aggregator exited while processing after consumer-group reassignment' >&2
    exit 1
fi

# Exercise offset acknowledgements across an actual assignment change: a
# revoked partition must not advance locally, while a currently owned record
# advances the frontier only after the synchronous broker commit succeeds.
"$fixture_binary" rebalance-commit-probe "localhost:$kafka_external_port" "commit-rebalance-test-${$}"

# Crash after PostgreSQL has persisted the selected five-minute window but
# before Kafka publication. The row must exist while no corresponding feature
# input is visible; restart then replays the uncommitted trades and completes it.
persist_failpoint_base_time=1893459600000
stop_aggregator
start_aggregator 'bar-after-persist-failpoint.log' after_bar_persist_before_publish "$persist_failpoint_base_time"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$persist_failpoint_base_time"
expect_failpoint_exit
if ! grep -qx 'ARRAKIS_TEST_FAILPOINT after_bar_persist_before_publish' "$task_tmp/bar-after-persist-failpoint.log"; then
    cat "$task_tmp/bar-after-persist-failpoint.log" >&2
    echo 'bar-aggregator did not stop at the persist-before-publish boundary' >&2
    exit 1
fi
persist_failpoint_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$persist_failpoint_base_time'"
wait_for 'persisted bar present before the injected publication crash' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$persist_failpoint_bar_query\" 2>/dev/null | grep -Eq '^[1-9][0-9]*$'"
persist_failpoint_outbox_query="SELECT COUNT(*) FROM market_bar_outbox WHERE event_id LIKE '%:5m:$persist_failpoint_base_time' AND published_at IS NULL"
wait_for 'unpublished bars retained in the transactional outbox' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$persist_failpoint_outbox_query\" 2>/dev/null | grep -Eq '^[1-9][0-9]*$'"
persist_failpoint_trade_ids_query="SELECT COUNT(*) FROM market_processed_trade_events WHERE event_time >= to_timestamp($persist_failpoint_base_time::double precision/1000.0) AND event_time < to_timestamp(($persist_failpoint_base_time::double precision/1000.0)+300)"
wait_for 'finalized trade IDs stored with their bars' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$persist_failpoint_trade_ids_query\" 2>/dev/null | grep -Eq '^[1-9][0-9]*$'"
persist_failpoint_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp($((persist_failpoint_base_time / 1000 + 300)))"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$persist_failpoint_marker_query" 2>/dev/null | grep -qx 0; then
    echo 'feature engine observed target-window output before the persist-before-publish crash' >&2
    exit 1
fi
start_aggregator 'bar-after-persist-recovered.log'
persist_recovery_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$persist_failpoint_base_time'"
wait_for 'all 18 bars recovered after persist-before-publish crash' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$persist_recovery_bar_query\" 2>/dev/null | grep -qx 18"
persist_recovery_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp($((persist_failpoint_base_time / 1000 + 300)))"
wait_for 'all feature inputs recovered after persist-before-publish crash' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$persist_recovery_marker_query\" 2>/dev/null | grep -qx 18"
persist_recovery_outbox_query="SELECT COUNT(*) FROM market_bar_outbox WHERE event_id LIKE '%:5m:$persist_failpoint_base_time' AND published_at IS NULL"
wait_for 'outbox entries marked published after recovery' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$persist_recovery_outbox_query\" 2>/dev/null | grep -qx 0"

# Crash only after the selected window's Kafka output has flushed, while the
# source offsets are still held. Persisted raw trade IDs must suppress replay
# and avoid publishing the same bars again.
publish_failpoint_base_time=1893460200000
duplicate_count_before=$(curl -fsS "http://127.0.0.1:$feature_metrics_port/metrics" | awk '$1=="feature_duplicate_bars_total" {print $2}')
duplicate_count_before=${duplicate_count_before:-0}
stop_aggregator
start_aggregator 'bar-after-publish-failpoint.log' after_bar_publish_before_source_commit "$publish_failpoint_base_time"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$publish_failpoint_base_time"
expect_failpoint_exit
if ! grep -qx 'ARRAKIS_TEST_FAILPOINT after_bar_publish_before_source_commit' "$task_tmp/bar-after-publish-failpoint.log"; then
    cat "$task_tmp/bar-after-publish-failpoint.log" >&2
    echo 'bar-aggregator did not stop at the publish-before-commit boundary' >&2
    exit 1
fi
start_aggregator 'bar-after-publish-recovered.log'
wait_for 'aggregator restored persisted raw trade IDs at startup' \
    "curl -fsS http://127.0.0.1:$bar_metrics_port/metrics 2>/dev/null | grep -Eq '^bar_aggregator_deduplication_entries_restored [1-9][0-9]*$'"
publish_recovery_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$publish_failpoint_base_time'"
wait_for 'all 18 bars persisted after output replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$publish_recovery_bar_query\" 2>/dev/null | grep -qx 18"
publish_recovery_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp($((publish_failpoint_base_time / 1000 + 300)))"
wait_for 'all feature inputs processed after output replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$publish_recovery_marker_query\" 2>/dev/null | grep -qx 18"
duplicate_count_after=$(curl -fsS "http://127.0.0.1:$feature_metrics_port/metrics" | awk '$1=="feature_duplicate_bars_total" {print $2}')
duplicate_count_after=${duplicate_count_after:-0}
if [ "$duplicate_count_after" -gt "$duplicate_count_before" ]; then
    echo 'persisted raw trade IDs did not suppress duplicate output after the publish-before-commit crash' >&2
    exit 1
fi

# Inject a PostgreSQL statement error after the first bar insert has executed
# inside persist_bars' transaction. While that transaction is open, a separate
# connection must see none of its partial writes; the rollback/retry must then
# persist the full window and release its Kafka source offsets.
db_error_base_time=1893460800000
stop_aggregator
start_aggregator 'bar-db-error-retry.log' '' '' after_first_bar_insert "$db_error_base_time"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$db_error_base_time"
wait_for 'PostgreSQL statement failure inside the bar transaction' \
    "grep -qx 'ARRAKIS_TEST_DB_FAILPOINT after_first_bar_insert' '$task_tmp/bar-db-error-retry.log'"
db_partial_bar_query="SELECT COUNT(*) FROM etf_bars_1m WHERE bar_start >= to_timestamp($db_error_base_time::double precision/1000.0) AND bar_start < to_timestamp(($db_error_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$db_partial_bar_query" 2>/dev/null | grep -qx 0; then
    echo 'another PostgreSQL connection observed partial rows from the uncommitted bar batch' >&2
    exit 1
fi
db_recovered_one_minute_query="SELECT COUNT(*) FROM etf_bars_1m WHERE bar_start >= to_timestamp($db_error_base_time::double precision/1000.0) AND bar_start < to_timestamp(($db_error_base_time::double precision/1000.0)+300)"
wait_for 'all 90 one-minute bars after transaction rollback and retry' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_recovered_one_minute_query\" 2>/dev/null | grep -qx 90"
db_recovered_five_minute_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$db_error_base_time'"
wait_for 'all 18 five-minute bars after transaction rollback and retry' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_recovered_five_minute_query\" 2>/dev/null | grep -qx 18"
wait_for 'database retry counter after injected transaction error' \
    "curl -fsS http://127.0.0.1:$bar_metrics_port/metrics 2>/dev/null | grep -Eq '^database_bar_persist_retries_total [1-9][0-9]*$'"
db_recovered_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(($db_error_base_time::double precision/1000.0)+300)"
wait_for 'all feature inputs after the database retry' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_recovered_marker_query\" 2>/dev/null | grep -qx 18"

# Terminate the aggregator from inside persist_bars after one successful INSERT
# but before COMMIT. PostgreSQL must roll back the disconnected transaction and
# the held raw-topic offsets must replay into a complete window after restart.
db_process_exit_base_time=1893461100000
stop_aggregator
start_aggregator 'bar-db-process-exit.log' '' '' process_exit_after_first_bar_insert "$db_process_exit_base_time"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$db_process_exit_base_time"
expect_failpoint_exit 87
if ! grep -qx 'ARRAKIS_TEST_DB_FAILPOINT process_exit_after_first_bar_insert' "$task_tmp/bar-db-process-exit.log"; then
    cat "$task_tmp/bar-db-process-exit.log" >&2
    echo 'bar-aggregator did not terminate inside the PostgreSQL transaction' >&2
    exit 1
fi
db_crash_one_minute_query="SELECT COUNT(*) FROM etf_bars_1m WHERE bar_start >= to_timestamp($db_process_exit_base_time::double precision/1000.0) AND bar_start < to_timestamp(($db_process_exit_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$db_crash_one_minute_query" 2>/dev/null | grep -qx 0; then
    echo 'PostgreSQL retained a partial bar batch after the client process died inside the transaction' >&2
    exit 1
fi
db_crash_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(($db_process_exit_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$db_crash_marker_query" 2>/dev/null | grep -qx 0; then
    echo 'feature engine observed bars from the interrupted PostgreSQL transaction' >&2
    exit 1
fi
start_aggregator 'bar-db-process-exit-recovered.log'
wait_for 'all 90 one-minute bars after process-exit replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_crash_one_minute_query\" 2>/dev/null | grep -qx 90"
db_crash_five_minute_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$db_process_exit_base_time'"
wait_for 'all 18 five-minute bars after process-exit replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_crash_five_minute_query\" 2>/dev/null | grep -qx 18"
wait_for 'all feature inputs after process-exit replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_crash_marker_query\" 2>/dev/null | grep -qx 18"

# Stop PostgreSQL after its first bar INSERT, while the aggregator's transaction
# is still open. Release the client only after the server is down; bounded DB
# retries must terminate the process, and restart must replay the uncommitted
# raw offsets into a complete batch.
db_disconnect_base_time=1893461400000
db_disconnect_release_file="$task_tmp/db-disconnect-release"
stop_aggregator
start_aggregator 'bar-db-disconnect.log' '' '' database_disconnect_after_first_bar_insert \
    "$db_disconnect_base_time" '' '' '' "$db_disconnect_release_file"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$db_disconnect_base_time"
wait_for 'aggregator holding a PostgreSQL transaction after its first insert' \
    "grep -qx 'ARRAKIS_TEST_DB_FAILPOINT database_disconnect_after_first_bar_insert' '$task_tmp/bar-db-disconnect.log'"
"${compose[@]}" stop postgres >/dev/null
: > "$db_disconnect_release_file"
expect_runtime_failure 'PostgreSQL disconnect during the open bar transaction'
if ! grep -q 'ARRAKIS_TEST_DB_FAILPOINT database_disconnect_after_first_bar_insert' "$task_tmp/bar-db-disconnect.log" ||
   ! grep -q 'PostgreSQL' "$task_tmp/bar-db-disconnect.log"; then
    cat "$task_tmp/bar-db-disconnect.log" >&2
    echo 'bar-aggregator did not report the injected in-flight PostgreSQL disconnect' >&2
    exit 1
fi
"${compose[@]}" start postgres >/dev/null
wait_for 'PostgreSQL recovery after the in-flight disconnect' \
    "\${compose[*]} exec -T postgres pg_isready -U market_app -d market_data >/dev/null 2>&1"
db_disconnect_one_minute_query="SELECT COUNT(*) FROM etf_bars_1m WHERE bar_start >= to_timestamp($db_disconnect_base_time::double precision/1000.0) AND bar_start < to_timestamp(($db_disconnect_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$db_disconnect_one_minute_query" 2>/dev/null | grep -qx 0; then
    echo 'PostgreSQL retained partial bars after shutdown inside the open transaction' >&2
    exit 1
fi
db_disconnect_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(($db_disconnect_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$db_disconnect_marker_query" 2>/dev/null | grep -qx 0; then
    echo 'feature engine observed bars from the interrupted PostgreSQL transaction' >&2
    exit 1
fi
if [ -n "$feature_pid" ]; then
    kill -TERM "$feature_pid" 2>/dev/null || true
    wait "$feature_pid" 2>/dev/null || true
    feature_pid=''
fi
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_FEATURE_CONFIG="$task_tmp/feature.json" "$feature_binary" > "$task_tmp/feature-db-disconnect-recovered.log" 2>&1 &
feature_pid=$!
start_aggregator 'bar-db-disconnect-recovered.log'
wait_for 'all 90 one-minute bars after in-flight DB disconnect replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_disconnect_one_minute_query\" 2>/dev/null | grep -qx 90"
db_disconnect_five_minute_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$db_disconnect_base_time'"
wait_for 'all 18 five-minute bars after in-flight DB disconnect replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_disconnect_five_minute_query\" 2>/dev/null | grep -qx 18"
wait_for 'all feature inputs after in-flight DB disconnect replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_disconnect_marker_query\" 2>/dev/null | grep -qx 18"
replayed_bar_snapshot="$task_tmp/database-stop-replay-bars.txt"
bar_window_snapshot "$db_disconnect_base_time" > "$replayed_bar_snapshot"
if ! cmp -s "$clean_bar_snapshot" "$replayed_bar_snapshot"; then
    echo 'database-stop replay differs from the clean-ingestion bar snapshot:' >&2
    diff -u "$clean_bar_snapshot" "$replayed_bar_snapshot" >&2 || true
    exit 1
fi

# Isolate PostgreSQL from its Compose network while its process remains
# healthy and the aggregator has an open bar transaction. This interrupts the
# live database path without shutting down PostgreSQL.
db_partition_base_time=1893461700000
db_partition_release_file="$task_tmp/db-partition-release"
postgres_container=$("${compose[@]}" ps -q postgres)
postgres_network="${project}_default"
stop_aggregator
start_aggregator 'bar-db-network-partition.log' '' '' database_disconnect_after_first_bar_insert \
    "$db_partition_base_time" '' '' '' "$db_partition_release_file"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$db_partition_base_time"
wait_for 'aggregator holding a transaction for database network partition' \
    "grep -qx 'ARRAKIS_TEST_DB_FAILPOINT database_disconnect_after_first_bar_insert' '$task_tmp/bar-db-network-partition.log'"
docker network disconnect "$postgres_network" "$postgres_container"
if ! docker exec "$postgres_container" pg_isready -h 127.0.0.1 -U market_app -d market_data >/dev/null 2>&1; then
    echo 'PostgreSQL stopped responding locally after its network endpoint was detached' >&2
    exit 1
fi
: > "$db_partition_release_file"
expect_runtime_failure 'PostgreSQL network partition during the open bar transaction'
if ! grep -q 'ARRAKIS_TEST_DB_FAILPOINT database_disconnect_after_first_bar_insert' "$task_tmp/bar-db-network-partition.log" ||
   ! grep -q 'PostgreSQL' "$task_tmp/bar-db-network-partition.log"; then
    cat "$task_tmp/bar-db-network-partition.log" >&2
    echo 'bar-aggregator did not report the in-flight PostgreSQL network partition' >&2
    exit 1
fi
docker network connect "$postgres_network" "$postgres_container"
wait_for 'PostgreSQL network restoration' \
    "docker exec '$postgres_container' pg_isready -h 127.0.0.1 -U market_app -d market_data >/dev/null 2>&1"
db_partition_one_minute_query="SELECT COUNT(*) FROM etf_bars_1m WHERE bar_start >= to_timestamp($db_partition_base_time::double precision/1000.0) AND bar_start < to_timestamp(($db_partition_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$db_partition_one_minute_query" 2>/dev/null | grep -qx 0; then
    echo 'PostgreSQL retained partial bars after the network partition interrupted the open transaction' >&2
    exit 1
fi
db_partition_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(($db_partition_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$db_partition_marker_query" 2>/dev/null | grep -qx 0; then
    echo 'feature engine observed bars from the interrupted PostgreSQL network transaction' >&2
    exit 1
fi
if [ -n "$feature_pid" ]; then
    kill -TERM "$feature_pid" 2>/dev/null || true
    wait "$feature_pid" 2>/dev/null || true
    feature_pid=''
fi
KAFKA_BOOTSTRAP_SERVERS="localhost:$kafka_external_port" \
POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$postgres_port" POSTGRES_DB=market_data \
POSTGRES_USER=market_app POSTGRES_PASSWORD=arrakis-replay-test-only POSTGRES_SSLMODE=disable \
ARRAKIS_FEATURE_CONFIG="$task_tmp/feature.json" "$feature_binary" > "$task_tmp/feature-db-partition-recovered.log" 2>&1 &
feature_pid=$!
start_aggregator 'bar-db-network-partition-recovered.log'
db_partition_five_minute_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$db_partition_base_time'"
wait_for 'all 90 one-minute bars after database network-partition replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_partition_one_minute_query\" 2>/dev/null | grep -qx 90"
wait_for 'all 18 five-minute bars after database network-partition replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_partition_five_minute_query\" 2>/dev/null | grep -qx 18"
wait_for 'all feature inputs after database network-partition replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$db_partition_marker_query\" 2>/dev/null | grep -qx 18"
partition_replay_snapshot="$task_tmp/network-partition-replay-bars.txt"
bar_window_snapshot "$db_partition_base_time" > "$partition_replay_snapshot"
if ! cmp -s "$clean_bar_snapshot" "$partition_replay_snapshot"; then
    echo 'network-partition replay differs from the clean-ingestion bar snapshot:' >&2
    diff -u "$clean_bar_snapshot" "$partition_replay_snapshot" >&2 || true
    exit 1
fi

# Hold the aggregator after PostgreSQL persistence but before any Kafka output
# is queued. Stop Kafka, release the process, and require the actual producer
# flush to time out. The process must exit without committing its held source
# offsets; after broker recovery, replay must publish the full feature window.
kafka_flush_base_time=1893462000000
kafka_flush_release_file="$task_tmp/kafka-flush-release"
stop_aggregator
start_aggregator 'bar-kafka-flush-failure.log' '' '' '' '' \
    before_bar_output_publish "$kafka_flush_base_time" "$kafka_flush_release_file"
"$fixture_binary" publish-trades "localhost:$kafka_external_port" "$kafka_flush_base_time"
wait_for 'aggregator paused before Kafka output publication' \
    "grep -qx 'ARRAKIS_TEST_PAUSE before_bar_output_publish' '$task_tmp/bar-kafka-flush-failure.log'"
kafka_flush_bar_query="SELECT COUNT(*) FROM etf_bars_5m WHERE bar_id LIKE '%:5m:$kafka_flush_base_time'"
wait_for 'PostgreSQL persistence before injected Kafka outage' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$kafka_flush_bar_query\" 2>/dev/null | grep -Eq '^[1-9][0-9]*$'"
kafka_flush_marker_query="SELECT COUNT(*) FROM feature_engine_processed_bars WHERE event_time=to_timestamp(($kafka_flush_base_time::double precision/1000.0)+300)"
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$kafka_flush_marker_query" 2>/dev/null | grep -qx 0; then
    echo 'feature engine observed output before the Kafka flush failure scenario began' >&2
    exit 1
fi
"${compose[@]}" stop kafka >/dev/null
: > "$kafka_flush_release_file"
wait_for 'aggregator Kafka output flush error' \
    "grep -q 'Kafka flush:' '$task_tmp/bar-kafka-flush-failure.log'"
expect_runtime_failure
"${compose[@]}" start kafka >/dev/null
wait_for 'Kafka broker after flush timeout' \
    "\${compose[*]} exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --list >/dev/null 2>&1"
start_aggregator 'bar-kafka-flush-recovered.log'
wait_for 'all 18 bars persist after Kafka flush failure replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$kafka_flush_bar_query\" 2>/dev/null | grep -qx 18"
wait_for 'all 18 feature inputs process after Kafka flush failure replay' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$kafka_flush_marker_query\" 2>/dev/null | grep -qx 18"
if ! kill -0 "$aggregator_pid" 2>/dev/null; then
    echo 'bar-aggregator did not remain alive after Kafka flush recovery replay' >&2
    exit 1
fi

# Rebuild every persisted bar from the retained raw topic using a fresh
# consumer group. This fixture spans 90 event-time minutes, longer than the
# 15-minute in-memory deduplication horizon. The final watermark trades remain
# held in one unfinished minute per symbol, so the decoded-trade counter is a
# stronger end-of-topic check than requiring a zero offset lag.
full_replay_snapshot="$task_tmp/full-topic-clean-snapshot.txt"
all_bar_tables_snapshot > "$full_replay_snapshot"
expected_bar_rows=$(wc -l < "$full_replay_snapshot" | tr -d '[:space:]')
if [ -z "$expected_bar_rows" ] || [ "$expected_bar_rows" -le 108 ]; then
    echo "full-topic baseline snapshot is unexpectedly small: $expected_bar_rows rows" >&2
    exit 1
fi
raw_replay_count_group="raw-topic-count-${project}"
raw_replay_count_output=$("$fixture_binary" count-raw-trades \
    "localhost:$kafka_external_port" "$raw_replay_count_group")
expected_supported_trade_events=$(printf '%s\n' "$raw_replay_count_output" |
    awk -F'supported_trade_events=' '/^PASS: raw_trade_records=/ { print $2 }')
if [ -z "$expected_supported_trade_events" ]; then
    echo "could not count valid raw-topic inputs: $raw_replay_count_output" >&2
    exit 1
fi
stop_aggregator
"${compose[@]}" exec -T postgres psql -v ON_ERROR_STOP=1 -U market_app -d market_data \
    -c 'DELETE FROM etf_bars_1m; DELETE FROM etf_bars_5m; DELETE FROM market_processed_trade_events; DELETE FROM market_bar_outbox' >/dev/null
all_bar_rows_query='SELECT (SELECT COUNT(*) FROM etf_bars_1m) + (SELECT COUNT(*) FROM etf_bars_5m)'
if ! "${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc "$all_bar_rows_query" 2>/dev/null | grep -qx 0; then
    echo 'could not clear the bar tables before the cold raw-topic replay' >&2
    exit 1
fi
cold_replay_group="bar-aggregator-cold-replay-${project}"
cold_replay_config="$task_tmp/bar-cold-replay.json"
jq --arg group "$cold_replay_group" '.consumer_group = $group' \
    "$task_tmp/bar.json" > "$cold_replay_config"
start_aggregator 'bar-cold-full-topic-replay.log' '' '' '' '' '' '' '' '' "$cold_replay_config"
wait_for 'cold replay to rebuild every persisted bar from the full retained raw topic' \
    "\${compose[*]} exec -T postgres psql -U market_app -d market_data -Atqc \"$all_bar_rows_query\" 2>/dev/null | grep -qx '$expected_bar_rows'"
wait_for 'cold replay to consume every supported retained raw-topic trade' \
    "curl -fsS http://127.0.0.1:$bar_metrics_port/metrics 2>/dev/null | grep -qx 'trade_events_consumed_total $expected_supported_trade_events'"
cold_replay_trade_id_count=$("${compose[@]}" exec -T postgres psql -U market_app -d market_data -Atqc \
    'SELECT COUNT(*) FROM market_processed_trade_events' 2>/dev/null | tr -d '[:space:]')
if [ -z "$cold_replay_trade_id_count" ] || [ "$cold_replay_trade_id_count" -le 0 ] || [ "$cold_replay_trade_id_count" -ge 1000 ]; then
    echo "event-time cleanup did not bound durable trade IDs after full-topic replay: $cold_replay_trade_id_count" >&2
    exit 1
fi
cold_replay_snapshot="$task_tmp/full-topic-cold-replay-snapshot.txt"
all_bar_tables_snapshot > "$cold_replay_snapshot"
if ! cmp -s "$full_replay_snapshot" "$cold_replay_snapshot"; then
    echo 'cold replay from the retained raw topic differs from the clean persisted bar snapshot:' >&2
    diff -u "$full_replay_snapshot" "$cold_replay_snapshot" >&2 || true
    exit 1
fi
stop_aggregator

echo 'PASS: database outage, transaction error/process-exit/server-stop/network-partition recovery, clean-ingestion and full-topic replay parity, Kafka flush timeout and replay, in-place broker reconnect, held-offset group rebalance, event-time ordering, persistence/publication crash recovery, DLQ publish-before-offset crash replay, bounded feature-ID cache and retention recovery, duplicate-safe replay, metrics, and DLQ metadata'
