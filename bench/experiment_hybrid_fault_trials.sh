#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
if [[ $# -lt 1 || $# -gt 2 ]]; then
  echo "usage: $0 NEW_ARTIFACT_DIR [TRIALS=1]" >&2
  exit 2
fi
out="$1"
trials="${2:-1}"
if [[ ! "$trials" =~ ^[1-3]$ ]]; then echo "TRIALS must be 1..3" >&2; exit 2; fi
fault_point="${ARRAKIS_FAULT_POINT:-after_kafka_transaction_commit_before_pg_mark}"
case "$fault_point" in
  after_kafka_transaction_commit_before_pg_mark|after_aggregation_checkpoint_commit_before_kafka_tx) ;;
  *) echo "unsupported ARRAKIS_FAULT_POINT: $fault_point" >&2; exit 2 ;;
esac
if [[ -e "$out" ]]; then echo "refusing to overwrite artifact path: $out" >&2; exit 2; fi
mkdir -p "$out"
out="$(cd "$out" && pwd)"

compose="$root/backend/docker-compose.yml"
backend_build="${ARRAKIS_BACKEND_BUILD:-$root/backend/build/v2-late}"
service_build="$backend_build/bar-aggregator"
fixture_build="$backend_build/market-stream-fixture"
if [[ ! -x "$service_build" || ! -x "$fixture_build" ]]; then
  echo "build bar-aggregator and market-stream-fixture in $backend_build first" >&2
  exit 2
fi
cmake -S "$root/experiments" -B "$root/backend/build/v2-experiments" >"$out/experiments-configure.log" 2>&1
cmake --build "$root/backend/build/v2-experiments" --target arrakis-streaming-experiments arrakis-generate-hybrid-fault-fixture --parallel 4 >"$out/experiments-build.log" 2>&1
cmake -S "$root/bench/kafka_audit" -B "$root/backend/build/v2-experiments/kafka-audit" -DBACKEND_BUILD_DIR="$backend_build" >"$out/kafka-audit-configure.log" 2>&1
cmake --build "$root/backend/build/v2-experiments/kafka-audit" --parallel 2 >"$out/kafka-audit-build.log" 2>&1
cpp="$root/backend/build/v2-experiments/arrakis-streaming-experiments"
generator="$root/backend/build/v2-experiments/arrakis-generate-hybrid-fault-fixture"
auditor="$root/backend/build/v2-experiments/kafka-audit/arrakis-kafka-bar-audit"
mkdir "$out/frozen"
cp -p "$service_build" "$out/frozen/bar-aggregator"
cp -p "$fixture_build" "$out/frozen/market-stream-fixture"
cp -p "$cpp" "$out/frozen/arrakis-streaming-experiments"
cp -p "$generator" "$out/frozen/arrakis-generate-hybrid-fault-fixture"
cp -p "$auditor" "$out/frozen/arrakis-kafka-bar-audit"
service="$out/frozen/bar-aggregator"
fixture="$out/frozen/market-stream-fixture"
cpp="$out/frozen/arrakis-streaming-experiments"
generator="$out/frozen/arrakis-generate-hybrid-fault-fixture"
auditor="$out/frozen/arrakis-kafka-bar-audit"
mkdir "$out/source-snapshot"
cp -p "$root/backend/services/bar_aggregator/src/main.cpp" "$out/source-snapshot/bar_aggregator_main.cpp"
cp -p "$root/backend/services/bar_aggregator/src/aggregation.cpp" "$out/source-snapshot/aggregation.cpp"
cp -p "$root/backend/services/bar_aggregator/include/arrakis/bar_aggregator/aggregation.hpp" "$out/source-snapshot/aggregation.hpp"
cp -p "$root/backend/libs/database/src/postgres.cpp" "$out/source-snapshot/postgres.cpp"
cp -p "$root/backend/src/kafka.cpp" "$out/source-snapshot/kafka.cpp"
cp -p "$root/backend/config/bar_aggregator.json" "$out/source-snapshot/bar_aggregator.json"
shasum -a 256 "$service" "$fixture" "$cpp" "$generator" "$auditor" \
  "$out/source-snapshot/bar_aggregator_main.cpp" "$out/source-snapshot/aggregation.cpp" \
  "$out/source-snapshot/aggregation.hpp" "$out/source-snapshot/postgres.cpp" \
  "$out/source-snapshot/kafka.cpp" "$out/source-snapshot/bar_aggregator.json" >"$out/frozen-inputs-SHA256SUMS"
symbols=(XLC XLY XLP XLE XLF XLV XLI XLB XLRE XLK XLU SPY QQQ IWM TLT HYG GLD USO)
symbols_json='["XLC","XLY","XLP","XLE","XLF","XLV","XLI","XLB","XLRE","XLK","XLU","SPY","QQQ","IWM","TLT","HYG","GLD","USO"]'
base_ms=1893456000000
db_password=arrakis-local-dev-only
compose_cleanup=()
service_pid=""
cleanup() {
  if [[ -n "$service_pid" ]] && kill -0 "$service_pid" 2>/dev/null; then kill -TERM "$service_pid" 2>/dev/null || true; wait "$service_pid" 2>/dev/null || true; fi
  for item in "${compose_cleanup[@]}"; do
    project="${item%%:*}"; port="${item#*:}"
    KAFKA_INTERNAL_HOST_PORT="$port" KAFKA_EXTERNAL_HOST_PORT="$((port+2))" POSTGRES_HOST_PORT="$((port+1000))" \
      POSTGRES_DB=market_data POSTGRES_USER=market_app POSTGRES_PASSWORD="$db_password" \
      docker compose -p "$project" -f "$compose" down -v --remove-orphans >/dev/null 2>&1 || true
  done
}
trap cleanup EXIT INT TERM

compose_run() {
  local project="$1" port="$2"
  shift 2
  KAFKA_INTERNAL_HOST_PORT="$port" KAFKA_EXTERNAL_HOST_PORT="$((port+2))" POSTGRES_HOST_PORT="$((port+1000))" \
    POSTGRES_DB=market_data POSTGRES_USER=market_app POSTGRES_PASSWORD="$db_password" \
    docker compose -p "$project" -f "$compose" "$@"
}
start_stack() {
  local project="$1" port="$2"
  compose_cleanup+=("$project:$port")
  compose_run "$project" "$port" up -d kafka postgres kafka-init postgres-migrations >"$out/$project-compose-up.log" 2>&1
  compose_run "$project" "$port" ps >"$out/$project-compose-ps.log"
}
start_service() {
  local config="$1" brokers="$2" group="$3" incarnation="$4" metrics="$5" log="$6" pause="$7"
  local -a envs=(KAFKA_BOOTSTRAP_SERVERS="$brokers" POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$PGPORT" \
    POSTGRES_DB=market_data POSTGRES_USER=market_app POSTGRES_PASSWORD="$db_password" POSTGRES_SSLMODE=disable \
    ARRAKIS_BAR_CONFIG="$config" ARRAKIS_BAR_AGGREGATION_MODE=hybrid ARRAKIS_STREAM_INCARNATION="$incarnation" \
    ARRAKIS_STREAM_INITIAL_OFFSET=0 ARRAKIS_TEST_TRACE_OFFSETS=1 \
    ARRAKIS_HYBRID_WORKERS="${ARRAKIS_HYBRID_WORKERS:-1}" \
    ARRAKIS_HYBRID_CHECKPOINT_MODE="${ARRAKIS_HYBRID_CHECKPOINT_MODE:-per_record}" \
    ARRAKIS_PG_SYNCHRONOUS_COMMIT="${ARRAKIS_PG_SYNCHRONOUS_COMMIT:-on}")
  if [[ "${ARRAKIS_HYBRID_CHECKPOINT_MODE:-per_record}" == batch ]]; then
    envs+=(ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS="${ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS:?required in batch mode}")
  fi
  if [[ "$pause" == yes ]]; then
    envs+=(ARRAKIS_TEST_PAUSE_FAILPOINT="$fault_point" \
      ARRAKIS_TEST_PAUSE_RELEASE_FILE="$out/$incarnation.release-never-created" ARRAKIS_TEST_FAILPOINT_MIN_OUTPUTS=1)
  fi
  env "${envs[@]}" "$service" >"$log" 2>&1 &
  service_pid=$!
}
wait_count() {
  local project="$1" port="$2" incarnation="$3" group="$4" expected="$5" result_file="$6"
  local stream="arrakis-bar-aggregator-v2:$incarnation"
  local query="SELECT count(*) FROM (SELECT b.bar_id FROM etf_bars_1m b JOIN market_aggregation_bar_constituents c ON c.bar_id=b.bar_id WHERE c.stream_id='$stream' AND c.consumer_group='$group' AND b.bar_start >= to_timestamp($base_ms::double precision/1000) AND b.bar_start < to_timestamp(($base_ms+300000)::double precision/1000) GROUP BY b.bar_id UNION ALL SELECT b.bar_id FROM etf_bars_5m b JOIN market_aggregation_bar_constituents c ON c.bar_id=b.bar_id WHERE c.stream_id='$stream' AND c.consumer_group='$group' AND b.bar_start=to_timestamp($base_ms::double precision/1000) GROUP BY b.bar_id) q;"
  for _ in {1..180}; do
    local count
    count="$(compose_run "$project" "$port" exec -T postgres psql -U market_app -d market_data -tA -c "$query" 2>/dev/null | tr -d '[:space:]' || true)"
    if [[ "$count" == "$expected" ]]; then echo "$count" >"$result_file"; return 0; fi
    if [[ -n "$service_pid" ]] && ! kill -0 "$service_pid" 2>/dev/null; then
      echo "bar-aggregator exited before expected database bars (found ${count:-unknown})" >&2
      return 1
    fi
    sleep 0.5
  done
  echo "timed out waiting for $expected database bars; last count=${count:-unknown}" >&2
  return 1
}
snapshot_sql() {
  local project="$1" port="$2" incarnation="$3" group="$4" target="$5"
  local stream="arrakis-bar-aggregator-v2:$incarnation"
  local sql="WITH rows AS (
    SELECT json_build_object('bar_id',b.bar_id,'symbol',b.symbol,'interval','1m','window_start_ms',(extract(epoch FROM b.bar_start)*1000)::bigint,'window_end_ms',(extract(epoch FROM b.bar_end)*1000)::bigint,'open',b.open,'high',b.high,'low',b.low,'close',b.close,'volume',b.volume,'trade_count',b.trade_count,'first_trade_time_ms',(extract(epoch FROM b.first_trade_timestamp)*1000)::bigint,'last_trade_time_ms',(extract(epoch FROM b.last_trade_timestamp)*1000)::bigint,'source_min_received_timestamp_unix_ms',b.source_min_received_timestamp_unix_ms,'source_max_received_timestamp_unix_ms',b.source_max_received_timestamp_unix_ms,'trade_event_ids',COALESCE((SELECT json_agg(c.occurrence_id ORDER BY c.event_time_ms,c.source_offset) FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$group'),'[]'::json))::text AS row, b.symbol, b.bar_start AS start, 1 AS sort_order FROM etf_bars_1m b WHERE b.bar_start >= to_timestamp($base_ms::double precision/1000) AND b.bar_start < to_timestamp(($base_ms+300000)::double precision/1000) AND EXISTS(SELECT 1 FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$group')
    UNION ALL
    SELECT json_build_object('bar_id',b.bar_id,'symbol',b.symbol,'interval','5m','window_start_ms',(extract(epoch FROM b.bar_start)*1000)::bigint,'window_end_ms',(extract(epoch FROM b.bar_end)*1000)::bigint,'open',b.open,'high',b.high,'low',b.low,'close',b.close,'volume',b.volume,'trade_count',b.trade_count,'first_trade_time_ms',(extract(epoch FROM b.first_trade_timestamp)*1000)::bigint,'last_trade_time_ms',(extract(epoch FROM b.last_trade_timestamp)*1000)::bigint,'source_min_received_timestamp_unix_ms',b.source_min_received_timestamp_unix_ms,'source_max_received_timestamp_unix_ms',b.source_max_received_timestamp_unix_ms,'trade_event_ids',COALESCE((SELECT json_agg(c.occurrence_id ORDER BY c.event_time_ms,c.source_offset) FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$group'),'[]'::json))::text AS row, b.symbol, b.bar_start AS start, 2 AS sort_order FROM etf_bars_5m b WHERE b.bar_start=to_timestamp($base_ms::double precision/1000) AND EXISTS(SELECT 1 FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$group')
  ) SELECT row FROM rows ORDER BY symbol,start,sort_order;"
  compose_run "$project" "$port" exec -T postgres psql -U market_app -d market_data -tA -c "$sql" >"$target"
}

for trial in $(seq 1 "$trials"); do
  suffix="$(printf '%02d' "$trial")"
  base_project="arrakis-fault-base-$suffix"
  fault_project="arrakis-fault-recover-$suffix"
  base_port=$((41000 + trial * 20))
  fault_port=$((base_port + 10))
  base_inc="fault-base-$suffix"
  fault_inc="fault-kill-$suffix"
  base_group="arrakis-fault-base-$suffix"
  fault_group="arrakis-fault-kill-$suffix"
  base_db_port=$((base_port+1000))
  fault_db_port=$((fault_port+1000))
  PGPORT="$base_db_port"
  start_stack "$base_project" "$base_port"
  PGPORT="$fault_db_port"
  start_stack "$fault_project" "$fault_port"
  config_base="$out/$base_project-bar.json"
  config_fault="$out/$fault_project-bar.json"
  jq --arg group "$base_group" --argjson symbols "$symbols_json" '.consumer_group=$group | .allowed_symbols=$symbols | .metrics_port=19310' "$root/backend/config/bar_aggregator.json" >"$config_base"
  jq --arg group "$fault_group" --argjson symbols "$symbols_json" '.consumer_group=$group | .allowed_symbols=$symbols | .metrics_port=19311' "$root/backend/config/bar_aggregator.json" >"$config_fault"
  trace="$out/hybrid-source-$suffix.jsonl"
  "$generator" "$trace" "$base_ms" >"$out/$suffix-fixture-generator.log"
  "$cpp" --input "$trace" --output "$out/$suffix-cpp-oracle.jsonl" --source synthetic --replay-factor 1 \
    --mode sweep --canonical-lag-s 5 --lateness-max-s 5 --lateness-step-s 5 --terminal-eos false >"$out/$suffix-cpp-oracle.log"
  jq -c 'select(.symbol=="XLK")' "$out/$suffix-cpp-oracle.jsonl.bars-5s.jsonl" >"$out/$suffix-xlK-expected-1m.jsonl"
  jq -c 'select(.symbol=="XLK")' "$out/$suffix-cpp-oracle.jsonl.bars-5m.jsonl" >"$out/$suffix-xlK-expected-5m.jsonl"

  # The capture fixture includes all ETF symbols, allowing the service's real
  # partitioned replay path to run. Beam is isolated to XLK, an independent
  # one-symbol TestStream with equivalent fixed-lag progress.
  JAVA_HOME="${JAVA_HOME:-/opt/homebrew/opt/openjdk@21}" PATH="${JAVA_HOME:-/opt/homebrew/opt/openjdk@21}/bin:$PATH" \
    mvn -f "$root/beam_oracle/pom.xml" -q compile exec:java -Dexec.args="--input $trace --expected $out/$suffix-xlK-expected-1m.jsonl --symbol XLK --watermark-mode heuristic --watermark-lag-ms 5000" >"$out/$suffix-beam-1m.log" 2>&1
  JAVA_HOME="${JAVA_HOME:-/opt/homebrew/opt/openjdk@21}" PATH="${JAVA_HOME:-/opt/homebrew/opt/openjdk@21}/bin:$PATH" \
    mvn -f "$root/beam_oracle/pom.xml" -q compile exec:java -Dexec.args="--input $trace --expected $out/$suffix-xlK-expected-5m.jsonl --symbol XLK --watermark-mode heuristic --watermark-lag-ms 5000 --interval-seconds 300" >"$out/$suffix-beam-5m.log" 2>&1
  grep -q 'canonical comparison: MATCH' "$out/$suffix-beam-1m.log"
  grep -q 'canonical comparison: MATCH' "$out/$suffix-beam-5m.log"

  base_brokers="localhost:$((base_port+2))"
  PGPORT="$base_db_port"
  start_service "$config_base" "$base_brokers" "$base_group" "$base_inc" 19310 "$out/$suffix-base-service.log" no
  "$fixture" publish-trades "$base_brokers" "$base_ms" >"$out/$suffix-base-publish.log" 2>&1
  # `market-stream-fixture` CLI accepts MODE BROKERS [BASE_TIME_MS].
  wait_count "$base_project" "$base_port" "$base_inc" "$base_group" 108 "$out/$suffix-base-bar-count.txt"
  kill -TERM "$service_pid"; wait "$service_pid"; service_pid=""
  snapshot_sql "$base_project" "$base_port" "$base_inc" "$base_group" "$out/$suffix-base-db.jsonl"

  fault_brokers="localhost:$((fault_port+2))"
  PGPORT="$fault_db_port"
  start_service "$config_fault" "$fault_brokers" "$fault_group" "$fault_inc" 19311 "$out/$suffix-fault-service-first.log" yes
  "$fixture" publish-trades "$fault_brokers" "$base_ms" >"$out/$suffix-fault-publish.log" 2>&1
  pause_seen=0
  for _ in {1..1200}; do
    if grep -q "ARRAKIS_TEST_PAUSE $fault_point" "$out/$suffix-fault-service-first.log"; then pause_seen=1; break; fi
    if ! kill -0 "$service_pid" 2>/dev/null; then break; fi
    sleep 0.05
  done
  if [[ "$pause_seen" != 1 ]]; then echo "hybrid service never reached nonempty Kafka commit pause" >&2; tail -100 "$out/$suffix-fault-service-first.log" >&2; exit 1; fi
  kill -KILL "$service_pid"
  set +e; wait "$service_pid"; kill_status=$?; set -e
  service_pid=""
  if [[ "$kill_status" -ne 137 ]]; then echo "SIGKILL process exit was $kill_status, expected 137" >&2; exit 1; fi
  echo "$kill_status" >"$out/$suffix-sigkill-exit-status.txt"
  PGPORT="$fault_db_port"
  start_service "$config_fault" "$fault_brokers" "$fault_group" "$fault_inc" 19311 "$out/$suffix-fault-service-recovery.log" no
  wait_count "$fault_project" "$fault_port" "$fault_inc" "$fault_group" 108 "$out/$suffix-fault-recovered-bar-count.txt"
  kill -TERM "$service_pid"; wait "$service_pid"; service_pid=""
  snapshot_sql "$fault_project" "$fault_port" "$fault_inc" "$fault_group" "$out/$suffix-fault-db.jsonl"
  compose_run "$fault_project" "$fault_port" exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic market.bars.1m --time -1 >"$out/$suffix-kafka-1m-end-offsets-diagnostic.txt"
  compose_run "$fault_project" "$fault_port" exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic market.bars.5m --time -1 >"$out/$suffix-kafka-5m-end-offsets-diagnostic.txt"
  "$auditor" "$fault_brokers" market.bars.1m 90 "$out/$suffix-kafka-1m-read-committed.jsonl" >"$out/$suffix-kafka-1m-audit.log"
  "$auditor" "$fault_brokers" market.bars.5m 18 "$out/$suffix-kafka-5m-read-committed.jsonl" >"$out/$suffix-kafka-5m-audit.log"

  for which in base fault; do
    file="$out/$suffix-$which-db.jsonl"
    jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.source_min_received_timestamp_unix_ms,.source_max_received_timestamp_unix_ms)' "$file" | sort >"$out/$suffix-$which-normalized.jsonl"
    expected1="$out/$suffix-cpp-oracle.jsonl.bars-5s.jsonl"
    expected5="$out/$suffix-cpp-oracle.jsonl.bars-5m.jsonl"
    jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.source_min_received_timestamp_unix_ms,.source_max_received_timestamp_unix_ms)' "$expected1" "$expected5" | sort >"$out/$suffix-expected-normalized.jsonl"
    diff -u "$out/$suffix-expected-normalized.jsonl" "$out/$suffix-$which-normalized.jsonl"
    jq -cS 'walk(if type=="number" and .==floor then floor else . end)|select(.symbol=="XLK")|del(.source_min_received_timestamp_unix_ms,.source_max_received_timestamp_unix_ms)' "$file" | sort >"$out/$suffix-$which-XLK-normalized.jsonl"
    jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.source_min_received_timestamp_unix_ms,.source_max_received_timestamp_unix_ms)' "$out/$suffix-xlK-expected-1m.jsonl" "$out/$suffix-xlK-expected-5m.jsonl" | sort >"$out/$suffix-XLK-expected-normalized.jsonl"
    diff -u "$out/$suffix-XLK-expected-normalized.jsonl" "$out/$suffix-$which-XLK-normalized.jsonl"
  done
  for interval in 1m 5m; do
    if [[ "$interval" == 1m ]]; then expected_file="$out/$suffix-cpp-oracle.jsonl.bars-5s.jsonl"; else expected_file="$out/$suffix-cpp-oracle.jsonl.bars-5m.jsonl"; fi
    # Membership IDs are asserted from the durable PostgreSQL constituent
    # ledger. The MarketBar protobuf output intentionally carries aggregate
    # fields but has no constituent-ID list.
    jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.source_min_received_timestamp_unix_ms,.source_max_received_timestamp_unix_ms,.trade_event_ids)' "$expected_file" | sort >"$out/$suffix-$interval-expected-kafka.jsonl"
    jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.source_min_received_timestamp_unix_ms,.source_max_received_timestamp_unix_ms)' "$out/$suffix-kafka-$interval-read-committed.jsonl" | sort >"$out/$suffix-$interval-observed-kafka.jsonl"
    diff -u "$out/$suffix-$interval-expected-kafka.jsonl" "$out/$suffix-$interval-observed-kafka.jsonl"
  done
  echo "trial=$trial process_fault=SIGKILL status=$kill_status selected_failpoint=$fault_point min_output_count=1 database_bars=108 read_committed_kafka_bars=108 expected_bars=108 duplicate_committed_event_ids=0 comparison=Beam_1m+hierarchical_5m_and_CPP_full_scope_match" >"$out/$suffix-result.txt"
done

{
  echo "fault_runner=bench/experiment_hybrid_fault_trials.sh"
  echo "source_label=synthetic; provider_access=none"
  echo "service_binary=$service"
  echo "fixture_binary=$fixture"
  echo "compose=isolated Docker Compose projects; ephemeral volumes removed after evidence saved"
  echo "Kafka end offsets retained as diagnostics only; output counts come from read_committed protobuf audit"
  echo "comparison_scope=bar IDs, intervals, event-time boundaries, OHLCV, counts, first/last event times, contributing occurrence IDs; received-time columns omitted from comparator because the generic publisher stamps wall receive time and supplies no source monotonic clock"
  echo "trials=$trials"
  echo "selected_failpoint=$fault_point"
  uname -a
  docker version --format 'docker_server={{.Server.Version}}'
  shasum -a 256 "$trace" "$root/bench/kafka_audit/kafka_bar_audit.cpp" "$root/beam_oracle/pom.xml" "$root/beam_oracle/src/main/java/org/arrakis/oracle/BeamOracle.java" "$root/experiments/generate_hybrid_fault_fixture.cpp" "$root/bench/experiment_hybrid_fault_trials.sh" "$out/$suffix-beam-1m.log" "$out/$suffix-beam-5m.log" "$out/$suffix-base-service.log" "$out/$suffix-fault-service-first.log" "$out/$suffix-fault-service-recovery.log" "$out/$suffix-base-db.jsonl" "$out/$suffix-fault-db.jsonl" "$out/$suffix-kafka-1m-read-committed.jsonl" "$out/$suffix-kafka-5m-read-committed.jsonl" "$out/$suffix-result.txt"
} >"$out/manifest.txt"
printf 'fault trials complete; evidence=%s\n' "$out"
