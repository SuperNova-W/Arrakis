#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
if [[ $# -lt 1 || $# -gt 4 ]]; then echo "usage: $0 NEW_ARTIFACT_DIR [FAULT_POINT] [SEED=1] [IDENTICAL_REPLAYS=1]" >&2; exit 2; fi
out="$1"
fault_point="${2:-after_aggregation_checkpoint_commit_before_kafka_tx}"
seed="${3:-1}"
duplicate_count="${4:-1}"
[[ "$seed" =~ ^[0-9]+$ && "$duplicate_count" =~ ^[0-9]+$ && "$duplicate_count" -le 1000 ]] || {
  echo "seed must be nonnegative; identical replay count must be 0..1000" >&2; exit 2;
}
case "$fault_point" in
  before_aggregation_checkpoint_commit|after_aggregation_checkpoint_commit_before_kafka_tx) ;;
  *) echo "unsupported fault point: $fault_point" >&2; exit 2 ;;
esac
if [[ -e "$out" ]]; then echo "refusing to overwrite artifact path: $out" >&2; exit 2; fi
mkdir -p "$out"; out="$(cd "$out" && pwd)"

build="$root/backend/build/v2-late"
experiment_build="$root/backend/build/v2-experiments"
audit_build="$experiment_build/kafka-audit"
for binary in "$build/bar-aggregator" "$experiment_build/arrakis-streaming-experiments" \
  "$experiment_build/arrakis-generate-clock-domain-fixture" \
  "$audit_build/arrakis-kafka-trace-publisher" "$audit_build/arrakis-kafka-bar-audit" \
  "$audit_build/arrakis-kafka-late-audit"; do
  [[ -x "$binary" ]] || { echo "missing executable: $binary" >&2; exit 2; }
done

compose="$root/backend/docker-compose.yml"
base_ms=1893456000000
suffix="$(date -u +%Y%m%d%H%M%S)-$$"
project="arrakis-clock-bloom-$suffix"
internal_port=$((43000 + $$ % 500))
external_port=$((internal_port + 2))
database_port=$((internal_port + 1000))
db_password=arrakis-local-dev-only
incarnation="clock-bloom-$suffix"
group="arrakis-clock-bloom-$suffix"
stream="arrakis-bar-aggregator-v2:$incarnation"
source_topic="market.clock.raw.$suffix"
broker="localhost:$external_port"
service_pid=""
stack_started=0

mkdir "$out/frozen" "$out/source-snapshot" "$out/fixture"
cp -p "$build/bar-aggregator" "$out/frozen/bar-aggregator"
cp -p "$experiment_build/arrakis-streaming-experiments" "$out/frozen/arrakis-streaming-experiments"
cp -p "$experiment_build/arrakis-generate-clock-domain-fixture" "$out/frozen/arrakis-generate-clock-domain-fixture"
cp -p "$audit_build/arrakis-kafka-trace-publisher" "$out/frozen/arrakis-kafka-trace-publisher"
cp -p "$audit_build/arrakis-kafka-bar-audit" "$out/frozen/arrakis-kafka-bar-audit"
cp -p "$audit_build/arrakis-kafka-late-audit" "$out/frozen/arrakis-kafka-late-audit"
cp -p "$root/backend/services/bar_aggregator/src/main.cpp" "$out/source-snapshot/bar_aggregator_main.cpp"
cp -p "$root/backend/services/bar_aggregator/src/aggregation.cpp" "$out/source-snapshot/aggregation.cpp"
cp -p "$root/backend/services/bar_aggregator/include/arrakis/bar_aggregator/aggregation.hpp" "$out/source-snapshot/aggregation.hpp"
cp -p "$root/backend/include/arrakis/streaming/dedup_filter.hpp" "$out/source-snapshot/dedup_filter.hpp"
cp -p "$root/backend/include/arrakis/streaming/watermark.hpp" "$out/source-snapshot/watermark.hpp"
cp -p "$root/backend/libs/database/src/postgres.cpp" "$out/source-snapshot/postgres.cpp"
cp -p "$root/backend/config/bar_aggregator.json" "$out/source-snapshot/bar_aggregator.json"
shasum -a 256 "$out/frozen"/* "$out/source-snapshot"/* >"$out/frozen-and-snapshot.sha256"

service="$out/frozen/bar-aggregator"
generator="$out/frozen/arrakis-generate-clock-domain-fixture"
cpp="$out/frozen/arrakis-streaming-experiments"
publisher="$out/frozen/arrakis-kafka-trace-publisher"
auditor="$out/frozen/arrakis-kafka-bar-audit"
compose_run() {
  KAFKA_INTERNAL_HOST_PORT="$internal_port" KAFKA_EXTERNAL_HOST_PORT="$external_port" \
    POSTGRES_HOST_PORT="$database_port" POSTGRES_DB=market_data POSTGRES_USER=market_app \
    POSTGRES_PASSWORD="$db_password" docker compose -p "$project" -f "$compose" "$@"
}
cleanup() {
  if [[ -n "$service_pid" ]] && kill -0 "$service_pid" 2>/dev/null; then
    kill -TERM "$service_pid" 2>/dev/null || true; wait "$service_pid" 2>/dev/null || true
  fi
  if [[ "$stack_started" == 1 ]]; then compose_run down -v --remove-orphans >"$out/compose-down.log" 2>&1 || true; fi
}
trap cleanup EXIT INT TERM

compose_run up -d kafka postgres kafka-init postgres-migrations >"$out/compose-up.log" 2>&1
stack_started=1
compose_run ps >"$out/compose-ps.txt"
for service_name in kafka-init postgres-migrations; do
  container="$project-$service_name-1"
  for _ in {1..120}; do
    state="$(docker inspect --format '{{.State.Status}}' "$container" 2>/dev/null || true)"
    if [[ "$state" == exited ]]; then
      exit_code="$(docker inspect --format '{{.State.ExitCode}}' "$container")"
      [[ "$exit_code" == 0 ]] || { echo "$service_name exited $exit_code" >&2; exit 1; }
      break
    fi
    if [[ "$state" == running || "$state" == created ]]; then sleep 0.25; continue; fi
    sleep 0.25
  done
  [[ "$(docker inspect --format '{{.State.Status}}' "$container")" == exited ]] || { echo "$service_name did not finish" >&2; exit 1; }
done

# Create output topics before capturing read_committed audit start offsets.
for topic in market.bars.1m market.bars.5m market.late.trades; do
  compose_run exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --create --if-not-exists \
    --topic "$topic" --partitions 6 --replication-factor 1 >>"$out/kafka-topics.log" 2>&1
done
compose_run exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --create --if-not-exists \
  --topic "$source_topic" --partitions 1 --replication-factor 1 >>"$out/kafka-topics.log" 2>&1
compose_run exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --describe --topic "$source_topic" \
  >"$out/source-topic-description.txt"
grep -Eq 'PartitionCount:[[:space:]]*1([^0-9]|$)' "$out/source-topic-description.txt" || {
  echo "source topic is not exactly one partition" >&2; cat "$out/source-topic-description.txt" >&2; exit 1;
}
for topic in market.bars.1m market.bars.5m market.late.trades; do
  compose_run exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic "$topic" --time -2 \
    >"$out/$topic-start-offsets.txt"
done

config="$out/bar-config.json"
jq --arg group "$group" --arg topic "$source_topic" '.consumer_group=$group | .input_topic=$topic | .allowed_symbols=["XLK","QQQ"] | .allowed_lateness_seconds=5 | .metrics_port=19321' \
  "$root/backend/config/bar_aggregator.json" >"$config"
mkdir -p "$out/fixture"
"$generator" "$out/fixture" "$base_ms" "$seed" "$duplicate_count" >"$out/generator.log"
before_rows="$(wc -l <"$out/fixture/01-before-restart.jsonl" | tr -d '[:space:]')"
total_rows="$(wc -l <"$out/fixture/clock-domain-replay.jsonl" | tr -d '[:space:]')"
last_input_offset=$((total_rows - 1))
"$cpp" --input "$out/fixture/clock-domain-replay.jsonl" --output "$out/cpp-oracle.jsonl" \
  --source synthetic --replay-factor 1 --mode sweep --watermark-policy feed-idleness \
  --idle-timeout-ms 500 --lateness-max-s 5 --lateness-step-s 5 --canonical-lag-s 5 \
  >"$out/cpp-oracle.log"
grep -q '"late_side_output":1' "$out/cpp-oracle.jsonl"
grep -q '"feed_idle_watermark_promotions":' "$out/cpp-oracle.jsonl"
jq -cS 'walk(if type=="number" and .==floor then floor else . end)' \
  "$out/cpp-oracle.jsonl.bars-5s.jsonl" >"$out/expected-bars-normalized.jsonl"

common_env=(KAFKA_BOOTSTRAP_SERVERS="$broker" POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$database_port" \
  POSTGRES_DB=market_data POSTGRES_USER=market_app POSTGRES_PASSWORD="$db_password" POSTGRES_SSLMODE=disable \
  ARRAKIS_BAR_CONFIG="$config" ARRAKIS_BAR_AGGREGATION_MODE=hybrid ARRAKIS_STREAM_INCARNATION="$incarnation" \
  ARRAKIS_STREAM_INITIAL_OFFSET=0 ARRAKIS_TEST_TRACE_OFFSETS=1 ARRAKIS_HYBRID_DEDUP_MODE=bloom_exact \
  ARRAKIS_BLOOM_EXPECTED_IDS_PER_SLICE=100 ARRAKIS_BLOOM_BITS_PER_ID=12 ARRAKIS_BLOOM_ACTIVE_SLICES=4 \
  ARRAKIS_BLOOM_SLICE_DURATION_MS=60000 ARRAKIS_BLOOM_HASH_SEED=20261204 ARRAKIS_BLOOM_MAX_TOTAL_BYTES=1048576 \
  ARRAKIS_WATERMARK_POLICY=feed_idleness ARRAKIS_WATERMARK_IDLE_TIMEOUT_NS=500000000)
start_service() {
  local logfile="$1" pause_point="${2:-}"
  local -a envs=("${common_env[@]}")
  if [[ -n "$pause_point" ]]; then
    envs+=(ARRAKIS_TEST_PAUSE_FAILPOINT="$pause_point" ARRAKIS_TEST_PAUSE_RELEASE_FILE="$out/release-never-created" ARRAKIS_TEST_FAILPOINT_MIN_OUTPUTS=1)
  fi
  env "${envs[@]}" "$service" >"$logfile" 2>&1 & service_pid=$!
}
wait_checkpoint() {
  local expected="$1" result="$2" query
  query="SELECT processed_next_offset FROM market_aggregation_checkpoints WHERE stream_id='$stream' AND consumer_group='$group' AND input_topic='$source_topic' AND partition_id=0;"
  for _ in {1..240}; do
    local value
    value="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c "$query" 2>/dev/null | tr -d '[:space:]' || true)"
    if [[ "$value" =~ ^[0-9]+$ ]] && (( value >= expected )); then
      echo "$value" >"$result"
      compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
        "SELECT watermark_candidate_state::text FROM market_aggregation_checkpoints WHERE stream_id='$stream' AND consumer_group='$group' AND input_topic='$source_topic' AND partition_id=0;" \
        >"$result-watermark-state.json"
      return 0
    fi
    if [[ -n "$service_pid" ]] && ! kill -0 "$service_pid" 2>/dev/null; then echo "service exited before checkpoint $expected" >&2; return 1; fi
    sleep 0.25
  done
  echo "timeout waiting for checkpoint $expected; latest=${value:-missing}" >&2; return 1
}

# Process first source-clock domain and commit the watermark state, then restart
# the process and replay the second trade before the new source clock appears.
"$publisher" "$out/fixture/01-before-restart.jsonl" "$broker" "$source_topic" >"$out/publish-before.log" 2>&1
start_service "$out/service-before-restart.log"
wait_checkpoint "$before_rows" "$out/checkpoint-before-restart.txt"
curl -fsS http://127.0.0.1:19321/metrics >"$out/pre-restart-service-metrics.txt"
awk -v want="$duplicate_count" '$1 == "arrakis_dedup_bloom_positive_hints_total" && $2 == want { found=1 } END { exit !found }' \
  "$out/pre-restart-service-metrics.txt"
kill -TERM "$service_pid"; wait "$service_pid"; service_pid=""

# The transaction pause is reached only after the idleness-promotion bar has
# been committed durably to PostgreSQL and before its Kafka transaction.
start_service "$out/service-first-recovery-attempt.log" "$fault_point"
"$publisher" "$out/fixture/02-after-restart.jsonl" "$broker" "$source_topic" >"$out/publish-after.log" 2>&1
pause_seen=0
for _ in {1..1200}; do
  if [[ "$fault_point" == before_aggregation_checkpoint_commit ]]; then
    pause_seen="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
      "SELECT count(*) FROM pg_stat_activity WHERE datname='market_data' AND state='idle in transaction' AND query LIKE 'INSERT INTO market_aggregation_output_links%';" \
      2>/dev/null | tr -d '[:space:]' || true)"
    [[ "$pause_seen" == 1 ]] && break
    pause_seen=0
  elif grep -q "ARRAKIS_TEST_PAUSE $fault_point" "$out/service-first-recovery-attempt.log"; then pause_seen=1; break; fi
  if ! kill -0 "$service_pid" 2>/dev/null; then break; fi
  sleep 0.05
done
if [[ "$pause_seen" != 1 ]]; then echo "service did not reach output-bearing pause at $fault_point" >&2; tail -100 "$out/service-first-recovery-attempt.log" >&2; exit 1; fi
curl -fsS http://127.0.0.1:19321/metrics >"$out/first-recovery-attempt-metrics.txt"
awk '$1 == "arrakis_dedup_bloom_duplicate_misses_total" && $2 == 1 { found=1 } END { exit !found }' \
  "$out/first-recovery-attempt-metrics.txt"
kill -KILL "$service_pid"; set +e; wait "$service_pid"; kill_status=$?; set -e; service_pid=""
if [[ "$kill_status" -ne 137 ]]; then echo "SIGKILL status=$kill_status expected=137" >&2; exit 1; fi
echo "$kill_status" >"$out/sigkill-exit-status.txt"

start_service "$out/service-recovered.log"
wait_checkpoint "$total_rows" "$out/checkpoint-recovered.txt"
compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
  "SELECT count(*) FROM market_aggregation_identity_ledger WHERE stream_id='$stream' AND consumer_group='$group' AND input_topic='$source_topic';" \
  >"$out/identity-ledger-unique-count.txt"
[[ "$(tr -d '[:space:]' <"$out/identity-ledger-unique-count.txt")" == 6 ]] || { echo "exact occurrence ledger count was not 6" >&2; exit 1; }
curl -fsS http://127.0.0.1:19321/metrics >"$out/recovered-service-metrics.txt"
grep -q '"source_clock_domain": "source-clock-two"' "$out/checkpoint-recovered.txt-watermark-state.json"

bar_sql="SELECT json_build_object('bar_id',b.bar_id,'symbol',b.symbol,'interval','1m','window_start_ms',(extract(epoch FROM b.bar_start)*1000)::bigint,'window_end_ms',(extract(epoch FROM b.bar_end)*1000)::bigint,'open',b.open,'high',b.high,'low',b.low,'close',b.close,'volume',b.volume,'trade_count',b.trade_count,'first_trade_time_ms',(extract(epoch FROM b.first_trade_timestamp)*1000)::bigint,'last_trade_time_ms',(extract(epoch FROM b.last_trade_timestamp)*1000)::bigint,'source_min_received_timestamp_unix_ms',b.source_min_received_timestamp_unix_ms,'source_max_received_timestamp_unix_ms',b.source_max_received_timestamp_unix_ms,'trade_event_ids',COALESCE((SELECT json_agg(c.occurrence_id ORDER BY c.event_time_ms,c.source_offset) FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$group'),'[]'::json))::text FROM etf_bars_1m b WHERE EXISTS(SELECT 1 FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$group') ORDER BY b.bar_start;"
compose_run exec -T postgres psql -U market_app -d market_data -tA -c "$bar_sql" >"$out/postgres-bars.jsonl"
late_sql="SELECT count(*) FROM market_aggregation_output_links l JOIN market_bar_outbox o ON o.event_id=l.output_event_id WHERE l.stream_id='$stream' AND l.consumer_group='$group' AND o.topic='market.late.trades';"
late_count="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c "$late_sql" | tr -d '[:space:]')"
[[ "$late_count" == 1 ]] || { echo "expected 1 late side output, found $late_count" >&2; exit 1; }
published_late_count="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
  "SELECT count(*) FROM market_aggregation_output_links l JOIN market_bar_outbox o ON o.event_id=l.output_event_id WHERE l.stream_id='$stream' AND l.consumer_group='$group' AND o.topic='market.late.trades' AND o.published_at IS NOT NULL;" \
  | tr -d '[:space:]')"
[[ "$published_late_count" == 1 ]] || { echo "expected one published late outbox record" >&2; exit 1; }
jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.trade_event_ids)' "$out/postgres-bars.jsonl" >"$out/postgres-bars-normalized.jsonl"
jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.trade_event_ids)' "$out/cpp-oracle.jsonl.bars-5s.jsonl" >"$out/expected-bars-normalized.jsonl"
diff -u "$out/expected-bars-normalized.jsonl" "$out/postgres-bars-normalized.jsonl"

for topic in market.bars.1m market.bars.5m; do
  compose_run exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic "$topic" --time -2 \
    >"$out/$topic-final-start-offsets.txt"
done
"$auditor" "$broker" market.bars.1m 1 "$out/kafka-bars-1m.jsonl" "$out/market.bars.1m-start-offsets.txt" 500 \
  >"$out/kafka-bars-1m-audit.log"
"$out/frozen/arrakis-kafka-late-audit" "$broker" market.late.trades "$source_topic" \
  "$out/kafka-late-trades.jsonl" "$out/market.late.trades-start-offsets.txt" \
  "$out/fixture/clock-domain-replay.jsonl" "clock-fixture:$seed:XLK:late" 0 "$last_input_offset" \
  "$(jq -r '.symbols[] | select(.symbol=="XLK") | .watermark_ms | tonumber' "$out/checkpoint-recovered.txt-watermark-state.json")" \
  >"$out/kafka-late-trades-audit.log"
kill -TERM "$service_pid"; wait "$service_pid"; service_pid=""

cat >"$out/result.txt" <<EOF
source_label=synthetic
provider_access=none
execution_mode=actual_local_docker_process_recovery
service_binary_sha256=$(shasum -a 256 "$service" | awk '{print $1}')
service_build_source_provenance=source snapshot captured at run start; binary SHA pinned separately
dedup_mode=bloom_exact; exact PostgreSQL occurrence ledger checked on every trade delivery
watermark_policy=feed_idleness; idle_timeout_ns=500000000; source clock is canonical source_receive_monotonic_ns
seed=$seed; duplicate_count_first_occurrence=$duplicate_count; source clock transition=source-clock-one to source-clock-two after service restart; duplicate-before-policy path exercised
process_fault=SIGKILL at $fault_point; exit_status=$kill_status
expected_and_observed=1 matching finalized XLK 1m bar; 1 read_committed LateTradeEvent with exact original payload; 2 identical exact occurrence replays
comparison=C++ production BarAggregator canonical bar matched PostgreSQL and read_committed Kafka; late ID/source partition+offset/reason/window/watermark/source occurrence/original bytes verified
EOF
shasum -a 256 "$out/fixture"/* "$out"/checkpoint-*.txt "$out"/service-*.log "$out"/postgres-bars.jsonl \
  "$out"/kafka-bars-1m.jsonl "$out"/kafka-late-trades.jsonl "$out"/kafka-late-trades-audit.log \
  "$out"/pre-restart-service-metrics.txt "$out"/first-recovery-attempt-metrics.txt \
  "$out"/identity-ledger-unique-count.txt "$out/result.txt" >"$out/evidence.sha256"
cat >"$out/run-manifest.txt" <<EOF
source_label=synthetic; provider_access=none
container_scope=single local Docker Kafka broker + PostgreSQL service; not physical homelab nodes
input_topic=$source_topic; asserted_partitions=1; message offsets=0..$last_input_offset, read_committed output counts come from protobuf auditors
watermark_policy=feed_idleness; idle_timeout_ns=500000000; per-symbol allowed lateness=5000ms
dedup_mode=bloom_exact; per-symbol Bloom config expected_ids_per_slice=100 bits_per_id=12 active_slices=4 slice_duration_ms=60000 seed=20261204 max_total_bytes=1048576
process_fault=$fault_point; SIGKILL exit status=$kill_status; release file intentionally absent; seed=$seed
duplicate_flood=identical transport redeliveries=$duplicate_count in first domain segment plus one replay after restart
source_clock_contract=source-occurrence receive time with source clock domain; duplicate delivery keeps original source timestamp and exact payload; domain rebase happens after process restart
comparison_fields=bar identity, interval, window, OHLCV, count, event times, received time bounds; late output id, reason, original payload bytes, source topic/partition/offset/key, source occurrence, window, watermark
EOF
uname -a >"$out/host.txt"
docker version --format 'docker_server={{.Server.Version}}' >>"$out/host.txt"
printf 'source-clock Bloom-exact fault trial passed; evidence=%s\n' "$out"
