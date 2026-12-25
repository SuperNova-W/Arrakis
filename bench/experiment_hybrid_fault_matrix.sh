#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
dry_run=0
if [[ "${1:-}" == "--dry-run" ]]; then dry_run=1; shift; fi
binary_bundle=""
if [[ "${1:-}" == "--binaries" ]]; then
  [[ $# -ge 3 ]] || { echo "usage: $0 [--dry-run] [--binaries PINNED_BUNDLE] NEW_ARTIFACT_DIR [TRIALS=10] [SEED_BASE=2026120400] [BROKER_RESTART_EVERY=0]" >&2; exit 2; }
  binary_bundle="$2"; shift 2
fi
if [[ $# -lt 1 || $# -gt 4 ]]; then echo "usage: $0 [--dry-run] [--binaries PINNED_BUNDLE] NEW_ARTIFACT_DIR [TRIALS=10] [SEED_BASE=2026120400] [BROKER_RESTART_EVERY=0]" >&2; exit 2; fi
out="$1"
trials="${2:-10}"
seed_base="${3:-2026120400}"
broker_restart_every="${4:-0}"
export_broker_logs="${FAULT_CAMPAIGN_EXPORT_BROKER_LOGS:-0}"
[[ "$trials" =~ ^[1-9][0-9]*$ && "$trials" -le 1000 && "$seed_base" =~ ^[0-9]+$ &&
   "$broker_restart_every" =~ ^[0-9]+$ && "$broker_restart_every" -le 1000 &&
   "${CHAOS_NETWORK_CYCLES:-0}" =~ ^[0-5]$ && "${CHAOS_OUTAGE_MS:-500}" =~ ^[1-9][0-9]*$ &&
   "${CHAOS_PACKET_PARTITION_CYCLES:-0}" =~ ^[0-5]$ &&
   "${CHAOS_PACKET_OUTAGE_MS:-500}" =~ ^[1-9][0-9]*$ && "${CHAOS_PACKET_OUTAGE_MS:-500}" -le 5000 &&
   "${CHAOS_OUTAGE_MS:-500}" -le 5000 && "${CHAOS_DUPLICATE_COUNT:-0}" =~ ^[0-9]+$ &&
   "${CHAOS_DUPLICATE_COUNT:-0}" -le 1000 && "${CHAOS_CLOCK_SKEW_MS:-0}" =~ ^[0-9]+$ &&
   "${CHAOS_CLOCK_SKEW_MS:-0}" -le 4000 && "${FAULT_CAMPAIGN_RANDOMIZE:-0}" =~ ^[01]$ &&
   ( -z "${CHAOS_FIXED_SEED:-}" || "${CHAOS_FIXED_SEED}" =~ ^[0-9]+$ ) &&
   "$export_broker_logs" =~ ^[01]$ &&
   ( -z "${CHAOS_FAULT_POINT:-}" || "${CHAOS_FAULT_POINT}" =~ ^(before_aggregation_checkpoint_commit|after_aggregation_checkpoint_commit_before_kafka_tx|after_kafka_transaction_commit_before_pg_mark)$ ) ]] || {
  echo "TRIALS must be 1..1000; SEED_BASE and BROKER_RESTART_EVERY must be nonnegative" >&2; exit 2;
}
if [[ -e "$out" ]]; then echo "refusing to overwrite artifact path: $out" >&2; exit 2; fi
if [[ "$dry_run" == 1 ]]; then
  cat <<EOF
DRY RUN ONLY; no directories, containers, networks, or evidence files created.
planned_fault_matrix=$out
process_fault_trials=$trials (exactly $trials SIGKILL trials; property tests are separate)
seed_base=$seed_base; broker_restart_every=$broker_restart_every
chaos_network_cycles=${CHAOS_NETWORK_CYCLES:-0}; chaos_outage_ms=${CHAOS_OUTAGE_MS:-500}
packet_partition_cycles=${CHAOS_PACKET_PARTITION_CYCLES:-0}; packet_outage_ms=${CHAOS_PACKET_OUTAGE_MS:-500}
packet_fault_scope=only Kafka container in this run's labeled Compose project; NET_ADMIN is added only to that service
chaos_duplicate_count=${CHAOS_DUPLICATE_COUNT:-0} (0 keeps seeded 1..20 duplicate deliveries)
chaos_clock_skew_ms=${CHAOS_CLOCK_SKEW_MS:-0} (subtracts this offset from source-clock-two monotonic readings)
fault_campaign_randomize=${FAULT_CAMPAIGN_RANDOMIZE:-0} (seeded per-trial sampling of bounded chaos controls and SIGKILL points)
export_broker_logs=$export_broker_logs (owned Kafka logs copied before Compose teardown)
binary_bundle=${binary_bundle:-build-at-run-time}; completeness_audit=enabled
planned resources: unique Docker Compose project arrakis-fault-matrix-<UTC timestamp>-<pid>,
  its labeled default network, Kafka and PostgreSQL containers, and named volumes only.
planned cleanup: stop only that Compose project with down -v --remove-orphans;
  packet qdisc is removed inside only its labeled Kafka container before teardown.
planned correctness audits: existing PostgreSQL identity/checkpoint comparisons plus
  read_committed protobuf bar audit, exact late-payload audit, and per-trial completeness audit.
fault_campaign_randomize=${FAULT_CAMPAIGN_RANDOMIZE:-0}; binary_bundle=${binary_bundle:-build-at-run-time}
planned commands:
  ./bench/experiment_hybrid_fault_matrix.sh '$out' $trials $seed_base $broker_restart_every
  CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 ./bench/experiment_hybrid_fault_matrix.sh '$out-chaos' 3 $seed_base $broker_restart_every
  CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 ./bench/experiment_hybrid_fault_matrix.sh '$out-chaos-dup' 3 $seed_base $broker_restart_every
  CHAOS_CLOCK_SKEW_MS=4000 CHAOS_DUPLICATE_COUNT=128 ./bench/experiment_hybrid_fault_matrix.sh '$out-chaos-skew' 3 $seed_base $broker_restart_every
EOF
  exit 0
fi
mkdir -p "$out"; out="$(cd "$out" && pwd)"

build="$root/backend/build/v2-late"
experiment_build="$root/backend/build/v2-experiments"
audit_build="$experiment_build/kafka-audit"
if [[ -n "$binary_bundle" ]]; then
  build="$binary_bundle"
  experiment_build="$binary_bundle"
  audit_build="$binary_bundle"
fi
for binary in "$build/bar-aggregator" "$experiment_build/arrakis-streaming-experiments" \
  "$experiment_build/arrakis-generate-clock-domain-fixture" "$audit_build/arrakis-kafka-trace-publisher" \
  "$audit_build/arrakis-kafka-bar-audit" "$audit_build/arrakis-kafka-late-batch-audit" \
  "$build/aggregation-completeness-auditor"; do
  [[ -x "$binary" ]] || { echo "missing executable: $binary" >&2; exit 2; }
done

compose="$root/backend/docker-compose.yml"
compose_files=(-f "$compose")
if (( ${CHAOS_PACKET_PARTITION_CYCLES:-0} > 0 || ${FAULT_CAMPAIGN_RANDOMIZE:-0} == 1 )); then
  packet_override="$out/packet-partition.compose.yml"
  cat >"$packet_override" <<'EOF'
services:
  kafka:
    cap_add:
      - NET_ADMIN
EOF
  compose_files+=(-f "$packet_override")
fi
suffix="$(date -u +%Y%m%d%H%M%S)-$$"
project="arrakis-fault-matrix-$suffix"
internal_port=$((43500 + $$ % 300))
external_port=$((internal_port + 2))
database_port=$((internal_port + 1000))
db_password=arrakis-local-dev-only
source_topic="market.matrix.raw.$suffix"
group="arrakis-fault-matrix-$suffix"
broker="localhost:$external_port"
base_ms=1893456000000
run_started_epoch="$(date +%s)"
service_pid=""
stack_started=0
chaos_network=""
chaos_kafka=""
chaos_disconnected=0
packet_qdisc_active=0
packet_interface=eth0
broker_logs_exported=0

mkdir -p "$out/frozen" "$out/source-snapshot" "$out/trials"
if [[ -n "$binary_bundle" ]]; then
  for name in bar-aggregator arrakis-streaming-experiments arrakis-generate-clock-domain-fixture \
    arrakis-kafka-trace-publisher arrakis-kafka-bar-audit arrakis-kafka-late-batch-audit \
    aggregation-completeness-auditor; do cp -p "$binary_bundle/$name" "$out/frozen/$name"; done
  if [[ -d "$binary_bundle/source-snapshot" ]]; then
    cp -pR "$binary_bundle/source-snapshot/." "$out/source-snapshot/"
  fi
else
  cp -p "$build/bar-aggregator" "$out/frozen/bar-aggregator"
  cp -p "$experiment_build/arrakis-streaming-experiments" "$out/frozen/arrakis-streaming-experiments"
  cp -p "$experiment_build/arrakis-generate-clock-domain-fixture" "$out/frozen/arrakis-generate-clock-domain-fixture"
  cp -p "$audit_build/arrakis-kafka-trace-publisher" "$out/frozen/arrakis-kafka-trace-publisher"
  cp -p "$audit_build/arrakis-kafka-bar-audit" "$out/frozen/arrakis-kafka-bar-audit"
  cp -p "$audit_build/arrakis-kafka-late-batch-audit" "$out/frozen/arrakis-kafka-late-batch-audit"
  cp -p "$build/aggregation-completeness-auditor" "$out/frozen/aggregation-completeness-auditor"
  cp -p "$root/backend/services/bar_aggregator/src/main.cpp" "$out/source-snapshot/bar_aggregator_main.cpp"
  cp -p "$root/backend/services/bar_aggregator/src/aggregation.cpp" "$out/source-snapshot/aggregation.cpp"
  cp -p "$root/backend/services/bar_aggregator/include/arrakis/bar_aggregator/aggregation.hpp" "$out/source-snapshot/aggregation.hpp"
  cp -p "$root/backend/include/arrakis/streaming/dedup_filter.hpp" "$out/source-snapshot/dedup_filter.hpp"
  cp -p "$root/backend/include/arrakis/streaming/watermark.hpp" "$out/source-snapshot/watermark.hpp"
  cp -p "$root/backend/libs/database/src/postgres.cpp" "$out/source-snapshot/postgres.cpp"
  cp -p "$root/backend/config/bar_aggregator.json" "$out/source-snapshot/bar_aggregator.json"
  cp -p "$0" "$out/source-snapshot/experiment_hybrid_fault_matrix.sh"
fi
find "$out/frozen" "$out/source-snapshot" -type f -print | LC_ALL=C sort |
  while IFS= read -r path; do shasum -a 256 "$path"; done >"$out/frozen-and-snapshot.sha256"

service="$out/frozen/bar-aggregator"
generator="$out/frozen/arrakis-generate-clock-domain-fixture"
cpp="$out/frozen/arrakis-streaming-experiments"
publisher="$out/frozen/arrakis-kafka-trace-publisher"
bar_audit="$out/frozen/arrakis-kafka-bar-audit"
late_audit="$out/frozen/arrakis-kafka-late-batch-audit"
completeness_audit="$out/frozen/aggregation-completeness-auditor"

compose_run() {
  KAFKA_INTERNAL_HOST_PORT="$internal_port" KAFKA_EXTERNAL_HOST_PORT="$external_port" \
    POSTGRES_HOST_PORT="$database_port" POSTGRES_DB=market_data POSTGRES_USER=market_app \
    POSTGRES_PASSWORD="$db_password" docker compose -p "$project" "${compose_files[@]}" "$@"
}
cleanup() {
  if [[ -n "$service_pid" ]] && kill -0 "$service_pid" 2>/dev/null; then
    kill -TERM "$service_pid" 2>/dev/null || true; wait "$service_pid" 2>/dev/null || true
  fi
  if [[ "$chaos_disconnected" == 1 && -n "$chaos_network" && -n "$chaos_kafka" ]]; then
    docker network connect --alias kafka --alias "$project-kafka-1" "$chaos_network" "$chaos_kafka" >>"$out/network-chaos-cleanup.log" 2>&1 || true
    chaos_disconnected=0
  fi
  if [[ "$packet_qdisc_active" == 1 && -n "$chaos_kafka" ]]; then
    docker exec -u 0 "$chaos_kafka" tc qdisc del dev "$packet_interface" root >>"$out/packet-chaos-cleanup.log" 2>&1 || true
    packet_qdisc_active=0
  fi
  if [[ "$stack_started" == 1 && "$export_broker_logs" == 1 && "$broker_logs_exported" == 0 ]]; then
    compose_run logs --no-color kafka >"$out/kafka-broker.log" 2>&1 || true
    broker_logs_exported=1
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
    sleep 0.25
  done
  [[ "$(docker inspect --format '{{.State.Status}}' "$container")" == exited ]] || { echo "$service_name did not finish" >&2; exit 1; }
done

for topic in market.bars.1m market.bars.5m market.late.trades; do
  compose_run exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --create --if-not-exists \
    --topic "$topic" --partitions 6 --replication-factor 1 >>"$out/kafka-topics.log" 2>&1
  compose_run exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic "$topic" --time -2 \
    >"$out/$topic-start-offsets.txt"
done

if (( ${CHAOS_NETWORK_CYCLES:-0} > 0 || ${FAULT_CAMPAIGN_RANDOMIZE:-0} == 1 )); then
  chaos_kafka="$(compose_run ps -q kafka)"
  [[ -n "$chaos_kafka" ]] || { echo "owned Kafka container lookup failed" >&2; exit 1; }
  # Resolve the network from the owned container and verify its Compose project label.
  chaos_network="$(docker inspect --format '{{range $name, $cfg := .NetworkSettings.Networks}}{{println $name}}{{end}}' "$chaos_kafka" | head -n 1)"
  [[ -n "$chaos_network" ]] || { echo "owned Compose network lookup failed" >&2; exit 1; }
  [[ "$(docker network inspect -f '{{index .Labels "com.docker.compose.project"}}' "$chaos_network")" == "$project" ]] || {
    echo "refusing network fault: selected network is not labeled for this run" >&2; exit 1;
  }
  [[ "$(docker inspect -f '{{index .Config.Labels "com.docker.compose.project"}}' "$chaos_kafka")" == "$project" ]] || {
    echo "refusing network fault: Kafka container is not labeled for this run" >&2; exit 1;
  }
fi
if (( ${CHAOS_PACKET_PARTITION_CYCLES:-0} > 0 || ${FAULT_CAMPAIGN_RANDOMIZE:-0} == 1 )); then
  chaos_kafka="$(compose_run ps -q kafka)"
  [[ -n "$chaos_kafka" ]] || { echo "owned Kafka container lookup failed for packet chaos" >&2; exit 1; }
  [[ "$(docker inspect -f '{{index .Config.Labels "com.docker.compose.project"}}' "$chaos_kafka")" == "$project" ]] || {
    echo "refusing packet fault: Kafka container is not labeled for this run" >&2; exit 1;
  }
  if ! docker exec -u 0 "$chaos_kafka" sh -c 'command -v tc >/dev/null 2>&1'; then
    # The pinned Bitnami Kafka image is Debian 12 but does not ship iproute2.
    # Install it only inside this run-owned Kafka container, which alone has
    # NET_ADMIN from the Compose override above.
    docker exec -u 0 "$chaos_kafka" sh -c \
      'apt-get update && apt-get install -y --no-install-recommends iproute2' \
      >"$out/packet-tc-install.log" 2>&1
  fi
  docker exec -u 0 "$chaos_kafka" tc -V >"$out/packet-tc-version.txt"
  docker exec "$chaos_kafka" sh -c "ip -o link show dev $packet_interface" >"$out/packet-interface.txt"
  docker exec "$chaos_kafka" tc qdisc show dev "$packet_interface" >"$out/packet-qdisc-before.txt"
fi
compose_run exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --create --if-not-exists \
  --topic "$source_topic" --partitions 1 --replication-factor 1 >>"$out/kafka-topics.log" 2>&1
compose_run exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 --describe --topic "$source_topic" \
  >"$out/source-topic-description.txt"
grep -Eq 'PartitionCount:[[:space:]]*1([^0-9]|$)' "$out/source-topic-description.txt" || {
  echo "source topic is not exactly one partition" >&2; cat "$out/source-topic-description.txt" >&2; exit 1;
}

: >"$out/expected-bars.jsonl"
: >"$out/postgres-bars.jsonl"
: >"$out/all-input-traces.jsonl"
: >"$out/late-expectations.jsonl"
: >"$out/trial-summary.tsv"
printf 'trial\tseed\tduplicate_deliveries\tbloom_positive_hints_before_restart\texact_duplicate_events_before_restart\tfault_point\tbroker_restart\texact_duplicate_events_after_restart\tbloom_positive_hints_after_restart\tbloom_negative_exact_duplicate_misses_after_restart\tsource_start_offset\tSIGKILL_exit\tstatus\tnetwork_cycles\tpacket_cycles\tclock_skew_ms\tnetwork_outage_ms\tpacket_outage_ms\n' >"$out/trial-summary.tsv"

wait_checkpoint() {
  local expected="$1" stream="$2" trial_group="$3" destination="$4" query value
  query="SELECT processed_next_offset FROM market_aggregation_checkpoints WHERE stream_id='$stream' AND consumer_group='$trial_group' AND input_topic='$source_topic' AND partition_id=0;"
  for _ in {1..240}; do
    value="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c "$query" 2>/dev/null | tr -d '[:space:]' || true)"
    if [[ "$value" =~ ^[0-9]+$ ]] && (( value >= expected )); then
      echo "$value" >"$destination"
      compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
        "SELECT watermark_candidate_state::text FROM market_aggregation_checkpoints WHERE stream_id='$stream' AND consumer_group='$trial_group' AND input_topic='$source_topic' AND partition_id=0;" \
        >"$destination-watermark-state.json"
      return 0
    fi
    if [[ -n "$service_pid" ]] && ! kill -0 "$service_pid" 2>/dev/null; then
      echo "service exited before trial checkpoint $expected" >&2; return 1
    fi
    sleep 0.25
  done
  echo "timeout waiting for trial checkpoint $expected; latest=${value:-missing}" >&2; return 1
}

sample_mod() { printf '%s\n' "$1:$2" | cksum | awk -v n="$3" '{print $1 % n}'; }
for trial in $(seq 1 "$trials"); do
  seed=$((seed_base + trial))
  fixture_seed="$seed"
  if [[ -n "${CHAOS_FIXED_SEED:-}" ]]; then
    seed="$CHAOS_FIXED_SEED"
    fixture_seed=$((seed + trial))
  fi
  duplicate_count=$((1 + seed % 20))
  network_cycles=${CHAOS_NETWORK_CYCLES:-0}
  packet_cycles=${CHAOS_PACKET_PARTITION_CYCLES:-0}
  outage_ms=${CHAOS_OUTAGE_MS:-500}
  packet_outage_ms=${CHAOS_PACKET_OUTAGE_MS:-500}
  clock_skew_ms=${CHAOS_CLOCK_SKEW_MS:-0}
  case $((seed % 3)) in
    0) fault_point=before_aggregation_checkpoint_commit ;;
    1) fault_point=after_aggregation_checkpoint_commit_before_kafka_tx ;;
    2) fault_point=after_kafka_transaction_commit_before_pg_mark ;;
  esac
  broker_restart=0
  if (( broker_restart_every > 0 )); then
    if (( trial % broker_restart_every == 0 )); then broker_restart=1; fi
  fi
  if (( ${FAULT_CAMPAIGN_RANDOMIZE:-0} == 1 )); then
    duplicate_count=$(sample_mod "$seed" duplicate 1001)
    network_cycles=$(sample_mod "$seed" network 6)
    packet_cycles=$(sample_mod "$seed" packet 6)
    outage_ms=$((100 + $(sample_mod "$seed" outage 901)))
    packet_outage_ms=$((100 + $(sample_mod "$seed" packet_outage 901)))
    clock_skew_ms=$(sample_mod "$seed" clock_skew 4001)
    broker_restart=$(sample_mod "$seed" broker_restart 2)
    case $(sample_mod "$seed" fault_point 3) in
      0) fault_point=before_aggregation_checkpoint_commit ;;
      1) fault_point=after_aggregation_checkpoint_commit_before_kafka_tx ;;
      2) fault_point=after_kafka_transaction_commit_before_pg_mark ;;
    esac
  fi
  if (( ${CHAOS_DUPLICATE_COUNT:-0} > 0 )); then duplicate_count="$CHAOS_DUPLICATE_COUNT"; fi
  if [[ -n "${CHAOS_FAULT_POINT:-}" ]]; then fault_point="$CHAOS_FAULT_POINT"; fi
  inc="matrix-$suffix-$trial"
  trial_group="$group"
  stream="arrakis-bar-aggregator-v2:$inc"
  trace_port=19322
  trial_dir="$out/trials/$(printf '%04d' "$trial")"
  mkdir -p "$trial_dir/fixture"
  base=$((base_ms + trial * 300000))

  offset_row="$(compose_run exec -T kafka kafka-get-offsets.sh --bootstrap-server kafka:9092 --topic "$source_topic" --time -1)"
  source_start_offset="${offset_row##*:}"
  [[ "$source_start_offset" =~ ^[0-9]+$ ]] || { echo "invalid Kafka start offset: $offset_row" >&2; exit 1; }
  jq --arg group "$trial_group" --arg topic "$source_topic" --argjson metrics "$trace_port" \
    '.consumer_group=$group | .input_topic=$topic | .allowed_symbols=["XLK","QQQ"] | .allowed_lateness_seconds=5 | .metrics_port=$metrics' \
    "$root/backend/config/bar_aggregator.json" >"$trial_dir/bar-config.json"
  "$generator" "$trial_dir/fixture" "$base" "$fixture_seed" "$duplicate_count" >"$trial_dir/generator.log"
  if (( clock_skew_ms > 0 )); then
    skew_ns=$((clock_skew_ms * 1000000))
    for fixture in 01-before-restart.jsonl 02-after-restart.jsonl clock-domain-replay.jsonl; do
      jq -c --argjson skew_ns "$skew_ns" \
        'if .source_clock_domain == "source-clock-two" then .source_receive_monotonic_ns = (if .source_receive_monotonic_ns >= $skew_ns then .source_receive_monotonic_ns - $skew_ns else 0 end) else . end' \
        "$trial_dir/fixture/$fixture" >"$trial_dir/fixture/$fixture.skewed"
      mv "$trial_dir/fixture/$fixture.skewed" "$trial_dir/fixture/$fixture"
    done
  fi
  before_rows="$(wc -l <"$trial_dir/fixture/01-before-restart.jsonl" | tr -d '[:space:]')"
  total_rows="$(wc -l <"$trial_dir/fixture/clock-domain-replay.jsonl" | tr -d '[:space:]')"
  last_source_offset=$((source_start_offset + total_rows - 1))
  "$cpp" --input "$trial_dir/fixture/clock-domain-replay.jsonl" --output "$trial_dir/cpp-oracle.jsonl" \
    --source synthetic --replay-factor 1 --mode sweep --watermark-policy feed-idleness \
    --idle-timeout-ms 500 --lateness-max-s 5 --lateness-step-s 5 --canonical-lag-s 5 --bloom-fpr-queries 0 \
    >"$trial_dir/cpp-oracle.log"
  [[ "$(wc -l <"$trial_dir/cpp-oracle.jsonl.bars-5s.jsonl" | tr -d '[:space:]')" == 1 ]] || {
    echo "trial $trial C++ oracle did not produce exactly one expected bar" >&2; exit 1;
  }
  cat "$trial_dir/cpp-oracle.jsonl.bars-5s.jsonl" >>"$out/expected-bars.jsonl"
  cat "$trial_dir/fixture/clock-domain-replay.jsonl" >>"$out/all-input-traces.jsonl"
  jq -r '.occurrence_id' "$trial_dir/fixture/clock-domain-replay.jsonl" | sort -u >"$trial_dir/expected-occurrence-ids.txt"
  jq -n --argjson trial "$trial" --argjson seed "$seed" --argjson fixture_seed "$fixture_seed" --arg fault "$fault_point" \
    --argjson broker_restart "$broker_restart" --argjson network_cycles "$network_cycles" \
    --argjson outage_ms "$outage_ms" --argjson packet_cycles "$packet_cycles" \
    --argjson packet_outage_ms "$packet_outage_ms" --argjson duplicates "$duplicate_count" \
    --argjson clock_skew_ms "$clock_skew_ms" \
    '{trial:$trial,seed:$seed,fixture_seed:$fixture_seed,fault_point:$fault,broker_restart:$broker_restart,network_disconnect_cycles:$network_cycles,network_outage_ms:$outage_ms,packet_partition_cycles:$packet_cycles,packet_outage_ms:$packet_outage_ms,duplicate_deliveries:$duplicates,clock_skew_ms:$clock_skew_ms,out_of_order_input:true}' \
    >"$trial_dir/sampled-parameters.json"

  common_env=(KAFKA_BOOTSTRAP_SERVERS="$broker" POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$database_port" \
    POSTGRES_DB=market_data POSTGRES_USER=market_app POSTGRES_PASSWORD="$db_password" POSTGRES_SSLMODE=disable \
    ARRAKIS_BAR_CONFIG="$trial_dir/bar-config.json" ARRAKIS_BAR_AGGREGATION_MODE=hybrid ARRAKIS_STREAM_INCARNATION="$inc" \
    ARRAKIS_STREAM_INITIAL_OFFSET="$source_start_offset" ARRAKIS_TEST_TRACE_OFFSETS=1 ARRAKIS_HYBRID_DEDUP_MODE=bloom_exact \
    ARRAKIS_BLOOM_EXPECTED_IDS_PER_SLICE=100 ARRAKIS_BLOOM_BITS_PER_ID=12 ARRAKIS_BLOOM_ACTIVE_SLICES=4 \
    ARRAKIS_BLOOM_SLICE_DURATION_MS=60000 ARRAKIS_BLOOM_HASH_SEED="$seed" ARRAKIS_BLOOM_MAX_TOTAL_BYTES=1048576 \
    ARRAKIS_WATERMARK_POLICY=feed_idleness ARRAKIS_WATERMARK_IDLE_TIMEOUT_NS=500000000)
  start_service() {
    local log="$1" pause="${2:-}"
    local -a envs=("${common_env[@]}")
    if [[ -n "$pause" ]]; then
      envs+=(ARRAKIS_TEST_PAUSE_FAILPOINT="$pause" ARRAKIS_TEST_PAUSE_RELEASE_FILE="$trial_dir/release-never-created" ARRAKIS_TEST_FAILPOINT_MIN_OUTPUTS=1)
    fi
    env "${envs[@]}" "$service" >"$log" 2>&1 & service_pid=$!
  }

  "$publisher" "$trial_dir/fixture/01-before-restart.jsonl" "$broker" "$source_topic" >"$trial_dir/publish-before.log" 2>&1
  start_service "$trial_dir/service-before-restart.log"
  if (( network_cycles > 0 )); then
    # Wait until the host-side service has consumed and durably checkpointed
    # one record before disconnecting Kafka. Otherwise the cycles can race
    # consumer-group assignment and only test startup under an outage.
    wait_checkpoint "$((source_start_offset + 1))" "$stream" "$trial_group" \
      "$trial_dir/pre-chaos-connectivity-checkpoint.txt"
    for cycle in $(seq 1 "$network_cycles"); do
      printf 'cycle=%s action=disconnect container=%s network=%s outage_ms=%s\n' "$cycle" "$chaos_kafka" "$chaos_network" "$outage_ms" >>"$trial_dir/network-partition.log"
      docker network disconnect "$chaos_network" "$chaos_kafka" >>"$trial_dir/network-partition.log" 2>&1
      chaos_disconnected=1
      sleep "$(awk -v ms="$outage_ms" 'BEGIN { printf "%.3f", ms/1000 }')"
      docker network connect --alias kafka --alias "$project-kafka-1" "$chaos_network" "$chaos_kafka" >>"$trial_dir/network-partition.log" 2>&1
      chaos_disconnected=0
      # Bounded reconnect storm: each cycle waits until the owned broker is resolvable/healthy.
      for attempt in {1..40}; do
        if compose_run exec -T kafka kafka-broker-api-versions.sh --bootstrap-server kafka:9092 >/dev/null 2>&1; then break; fi
        sleep 0.25
      done
      compose_run exec -T kafka kafka-broker-api-versions.sh --bootstrap-server kafka:9092 >/dev/null 2>&1 || {
        echo "owned broker failed health check after network reconnect cycle $cycle" >&2; exit 1;
      }
    done
  fi
  if (( packet_cycles > 0 )); then
    for cycle in $(seq 1 "$packet_cycles"); do
      printf 'cycle=%s action=tc-netem-loss-100 container=%s interface=%s outage_ms=%s\n' \
        "$cycle" "$chaos_kafka" "$packet_interface" "$packet_outage_ms" \
        >>"$trial_dir/packet-partition.log"
      docker exec -u 0 "$chaos_kafka" tc qdisc replace dev "$packet_interface" root netem loss 100% \
        >>"$trial_dir/packet-partition.log" 2>&1
      packet_qdisc_active=1
      sleep "$(awk -v ms="$packet_outage_ms" 'BEGIN { printf "%.3f", ms/1000 }')"
      docker exec -u 0 "$chaos_kafka" tc qdisc del dev "$packet_interface" root \
        >>"$trial_dir/packet-partition.log" 2>&1
      packet_qdisc_active=0
      docker exec "$chaos_kafka" tc qdisc show dev "$packet_interface" \
        >>"$trial_dir/packet-partition.log" 2>&1
      for attempt in {1..40}; do
        if compose_run exec -T kafka kafka-broker-api-versions.sh --bootstrap-server kafka:9092 >/dev/null 2>&1; then break; fi
        sleep 0.25
      done
      compose_run exec -T kafka kafka-broker-api-versions.sh --bootstrap-server kafka:9092 >/dev/null 2>&1 || {
        echo "owned broker failed health check after packet partition cycle $cycle" >&2; exit 1;
      }
    done
  fi
  wait_checkpoint "$((source_start_offset + before_rows))" "$stream" "$trial_group" "$trial_dir/checkpoint-before.txt"
  curl -fsS "http://127.0.0.1:$trace_port/metrics" >"$trial_dir/pre-broker-restart-metrics.txt"
  exact_duplicates_before="$(awk '$1 == "trade_events_duplicate_total" { value=$2 } END { print value+0 }' "$trial_dir/pre-broker-restart-metrics.txt")"
  bloom_positive_before="$(awk '$1 == "arrakis_dedup_bloom_positive_hints_total" { value=$2 } END { print value+0 }' "$trial_dir/pre-broker-restart-metrics.txt")"
  (( exact_duplicates_before >= duplicate_count )) || {
    echo "trial $trial exact occurrence ledger confirmed $exact_duplicates_before duplicates; expected at least $duplicate_count" >&2; exit 1;
  }
  if (( broker_restart == 1 )); then
    head -n 1 "$trial_dir/fixture/02-after-restart.jsonl" >"$trial_dir/broker-reconnect-probe.jsonl"
    tail -n +2 "$trial_dir/fixture/02-after-restart.jsonl" >"$trial_dir/fixture/02-after-broker-probe.jsonl"
    compose_run restart kafka >"$trial_dir/kafka-restart.log" 2>&1
    broker_container="$project-kafka-1"
    for _ in {1..120}; do
      broker_health="$(docker inspect --format '{{.State.Health.Status}}' "$broker_container" 2>/dev/null || true)"
      [[ "$broker_health" == healthy ]] && break
      sleep 0.25
    done
    [[ "$(docker inspect --format '{{.State.Health.Status}}' "$broker_container")" == healthy ]] || {
      echo "trial $trial broker did not become healthy after restart" >&2; exit 1;
    }
    kill -0 "$service_pid" || { echo "trial $trial consumer exited during broker restart" >&2; exit 1; }
    "$publisher" "$trial_dir/broker-reconnect-probe.jsonl" "$broker" "$source_topic" >"$trial_dir/publish-broker-reconnect-probe.log" 2>&1
    wait_checkpoint "$((source_start_offset + before_rows + 1))" "$stream" "$trial_group" "$trial_dir/checkpoint-after-broker-reconnect.txt"
    curl -fsS "http://127.0.0.1:$trace_port/metrics" >"$trial_dir/post-broker-restart-metrics.txt"
    mv "$trial_dir/fixture/02-after-broker-probe.jsonl" "$trial_dir/02-after-broker-probe.jsonl"
  else
    cp "$trial_dir/fixture/02-after-restart.jsonl" "$trial_dir/02-after-broker-probe.jsonl"
  fi
  kill -TERM "$service_pid"; wait "$service_pid"; service_pid=""

  start_service "$trial_dir/service-fault-attempt.log" "$fault_point"
  "$publisher" "$trial_dir/02-after-broker-probe.jsonl" "$broker" "$source_topic" >"$trial_dir/publish-after.log" 2>&1
  pause_seen=0
  for _ in {1..1200}; do
    if [[ "$fault_point" == before_aggregation_checkpoint_commit ]]; then
      pause_seen="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
        "SELECT count(*) FROM pg_stat_activity WHERE datname='market_data' AND state='idle in transaction' AND query LIKE 'INSERT INTO market_aggregation_output_links%';" \
        2>/dev/null | tr -d '[:space:]' || true)"
      [[ "$pause_seen" == 1 ]] && break
      pause_seen=0
    elif grep -q "ARRAKIS_TEST_PAUSE $fault_point" "$trial_dir/service-fault-attempt.log"; then pause_seen=1; break; fi
    if ! kill -0 "$service_pid" 2>/dev/null; then break; fi
    sleep 0.05
  done
  [[ "$pause_seen" == 1 ]] || { echo "trial $trial missed output-bearing failpoint $fault_point" >&2; tail -80 "$trial_dir/service-fault-attempt.log" >&2; exit 1; }
  curl -fsS "http://127.0.0.1:$trace_port/metrics" >"$trial_dir/pre-kill-metrics.txt"
  duplicate_metric_file="$trial_dir/pre-kill-metrics.txt"
  if (( broker_restart == 1 )); then duplicate_metric_file="$trial_dir/post-broker-restart-metrics.txt"; fi
  exact_duplicates_after="$(awk '$1 == "trade_events_duplicate_total" { value=$2 } END { print value+0 }' "$duplicate_metric_file")"
  bloom_positive_after="$(awk '$1 == "arrakis_dedup_bloom_positive_hints_total" { value=$2 } END { print value+0 }' "$duplicate_metric_file")"
  bloom_duplicate_misses_after="$(awk '$1 == "arrakis_dedup_bloom_duplicate_misses_total" { value=$2 } END { print value+0 }' "$duplicate_metric_file")"
  (( exact_duplicates_after >= 1 )) || {
    echo "trial $trial durable exact ledger did not report the replayed duplicate after restart" >&2; exit 1;
  }
  kill -KILL "$service_pid"; set +e; wait "$service_pid"; kill_status=$?; set -e; service_pid=""
  [[ "$kill_status" -eq 137 ]] || { echo "trial $trial SIGKILL status $kill_status not 137" >&2; exit 1; }

  start_service "$trial_dir/service-recovered.log"
  wait_checkpoint "$((source_start_offset + total_rows))" "$stream" "$trial_group" "$trial_dir/checkpoint-recovered.txt"
  grep -q '"source_clock_domain": "source-clock-two"' "$trial_dir/checkpoint-recovered.txt-watermark-state.json"
  compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
    "SELECT json_build_object('bar_id',b.bar_id,'symbol',b.symbol,'interval','1m','window_start_ms',(extract(epoch FROM b.bar_start)*1000)::bigint,'window_end_ms',(extract(epoch FROM b.bar_end)*1000)::bigint,'open',b.open,'high',b.high,'low',b.low,'close',b.close,'volume',b.volume,'trade_count',b.trade_count,'first_trade_time_ms',(extract(epoch FROM b.first_trade_timestamp)*1000)::bigint,'last_trade_time_ms',(extract(epoch FROM b.last_trade_timestamp)*1000)::bigint,'source_min_received_timestamp_unix_ms',b.source_min_received_timestamp_unix_ms,'source_max_received_timestamp_unix_ms',b.source_max_received_timestamp_unix_ms,'trade_event_ids',COALESCE((SELECT json_agg(c.occurrence_id ORDER BY c.event_time_ms,c.source_offset) FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$trial_group'),'[]'::json))::text FROM etf_bars_1m b WHERE EXISTS(SELECT 1 FROM market_aggregation_bar_constituents c WHERE c.bar_id=b.bar_id AND c.stream_id='$stream' AND c.consumer_group='$trial_group') ORDER BY b.bar_start;" \
    >>"$out/postgres-bars.jsonl"
  exact_count="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
    "SELECT count(*) FROM market_aggregation_identity_ledger WHERE stream_id='$stream' AND consumer_group='$trial_group' AND input_topic='$source_topic';" | tr -d '[:space:]')"
  [[ "$exact_count" == 6 ]] || { echo "trial $trial exact occurrence count $exact_count expected 6" >&2; exit 1; }
  expected_through_offset=$((source_start_offset + total_rows - 1))
  env POSTGRES_HOST=127.0.0.1 POSTGRES_PORT="$database_port" POSTGRES_DB=market_data \
    POSTGRES_USER=market_app POSTGRES_PASSWORD="$db_password" POSTGRES_SSLMODE=disable \
    "$completeness_audit" "$trial_dir/expected-occurrence-ids.txt" "$stream" "$trial_group" \
    "$source_topic" 0 "$expected_through_offset" >"$trial_dir/completeness-audit.json"
  jq -e '.complete == true and .expected_count == 6 and .reported_dispositions >= 6' \
    "$trial_dir/completeness-audit.json" >/dev/null || {
      echo "trial $trial completeness audit failed" >&2; cat "$trial_dir/completeness-audit.json" >&2; exit 1;
    }
  late_count="$(compose_run exec -T postgres psql -U market_app -d market_data -tA -c \
    "SELECT count(*) FROM market_aggregation_output_links l JOIN market_bar_outbox o ON o.event_id=l.output_event_id WHERE l.stream_id='$stream' AND l.consumer_group='$trial_group' AND o.topic='market.late.trades' AND o.published_at IS NOT NULL;" | tr -d '[:space:]')"
  [[ "$late_count" == 1 ]] || { echo "trial $trial published late intent count $late_count expected 1" >&2; exit 1; }
  watermark="$(jq -r '.symbols[] | select(.symbol=="XLK") | .watermark_ms | tonumber' "$trial_dir/checkpoint-recovered.txt-watermark-state.json")"
  occurrence="clock-fixture:$fixture_seed:XLK:late"
  jq -cn --arg occurrence "$occurrence" --argjson source_offset "$last_source_offset" --argjson watermark_ms "$watermark" \
    '{occurrence_id:$occurrence,source_offset:$source_offset,final_watermark_ms:$watermark_ms}' >>"$out/late-expectations.jsonl"
  echo -e "$trial\t$seed\t$duplicate_count\t$bloom_positive_before\t$exact_duplicates_before\t$fault_point\t$broker_restart\t$exact_duplicates_after\t$bloom_positive_after\t$bloom_duplicate_misses_after\t$source_start_offset\t$kill_status\tPASS\t$network_cycles\t$packet_cycles\t$clock_skew_ms\t$outage_ms\t$packet_outage_ms" >>"$out/trial-summary.tsv"
  kill -TERM "$service_pid"; wait "$service_pid"; service_pid=""
done

jq -cS 'walk(if type=="number" and .==floor then floor else . end)' "$out/expected-bars.jsonl" | sort >"$out/expected-bars-normalized.jsonl"
jq -cS 'walk(if type=="number" and .==floor then floor else . end)' "$out/postgres-bars.jsonl" | sort >"$out/postgres-bars-normalized.jsonl"
diff -u "$out/expected-bars-normalized.jsonl" "$out/postgres-bars-normalized.jsonl"

"$bar_audit" "$broker" market.bars.1m "$trials" "$out/read-committed-bars.jsonl" "$out/market.bars.1m-start-offsets.txt" 500 \
  >"$out/read-committed-bars-audit.log"
jq -cS 'walk(if type=="number" and .==floor then floor else . end)|del(.trade_event_ids)' "$out/expected-bars.jsonl" | sort >"$out/expected-bars-kafka-normalized.jsonl"
jq -cS 'walk(if type=="number" and .==floor then floor else . end)' "$out/read-committed-bars.jsonl" | sort >"$out/read-committed-bars-normalized.jsonl"
diff -u "$out/expected-bars-kafka-normalized.jsonl" "$out/read-committed-bars-normalized.jsonl"
"$late_audit" "$broker" market.late.trades "$source_topic" "$trials" "$out/read-committed-late.jsonl" \
  "$out/market.late.trades-start-offsets.txt" "$out/all-input-traces.jsonl" "$out/late-expectations.jsonl" \
  >"$out/read-committed-late-audit.log"

kill -TERM "$service_pid" 2>/dev/null || true; wait "$service_pid" 2>/dev/null || true; service_pid=""
elapsed_seconds=$(( $(date +%s) - run_started_epoch ))
if [[ "$export_broker_logs" == 1 ]]; then
  compose_run logs --no-color kafka >"$out/kafka-broker.log" 2>&1 || true
  broker_logs_exported=1
fi
fault_point_distribution=$(awk -F '\t' 'NR>1 {n[$6]++} END {for(k in n) printf "%s:%d ",k,n[k]}' "$out/trial-summary.tsv")
broker_restarts=$(awk -F '\t' 'NR>1 && $7==1 {n++} END {print n+0}' "$out/trial-summary.tsv")
bloom_positive_before=$(awk -F '\t' 'NR>1 {n += $4} END {print n+0}' "$out/trial-summary.tsv")
bloom_positive_after=$(awk -F '\t' 'NR>1 {n += $9} END {print n+0}' "$out/trial-summary.tsv")
bloom_misses_after=$(awk -F '\t' 'NR>1 {n += $10} END {print n+0}' "$out/trial-summary.tsv")
exact_duplicates_before=$(awk -F '\t' 'NR>1 {n += $5} END {print n+0}' "$out/trial-summary.tsv")
exact_duplicates_after=$(awk -F '\t' 'NR>1 {n += $8} END {print n+0}' "$out/trial-summary.tsv")
cat >"$out/result.txt" <<EOF
source_label=synthetic; provider_access=none
actual_process_fault_trials=$trials; seed_base=$seed_base; per_trial_process_fault=SIGKILL; all_exit_statuses=137
fault_point_distribution=$fault_point_distribution
broker_restart_trials=$broker_restarts
bloom_positive_hints_before_restart=$bloom_positive_before; after_restart=$bloom_positive_after; bloom_negative_exact_duplicate_misses_after_restart=$bloom_misses_after; exact_duplicate_events_before_restart=$exact_duplicates_before; after_restart=$exact_duplicates_after; Bloom telemetry is reported without treating a positive as a duplicate decision
dedup_mode=bloom_exact with durable exact PostgreSQL occurrence ledger; watermark_policy=feed_idleness
per_trial_assertions=6 unique exact-ledger IDs; one C++ finalized bar equals PostgreSQL; one published late intent; source clock rebase
final_read_committed_assertions=exactly $trials finalized bars with zero duplicate IDs and exactly $trials LateTradeEvents with exact original source protobufs
elapsed_wall_seconds=$elapsed_seconds; per_trial_mean_seconds=$(awk -v e="$elapsed_seconds" -v n="$trials" 'BEGIN {printf "%.3f",e/n}')
performance_claims=none; this is a restart correctness/fault test, not throughput capacity evidence
container_scope=single local broker and PostgreSQL on shared Docker host; not physical homelab nodes
EOF
cat >"$out/run-manifest.txt" <<EOF
input_topic=$source_topic; partition_count=1; input source offsets used as seek boundaries only, not transactional output record counts
consumer_group=$group; stream incarnation unique per trial; event-time base advances 300000ms per trial
clock_domain=source-clock-one before process restart, then source-clock-two with lower monotonic values; exact duplicates precede rebase
allowed_lateness_ms=5000; idle_timeout_ns=500000000; same source occurrence ID deliveries carry identical semantic payloads
Bloom expected IDs/slice=100; bits/ID=12; active slices=4; slice duration=60000ms; seed is trial-specific; exact ledger always consulted
faults=harness_version=hybrid-fault-matrix-v3; per-trial seeded SIGKILL selects before PG checkpoint COMMIT (inside the checkpoint transaction), after PG checkpoint COMMIT before Kafka transaction, or after Kafka transaction COMMIT before PG outbox mark; broker restart is seeded when randomization is enabled
chaos_profile=randomized=${FAULT_CAMPAIGN_RANDOMIZE:-0}; per-trial network_disconnect_cycles=0..5; packet_partition_cycles=0..5; outage_ms=100..1000; packet_outage_ms=100..1000; tc netem loss 100 percent on only this run's Kafka eth0; duplicates=0..1000; source clock skew=0..4000ms; seeded generator produces out-of-order event times. Every sample is recorded at trials/NNNN/sampled-parameters.json.
fixed_seed=${CHAOS_FIXED_SEED:-none}; a nonempty value repeats the same deterministic fixture/fault selector in each trial while keeping per-trial stream identity fresh.
broker_log_export=$export_broker_logs; when enabled the run-owned Kafka container logs are captured immediately before Compose teardown.
per_trial_completeness_audit=aggregation-completeness-auditor against unique expected occurrence IDs through the final input offset
broker_restart_contract=when enabled the active consumer remains running, Kafka is restarted and health-checked, then an identical occurrence replay must advance the checkpoint
retention=topic data preserved through read_committed audit, then only this project/volume/network removed
EOF
shasum -a 256 "$out"/trial-summary.tsv "$out"/expected-bars.jsonl "$out"/postgres-bars.jsonl \
  "$out"/read-committed-bars.jsonl "$out"/read-committed-late.jsonl "$out"/late-expectations.jsonl \
  "$out"/frozen-and-snapshot.sha256 "$out"/result.txt >"$out/evidence.sha256"
if [[ -f "$out/kafka-broker.log" ]]; then
  shasum -a 256 "$out/kafka-broker.log" >>"$out/evidence.sha256"
fi
uname -a >"$out/host.txt"
docker version --format 'docker_server={{.Server.Version}}' >>"$out/host.txt"
printf 'reusable hybrid fault matrix passed; trials=%s evidence=%s\n' "$trials" "$out"
