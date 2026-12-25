#!/usr/bin/env bash
# Linux-container end-to-end tracing harness. It never starts or manages Docker.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
mode=${1:-}
aggregation_mode=${ARRAKIS_BAR_AGGREGATION_MODE:-legacy}
stage_trace=${ARRAKIS_LATENCY_STAGE_TRACE:-1}
summary_only=${ARRAKIS_LATENCY_SUMMARY_ONLY:-0}
checkpoint_mode=${ARRAKIS_HYBRID_CHECKPOINT_MODE:-per_record}
checkpoint_max_records=${ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS:-}
checkpoint_max_delay_ms=${ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS:-}
pg_synchronous_commit=${ARRAKIS_PG_SYNCHRONOUS_COMMIT:-on}
if [[ "$mode" == "--help" || "$mode" == "-h" ]]; then
  cat <<'HELP'
Usage: bench/latency_anatomy.sh [--dry-run] [artifact-directory]

Runs synthetic fixture frames at an absolute open-loop frame schedule through
market-ingestion -> Kafka -> bar-aggregator -> committed bar outputs. Run this
inside bench/latency.Dockerfile on the same Compose network as Kafka/PostgreSQL.
No provider calls are made.

Environment overrides: ARRAKIS_LATENCY_FRAMES (default 2200),
ARRAKIS_LATENCY_RATE (default 10 frames/s), ARRAKIS_LATENCY_PARTITIONS
(default 6), ARRAKIS_LATENCY_DRAIN_SECONDS (default 5),
ARRAKIS_LATENCY_COLD_START_SECONDS (default 30),
ARRAKIS_LATENCY_PERF_PROFILE (1 to sample ingestion and aggregator),
ARRAKIS_LATENCY_STAGE_TRACE (0 disables trace files and span reporting; 1 enables them),
KAFKA_BOOTSTRAP_SERVERS, DATABASE_URL, ARRAKIS_LATENCY_FIXTURE,
ARRAKIS_LATENCY_TOPIC_SUFFIX, ARRAKIS_LATENCY_TOPICS_PRECREATED (1 to skip
topic creation; useful in the minimal benchmark runtime image).
HELP
  exit 0
fi
[[ "$aggregation_mode" == legacy || "$aggregation_mode" == hybrid ]] || { echo "ARRAKIS_BAR_AGGREGATION_MODE must be legacy or hybrid" >&2; exit 2; }
dry_run=0
if [[ "$mode" == "--dry-run" ]]; then dry_run=1; shift; fi
[[ "$stage_trace" == 0 || "$stage_trace" == 1 ]] || { echo "ARRAKIS_LATENCY_STAGE_TRACE must be 0 or 1" >&2; exit 2; }
[[ "$summary_only" == 0 || "$summary_only" == 1 ]] || { echo "ARRAKIS_LATENCY_SUMMARY_ONLY must be 0 or 1" >&2; exit 2; }
out=${1:-"$root/bench/results/latency-anatomy-$(date +%Y%m%d-%H%M%S)"}
frames=${ARRAKIS_LATENCY_FRAMES:-2200}
rate=${ARRAKIS_LATENCY_RATE:-10}
partitions=${ARRAKIS_LATENCY_PARTITIONS:-6}
hybrid_workers=${ARRAKIS_HYBRID_WORKERS:-1}
drain=${ARRAKIS_LATENCY_DRAIN_SECONDS:-5}
cold_start_seconds=${ARRAKIS_LATENCY_COLD_START_SECONDS:-30}
metrics_sample_seconds=${ARRAKIS_LATENCY_METRICS_SAMPLE_SECONDS:-0}
profile=${ARRAKIS_LATENCY_PERF_PROFILE:-0}
perf_frequency=${ARRAKIS_LATENCY_PERF_FREQUENCY:-99}
trace_limit=${ARRAKIS_STAGE_TRACE_LIMIT:-2000000}
min_offered_events=${ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS:-20000}
min_steady_events=${ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS:-20000}
ingestion_port=${ARRAKIS_LATENCY_INGESTION_METRICS_PORT:-$((20000 + $$ % 20000))}
aggregator_port=${ARRAKIS_LATENCY_AGGREGATOR_METRICS_PORT:-$((ingestion_port + 1))}
fixture=${ARRAKIS_LATENCY_FIXTURE:-"$root/backend/tests/fixtures/finnhub_market_e2e.jsonl"}
backend_build=${ARRAKIS_BACKEND_BUILD:-"$root/backend/build/v2-verify"}
ingestion="$backend_build/market-ingestion"
aggregator="$backend_build/bar-aggregator"
reporter="$backend_build/v2-bench/arrakis-trace-report"
thread_sample_interval=${ARRAKIS_LATENCY_THREAD_SAMPLE_INTERVAL:-1}
[[ "$frames" =~ ^[1-9][0-9]*$ && "$rate" =~ ^[1-9][0-9]*$ && "$partitions" =~ ^[1-9][0-9]*$ && "$hybrid_workers" =~ ^[1-6]$ && "$drain" =~ ^[0-9]+$ && "$cold_start_seconds" =~ ^[1-9][0-9]*$ && "$metrics_sample_seconds" =~ ^[0-9]+$ ]] || { echo "frames, rate, partitions, workers and cold-start must be positive integers (workers 1..6; drain and metrics sample may be zero)" >&2; exit 2; }
(( frames <= 1000000 && rate <= 1000000 && partitions <= 256 )) || { echo "requested bound exceeded" >&2; exit 2; }
if (( dry_run )); then
  dry_trades_per_frame=$(jq -r '(.data // []) | length' "$fixture" | awk 'NR==1{print; exit}')
  dry_target_trades_per_frame=$(jq -s --slurpfile universe "$root/backend/config/etf_universe.json" 'map([.data[]? as $trade | select(any($universe[0].sector_etfs[]; .symbol == $trade.s))] | length) | unique | .[0]' "$fixture")
  (( frames * dry_trades_per_frame >= min_offered_events )) || { echo "at least $min_offered_events offered trade events are required for a latency run" >&2; exit 2; }
  (( frames * dry_target_trades_per_frame >= min_offered_events )) || { echo "at least $min_offered_events offered sector ETF trade events are required for a latency run" >&2; exit 2; }
  printf 'artifact_directory=%s\nframes=%s\noffered_frame_rate=%s/s\npartitions=%s\nconcurrency=2 Arrakis processes (ingestion + aggregator), 1 consumer, %s hybrid workers\n' "$out" "$frames" "$rate" "$partitions" "$hybrid_workers"
  printf 'offered_trade_events=%s; offered_sector_etf_trade_events=%s; fixture trades/frame=%s; sector ETF trades/frame=%s\n' \
    "$((frames * dry_trades_per_frame))" "$((frames * dry_target_trades_per_frame))" "$dry_trades_per_frame" "$dry_target_trades_per_frame"
  printf 'fixture=%s\ningestion=%s\naggregator=%s\nreporter=%s\n' "$fixture" "$ingestion" "$aggregator" "$reporter"
  printf 'measurement: HDR Histogram percentiles p50/p99/p99.9 per reported span; end-to-end receive-to-emit distribution reported separately; overlapping spans are not summed.\n'
  printf 'aggregation_mode=%s\n' "$aggregation_mode"
  printf 'hybrid_checkpoint_mode=%s\ncheckpoint_max_records=%s\ncheckpoint_max_delay_ms=%s\nsynchronous_commit=%s\n' \
    "$checkpoint_mode" "${checkpoint_max_records:-unset}" \
    "${checkpoint_max_delay_ms:-unset}" "$pg_synchronous_commit"
  printf 'windowing: first %s seconds of offered load reported as cold start; remaining offered load reported as steady state; load starts only after all expected aggregator partitions are assigned.\n' "$cold_start_seconds"
  printf 'clock: run both services and reporter in one Linux container time namespace; exchange-to-receive remains unbounded source-clock offset.\n'
  printf 'runtime estimate: %s seconds scheduled load + up to %s seconds drain, plus startup/build-independent overhead.\n' "$(( (frames + rate - 1) / rate ))" "$drain"
  exit 0
fi
[[ "$(uname -s)" == Linux ]] || { echo "measurement requires Linux for verified /proc time-namespace identity; --dry-run is available here" >&2; exit 2; }
[[ -n "${KAFKA_BOOTSTRAP_SERVERS:-}" && -n "${DATABASE_URL:-}" ]] || { echo "set KAFKA_BOOTSTRAP_SERVERS and DATABASE_URL to existing local services" >&2; exit 2; }
for file in "$ingestion" "$aggregator" "$reporter" "$fixture"; do [[ -x "$file" || -r "$file" ]] || { echo "missing required input: $file" >&2; exit 2; }; done
command -v jq >/dev/null
if [[ "${ARRAKIS_LATENCY_TOPICS_PRECREATED:-0}" != 1 ]]; then
  command -v kafka-topics.sh >/dev/null || { echo "kafka-topics.sh must be on PATH unless ARRAKIS_LATENCY_TOPICS_PRECREATED=1" >&2; exit 2; }
fi
[[ -r /proc/self/ns/time ]] || { echo "cannot verify caller time namespace" >&2; exit 2; }
time_ns=$(stat -Lc '%i' /proc/self/ns/time)
mkdir -p "$out"
out=$(cd "$out" && pwd)
if [[ -r /usr/local/share/doc/arrakis/librdkafka-source.txt ]]; then
  cp /usr/local/share/doc/arrakis/librdkafka-source.txt "$out/librdkafka-build.txt"
else
  dpkg-query -W -f='librdkafka_package=${Version}\n' librdkafka1 > "$out/librdkafka-build.txt"
fi
tmp="$out/tmp"
mkdir -p "$tmp"
trap 'if [[ -n "${aggregator_pid:-}" ]]; then kill -INT "$aggregator_pid" 2>/dev/null || true; wait "$aggregator_pid" 2>/dev/null || true; fi; for sampler_pid in "${aggregator_thread_sampler_pid:-}" "${ingestion_thread_sampler_pid:-}"; do if [[ -n "$sampler_pid" ]]; then kill "$sampler_pid" 2>/dev/null || true; wait "$sampler_pid" 2>/dev/null || true; fi; done' EXIT
suffix=${ARRAKIS_LATENCY_TOPIC_SUFFIX:-$$}
[[ "$suffix" =~ ^[a-zA-Z0-9_-]+$ ]] || { echo "invalid topic suffix" >&2; exit 2; }
raw_topic="arrakis.v2.latency.$suffix.raw"
one_topic="arrakis.v2.latency.$suffix.bars.1m"
five_topic="arrakis.v2.latency.$suffix.bars.5m"
late_topic="arrakis.v2.latency.$suffix.late"
dead_topic="arrakis.v2.latency.$suffix.dead"
jq --arg topic "$raw_topic" --argjson port "$ingestion_port" '.raw_trade_topic=$topic | .metrics_port=$port | .universe_config="/opt/arrakis/config/etf_universe.json"' "$root/backend/config/ingestion.json" > "$tmp/ingestion.json"
jq --arg input "$raw_topic" --arg one "$one_topic" --arg five "$five_topic" --argjson partitions "$partitions" \
  --arg late "$late_topic" --arg dead "$dead_topic" --argjson port "$aggregator_port" \
  --arg group "arrakis.v2.latency.$suffix.group" \
  '.input_topic=$input | .one_minute_topic=$one | .five_minute_topic=$five | .late_trade_topic=$late | .dead_letter_topic=$dead | .consumer_group=$group | .metrics_port=$port | .universe_config="/opt/arrakis/config/etf_universe.json"' \
  "$root/backend/config/bar_aggregator.json" > "$tmp/bar.json"
base_ts=${ARRAKIS_LATENCY_BASE_TIMESTAMP_MS:-1703791801000}
[[ "$base_ts" =~ ^[0-9]+$ ]] || { echo "ARRAKIS_LATENCY_BASE_TIMESTAMP_MS must be a positive integer" >&2; exit 2; }
source_fixture_frames=$(wc -l < "$fixture" | tr -d ' ')
(( source_fixture_frames > 0 )) || { echo "fixture has no frames" >&2; exit 2; }
jq -c -n --slurpfile source "$fixture" --argjson frames "$frames" --argjson base_ts "$base_ts" \
  'range(0; $frames) as $index | ($source[$index % ($source | length)] | (.data[]?.t) = ($base_ts + $index * 60000))' \
  > "$tmp/fixture.jsonl"
frame_bytes=$(awk '{n+=length($0)+1; c++} END {if(c) printf "%.3f",n/c; else print "0"}' "$tmp/fixture.jsonl")
trades_per_frame=$(jq -r '(.data // []) | length' "$fixture" | awk 'NR==1{print; exit}')
fixture_trade_counts=$(jq -s 'map((.data // []) | length) | unique | length' "$fixture")
[[ "$fixture_trade_counts" == 1 ]] || { echo "fixture frames must have a uniform trade count" >&2; exit 2; }
target_trades_per_frame=$(jq -s --slurpfile universe "$root/backend/config/etf_universe.json" 'map([.data[]? as $trade | select(any($universe[0].sector_etfs[]; .symbol == $trade.s))] | length) | unique | if length == 1 then .[0] else error("fixture target trade count varies by frame") end' "$fixture")
offered_events=$((frames * trades_per_frame))
offered_target_events=$((frames * target_trades_per_frame))
(( offered_events >= min_offered_events )) || { echo "at least $min_offered_events offered trade events are required for a latency run" >&2; exit 2; }
(( offered_target_events >= min_offered_events )) || { echo "at least $min_offered_events offered sector ETF trade events are required for a latency run" >&2; exit 2; }
offered_event_rate=$(awk -v r="$rate" -v t="$trades_per_frame" 'BEGIN {printf "%.3f", r*t}')
load_duration=$(awk -v n="$frames" -v r="$rate" 'BEGIN {printf "%.3f", n/r}')
if [[ "$aggregation_mode" == hybrid ]]; then
  aggregation_config=$(jq -cn --arg incarnation "$suffix" --arg checkpoint_mode "$checkpoint_mode" \
    --arg max_records "$checkpoint_max_records" --arg max_delay_ms "$checkpoint_max_delay_ms" \
    --arg synchronous_commit "$pg_synchronous_commit" \
    '{stream_incarnation:$incarnation,stream_initial_offset:0,dedup_mode:"bloom_exact",bloom_expected_ids_per_slice:100,bloom_bits_per_id:12,bloom_active_slices:2,bloom_slice_duration_ms:60000,bloom_hash_seed:20261205,bloom_max_total_bytes:1048576,watermark_policy:"feed_idleness",watermark_idle_timeout_ns:500000000,checkpoint_mode:$checkpoint_mode,checkpoint_max_records:(if $max_records=="" then null else ($max_records|tonumber) end),checkpoint_max_delay_ms:(if $max_delay_ms=="" then null else ($max_delay_ms|tonumber) end),synchronous_commit:$synchronous_commit}')
else
aggregation_config='{}'
fi
trace_reporter_enabled=false
if [[ "$stage_trace" == 1 && "$summary_only" == 0 ]]; then trace_reporter_enabled=true; fi
cat > "$out/environment.json" <<META
{"kernel":"$(uname -sr)","architecture":"$(uname -m)","time_namespace_inode":"$time_ns","base_exchange_timestamp_ms":$base_ts,"all_arrakis_processes":"market-ingestion and bar-aggregator run inside this one Linux container","trace_reporter_enabled":$trace_reporter_enabled,"docker_vm":{"architecture":"${ARRAKIS_DOCKER_VM_ARCH:-unknown}","cpus":${ARRAKIS_DOCKER_VM_CPUS:-0},"memory_bytes":${ARRAKIS_DOCKER_VM_MEMORY_BYTES:-0}},"benchmark_image_digest":"${ARRAKIS_DOCKER_IMAGE_DIGEST:-unknown}","co_resident_containers":"${ARRAKIS_CORESIDENT_CONTAINERS:-not-recorded}","compose_project":"${ARRAKIS_LATENCY_COMPOSE_PROJECT:-not-recorded}","topic_suffix":"$suffix","aggregation_config":$aggregation_config,"offered_rate_frames_per_second":$rate,"offered_rate_trade_events_per_second":$offered_event_rate,"frames":$frames,"trades_per_frame":$trades_per_frame,"offered_trade_events":$offered_events,"sector_etf_trades_per_frame":$target_trades_per_frame,"offered_sector_etf_trade_events":$offered_target_events,"scheduled_duration_seconds":$load_duration,"drain_seconds":$drain,"cold_start_window_seconds":$cold_start_seconds,"stage_trace_enabled":$stage_trace,"stage_trace_record_limit_per_process":$trace_limit,"average_input_frame_bytes":$frame_bytes,"partitions":$partitions,"consumers":1,"hybrid_workers":$hybrid_workers,"concurrency":{"arrakis_processes":2,"consumers":1,"hybrid_workers":$hybrid_workers},"percentile_method":"HDR Histogram; values recorded in microseconds, three significant digits; independent spans never summed","source":"synthetic fixture; no provider calls"}
META
# Topic creation and service startup are explicit; this script never manages Docker.
if [[ "${ARRAKIS_LATENCY_TOPICS_PRECREATED:-0}" != 1 ]]; then
  command -v kafka-topics.sh >/dev/null || { echo "kafka-topics.sh is required unless ARRAKIS_LATENCY_TOPICS_PRECREATED=1" >&2; exit 2; }
  for spec in "$raw_topic" "$one_topic" "$five_topic" "$late_topic" "$dead_topic" \
    market.bars.1m market.bars.5m market.late.trades dead-letter.events; do
    kafka-topics.sh --bootstrap-server "$KAFKA_BOOTSTRAP_SERVERS" --create --if-not-exists --topic "$spec" --partitions "$partitions" --replication-factor 1 >/dev/null
  done
fi
hybrid_env=()
trace_env_agg=()
trace_env_ingest=()
if [[ "$stage_trace" == 1 ]]; then
  trace_env_agg=(ARRAKIS_STAGE_TRACE="$out/aggregation.jsonl" ARRAKIS_STAGE_TRACE_LIMIT="$trace_limit" ARRAKIS_TRACE_SOURCE=synthetic)
  trace_env_ingest=(ARRAKIS_STAGE_TRACE="$out/ingestion.jsonl" ARRAKIS_STAGE_TRACE_LIMIT="$trace_limit" ARRAKIS_TRACE_SOURCE=synthetic)
fi
if [[ "$aggregation_mode" == hybrid ]]; then
  hybrid_env=(ARRAKIS_STREAM_INCARNATION="$suffix" ARRAKIS_STREAM_INITIAL_OFFSET=0 \
    ARRAKIS_HYBRID_DEDUP_MODE=bloom_exact ARRAKIS_BLOOM_EXPECTED_IDS_PER_SLICE=100 \
    ARRAKIS_BLOOM_BITS_PER_ID=12 ARRAKIS_BLOOM_ACTIVE_SLICES=2 \
    ARRAKIS_BLOOM_SLICE_DURATION_MS=60000 ARRAKIS_BLOOM_HASH_SEED=20261205 \
    ARRAKIS_BLOOM_MAX_TOTAL_BYTES=1048576 ARRAKIS_WATERMARK_POLICY=feed_idleness \
    ARRAKIS_WATERMARK_IDLE_TIMEOUT_NS=500000000)
fi
env "${hybrid_env[@]}" "${trace_env_agg[@]}" ARRAKIS_BAR_CONFIG="$tmp/bar.json" \
  ARRAKIS_BAR_AGGREGATION_MODE="$aggregation_mode" ARRAKIS_HYBRID_WORKERS="$hybrid_workers" \
  KAFKA_BOOTSTRAP_SERVERS="$KAFKA_BOOTSTRAP_SERVERS" \
  POSTGRES_HOST="${POSTGRES_HOST:-localhost}" POSTGRES_PORT="${POSTGRES_PORT:-5432}" \
  POSTGRES_DB="${POSTGRES_DB:-market_data}" POSTGRES_USER="${POSTGRES_USER:-market_app}" \
  POSTGRES_PASSWORD="${POSTGRES_PASSWORD:-arrakis-local-dev-only}" POSTGRES_SSLMODE="${POSTGRES_SSLMODE:-disable}" \
  "$aggregator" >"$out/aggregator.stdout" 2>"$out/aggregator.stderr" &
aggregator_pid=$!
for _ in $(seq 1 50); do
  kill -0 "$aggregator_pid" 2>/dev/null || { cat "$out/aggregator.stderr" >&2; exit 1; }
  if curl -fsS "http://127.0.0.1:$aggregator_port/metrics" >/dev/null 2>&1; then ready=1; break; fi
  sleep 0.2
done
[[ "${ready:-0}" == 1 ]] || { echo "aggregator metrics endpoint did not become ready" >&2; exit 1; }
[[ "$(stat -Lc '%i' "/proc/$aggregator_pid/ns/time")" == "$time_ns" ]] || { echo "aggregator time namespace differs from caller" >&2; exit 2; }
# Metrics server readiness is not Kafka readiness. Wait until the consumer has
# polled through the rebalance and the expected full partition assignment is visible.
assignment_ready=0
for _ in $(seq 1 300); do
  kill -0 "$aggregator_pid" 2>/dev/null || { cat "$out/aggregator.stderr" >&2; exit 1; }
  assigned=$(curl -fsS "http://127.0.0.1:$aggregator_port/metrics" 2>/dev/null | awk '$1 ~ /^kafka_consumer_assigned_partitions$/ {print $2; exit}')
  if [[ "${assigned:-}" =~ ^[0-9]+$ ]] && (( assigned == partitions )); then assignment_ready=1; break; fi
  sleep 0.2
done
(( assignment_ready == 1 )) || { echo "aggregator did not report all $partitions partitions assigned" >&2; exit 1; }
metrics_sampler_pid=
aggregator_thread_sampler_pid=
ingestion_thread_sampler_pid=
if [[ "$profile" == 1 ]]; then
  printf 'tid\tcomm\n' > "$out/aggregator.threads-preload.tsv"
  for task in "/proc/$aggregator_pid"/task/*; do
    [[ -r "$task/comm" ]] || continue
    printf '%s\t%s\n' "${task##*/}" "$(<"$task/comm")" >> "$out/aggregator.threads-preload.tsv"
  done
fi
if (( metrics_sample_seconds > 0 )); then
  (
    while kill -0 "$aggregator_pid" 2>/dev/null; do
      sampled_unix_ns=$(date +%s%N)
      metrics_snapshot=$(curl -fsS "http://127.0.0.1:$aggregator_port/metrics" 2>/dev/null || true)
      lag=$(awk '$1=="kafka_consumer_lag_messages_estimate" {print $2; exit}' <<< "$metrics_snapshot")
      consumed_now=$(awk '$1=="trade_events_consumed_total" {print $2; exit}' <<< "$metrics_snapshot")
      printf '%s\t%s\t%s\n' "$sampled_unix_ns" "${lag:-unavailable}" "${consumed_now:-unavailable}" >> "$out/metrics-samples.tsv"
      sleep "$metrics_sample_seconds"
    done
  ) &
  metrics_sampler_pid=$!
fi
ready_epoch_ns=$(date +%s%N)
jq -n --argjson expected "$partitions" --argjson assigned "$assigned" --arg ready_unix_ns "$ready_epoch_ns" \
  '{expected_partitions:$expected,assigned_partitions:$assigned,aggregator_poll_timeout_ms:250,offered_load_started_after_assignment:true,assignment_ready_unix_ns:$ready_unix_ns}' > "$out/readiness.json"
printf 'assignment_ready_unix_ns=%s assigned_partitions=%s\n' "$ready_epoch_ns" "$assigned" >> "$out/driver.log"
if [[ "$profile" == 1 ]]; then
  command -v perf >/dev/null && command -v flamegraph.pl >/dev/null && command -v stackcollapse-perf.pl >/dev/null || { echo "perf and FlameGraph tools are required when ARRAKIS_LATENCY_PERF_PROFILE=1" >&2; exit 2; }
  bash "$root/bench/thread_cpu_sampler.sh" "$aggregator_pid" "$out/aggregator.thread-cpu.tsv" "$thread_sample_interval" &
  aggregator_thread_sampler_pid=$!
  perf record -F "$perf_frequency" --call-graph dwarf -p "$aggregator_pid" -o "$out/aggregator.perf.data" 2>"$out/aggregator.perf-record.stderr" &
  aggregator_perf_pid=$!
  perf sched record -p "$aggregator_pid" -o "$out/aggregator.perf-sched.data" -- sleep "$(( (frames + rate - 1) / rate + drain ))" \
    >"$out/aggregator.perf-sched-record.stdout" 2>"$out/aggregator.perf-sched-record.stderr" &
  aggregator_sched_pid=$!
fi
env ARRAKIS_INGESTION_CONFIG="$tmp/ingestion.json" ARRAKIS_MARKET_INGESTION_SPOOL_PATH="$tmp/spool" \
  "${trace_env_ingest[@]}" \
  KAFKA_BOOTSTRAP_SERVERS="$KAFKA_BOOTSTRAP_SERVERS" \
  "$ingestion" --fixture "$tmp/fixture.jsonl" --fixture-rate "$rate" \
  >"$out/ingestion.stdout" 2>"$out/ingestion.stderr" &
ingestion_pid=$!
load_start_unix_ns=$(date +%s%N)
printf 'offered_load_process_started_unix_ns=%s\n' "$load_start_unix_ns" >> "$out/driver.log"
if [[ "$profile" == 1 ]]; then
  bash "$root/bench/thread_cpu_sampler.sh" "$ingestion_pid" "$out/ingestion.thread-cpu.tsv" "$thread_sample_interval" &
  ingestion_thread_sampler_pid=$!
  perf record -F "$perf_frequency" --call-graph dwarf -p "$ingestion_pid" -o "$out/ingestion.perf.data" 2>"$out/ingestion.perf-record.stderr" &
  ingestion_perf_pid=$!
fi
wait "$ingestion_pid"
if [[ -n "${ingestion_thread_sampler_pid:-}" ]]; then
  wait "$ingestion_thread_sampler_pid" 2>/dev/null || true
  ingestion_thread_sampler_pid=
fi
load_completed_unix_ns=$(date +%s%N)
printf 'offered_load_process_completed_unix_ns=%s\n' "$load_completed_unix_ns" >> "$out/driver.log"
if [[ "$profile" == 1 ]]; then
  kill -INT "$ingestion_perf_pid" "$aggregator_perf_pid" 2>/dev/null || true
  wait "$ingestion_perf_pid" 2>/dev/null || true
  wait "$aggregator_perf_pid" 2>/dev/null || true
  kill -INT "$aggregator_sched_pid" 2>/dev/null || true
  wait "$aggregator_sched_pid" 2>/dev/null || true
  for profile_target in ingestion aggregator; do
    perf report --stdio -i "$out/$profile_target.perf.data" --no-children --call-graph none --sort comm,dso,symbol > "$out/$profile_target.perf-report.txt" 2> "$out/$profile_target.perf-report.stderr" || true
    perf report --stdio -i "$out/$profile_target.perf.data" --no-children --call-graph none --sort comm,pid,dso,symbol > "$out/$profile_target.perf-thread-report.txt" 2> "$out/$profile_target.perf-thread-report.stderr" || true
    perf report --stdio -i "$out/$profile_target.perf.data" --no-children --call-graph graph,0.5 --sort comm,pid,dso,symbol > "$out/$profile_target.perf-callgraph.txt" 2> "$out/$profile_target.perf-callgraph.stderr" || true
    perf script -i "$out/$profile_target.perf.data" --no-inline -F comm,pid,ip,sym,dso,callindent 2> "$out/$profile_target.perf-script.stderr" | stackcollapse-perf.pl > "$out/$profile_target.perf.folded"
    flamegraph.pl --title "$profile_target pipeline CPU profile" "$out/$profile_target.perf.folded" > "$out/$profile_target.flamegraph.svg"
  done
  perf sched timehist --summary -i "$out/aggregator.perf-sched.data" >"$out/aggregator.perf-sched-summary.txt" 2>"$out/aggregator.perf-sched-summary.stderr" || true
fi
sleep "$drain"
if kill -0 "$aggregator_pid" 2>/dev/null; then
  if [[ "$stage_trace" == 0 ]]; then
    curl -fsS "http://127.0.0.1:$aggregator_port/metrics" > "$out/aggregator-final-metrics.prom"
  fi
  kill -INT "$aggregator_pid"
  wait "$aggregator_pid"
else
  wait "$aggregator_pid" || { echo "bar-aggregator exited before the configured drain completed" >&2; cat "$out/aggregator.stderr" >&2; exit 1; }
fi
aggregator_pid=
if [[ -n "${metrics_sampler_pid:-}" ]]; then
  wait "$metrics_sampler_pid" 2>/dev/null || true
fi
if [[ -n "${aggregator_thread_sampler_pid:-}" ]]; then
  wait "$aggregator_thread_sampler_pid" 2>/dev/null || true
  aggregator_thread_sampler_pid=
fi
if [[ "$stage_trace" == 0 ]]; then
  acknowledged=$(grep -c '"service":"market-ingestion","symbol"' "$out/ingestion.stdout" || true)
  consumed=$(awk '$1=="trade_events_consumed_total" {print $2; exit}' "$out/aggregator-final-metrics.prom")
  acknowledged=${acknowledged:-0}
  consumed=${consumed:-0}
  jq -n --arg mode "$aggregation_mode" --argjson offered "$offered_events" \
    --argjson acknowledged "$acknowledged" --argjson consumed "$consumed" \
    --argjson elapsed "$(awk -v a="$load_start_unix_ns" -v b="$load_completed_unix_ns" 'BEGIN{printf "%.6f",(b-a)/1000000000}')" \
    '{aggregation_mode:$mode,stage_tracing_enabled:false,offered_trade_events:$offered,producer_acknowledged_trade_events:$acknowledged,aggregator_consumed_trade_events:$consumed,offered_load_elapsed_seconds:$elapsed,acknowledged_trades_per_second:($acknowledged/$elapsed),consumed_trades_per_second:($consumed/$elapsed),consumed_over_ack_ratio:(if $acknowledged>0 then $consumed/$acknowledged else 0 end)}' \
    > "$out/throughput-only.json"
  printf 'stage_tracing_enabled=false\nartifacts=%s\n' "$out"
  cat "$out/throughput-only.json"
  exit 0
fi
if [[ "$summary_only" == 1 ]]; then
  acknowledged=$(grep -c '"stage":"produce_ack"' "$out/ingestion.jsonl" || true)
  consumed=$(grep -c '"stage":"consume"' "$out/aggregation.jsonl" || true)
  acknowledged=${acknowledged:-0}
  consumed=${consumed:-0}
  aggregator_consumed_ratio=$(awk -v n="$consumed" -v d="$acknowledged" 'BEGIN {if(d>0) printf "%.9f",n/d; else print "0"}')
  jq --argjson offered "$offered_events" --argjson acknowledged "$acknowledged" \
    --argjson consumed "$consumed" --argjson ratio "$aggregator_consumed_ratio" \
    --argjson elapsed "$(awk -v a="$load_start_unix_ns" -v b="$load_completed_unix_ns" 'BEGIN{printf "%.6f",(b-a)/1000000000}')" \
    '. + {producer_acknowledged_trade_events:$acknowledged,aggregator_consumed_trade_events:$consumed,aggregator_consumed_over_offered_trade_ratio:($consumed/$offered),aggregator_consumed_over_ack_ratio:$ratio,offered_trade_events:$offered,offered_load_process_elapsed_seconds:$elapsed,stage_trace_enabled:true,summary_only:true}' \
    "$out/environment.json" > "$tmp/environment.summary.json"
  mv "$tmp/environment.summary.json" "$out/environment.json"
  "$root/bench/latency_span_report.sh" "$out/aggregation.jsonl" "$out/operation_spans.json"
  printf 'stage_trace_enabled=true\nsummary_only=true\nartifacts=%s\n' "$out"
  exit 0
fi
"$reporter" "$out/ingestion.jsonl" "$out/aggregation.jsonl" > "$out/report.json"
"$root/bench/latency_span_report.sh" "$out/aggregation.jsonl" "$out/operation_spans.json"
# Partition whole event sessions by the declared load-relative cold-start window.
# Every trace/lineage record for an event is kept together in the selected report.
first_receive_ns=$(jq -sr '[.[] | select(.stage=="websocket_receive") | .monotonic_ns | tonumber] | min' "$out/ingestion.jsonl")
cold_cutoff_ns=$((first_receive_ns + cold_start_seconds * 1000000000))
for window in cold_start steady_state; do
  if [[ "$window" == cold_start ]]; then
    lo=$first_receive_ns
    hi=$cold_cutoff_ns
  else
    lo=$cold_cutoff_ns
    hi=9223372036854775807
  fi
  jq -sc --argjson lo "$lo" --argjson hi "$hi" '[.[] | select(.stage=="websocket_receive" and (.monotonic_ns|tonumber) >= $lo and (.monotonic_ns|tonumber) < $hi) | .event_id]' "$out/ingestion.jsonl" > "$tmp/${window}.ids.json"
  jq -cn --slurpfile ids "$tmp/${window}.ids.json" '($ids[0] | INDEX(.[]; .)) as $idset | [inputs | select(.stage=="lineage_edge" and (.parent_id as $id | ($id != null and ($idset | has($id))))) | .event_id]' "$out/aggregation.jsonl" > "$tmp/${window}.lineage.ids.json"
  jq -cn --slurpfile ids "$tmp/${window}.ids.json" --slurpfile lineage "$tmp/${window}.lineage.ids.json" '($ids[0] + $lineage[0]) | unique' > "$tmp/${window}.ids.unique.json"
  jq -cn --slurpfile ids "$tmp/${window}.ids.unique.json" '($ids[0] | INDEX(.[]; .)) as $idset | inputs | select(.event_id as $id | ($id != null and ($idset | has($id))))' "$out/ingestion.jsonl" > "$tmp/${window}.ingestion.jsonl"
  jq -cn --slurpfile ids "$tmp/${window}.ids.unique.json" '($ids[0] | INDEX(.[]; .)) as $idset | inputs | select(.event_id as $id | ($id != null and ($idset | has($id))))' "$out/aggregation.jsonl" > "$tmp/${window}.aggregation.jsonl"
  "$reporter" "$tmp/${window}.ingestion.jsonl" "$tmp/${window}.aggregation.jsonl" > "$out/${window}_report.json"
done
producer_acknowledged=$(jq -r '.stages.producer_enqueue_begin_to_produce_ack.count' "$out/report.json")
aggregator_consumed=$(jq -r '.stages.producer_enqueue_begin_to_consume.count' "$out/report.json")
end_to_end_samples=$(jq -r '.lineage_spans.raw_occurrence_to_emit_to_emit.duration.count' "$out/report.json")
end_to_end_unique_sources=$(jq -r '.lineage_edges.raw_occurrence_to_emit.unique_parents' "$out/report.json")
emit_count=$(jq -sr '[.[] | select(.stage=="emit")] | length' "$out/aggregation.jsonl")
steady_received=$(jq -r '.stages.websocket_receive_to_parse_complete.count' "$out/steady_state_report.json")
steady_consumed=$(jq -r '.stages.producer_enqueue_begin_to_consume.count' "$out/steady_state_report.json")
steady_lineage_sources=$(jq -r '.lineage_edges.raw_occurrence_to_emit.unique_parents' "$out/steady_state_report.json")
jq -sc '[.[] | select(.stage=="watermark_passed") | .event_id] | unique' "$out/aggregation.jsonl" > "$tmp/watermarked.ids.json"
jq -sc '[.[] | select(.stage=="lineage_edge" and .relation=="raw_occurrence_to_emit") | .parent_id] | unique' "$out/aggregation.jsonl" > "$tmp/emitted-source.ids.json"
jq -cn --slurpfile steady "$tmp/steady_state.ids.json" --slurpfile watermarked "$tmp/watermarked.ids.json" '($steady[0] | INDEX(.[]; .)) as $steady_ids | [$watermarked[0][] | select($steady_ids[.])] | unique' > "$tmp/steady.expected-to-finalize.ids.json"
jq -cn --slurpfile expected "$tmp/steady.expected-to-finalize.ids.json" --slurpfile emitted "$tmp/emitted-source.ids.json" '($emitted[0] | INDEX(.[]; .)) as $emitted_ids | [$expected[0][] | select(($emitted_ids[.] | not))] | unique' > "$tmp/steady.missing-lineage.ids.json"
steady_should_finalize=$(jq 'length' "$tmp/steady.expected-to-finalize.ids.json")
steady_missing_lineage=$(jq 'length' "$tmp/steady.missing-lineage.ids.json")
steady_open_unfinalized=$((steady_received - steady_should_finalize))
if (( emit_count == 0 )); then echo "aggregation produced zero emit records; refusing latency result" >&2; exit 1; fi
if (( steady_missing_lineage > 0 )); then
  echo "steady-state watermark-finalized trades lack receive→emit lineage: expected=$steady_should_finalize missing=$steady_missing_lineage received=$steady_received lineage_sources=$steady_lineage_sources" >&2
  exit 1
fi
producer_ack_rate=$(awk -v n="$producer_acknowledged" -v t="$load_duration" 'BEGIN {if(t>0) printf "%.3f",n/t; else print "0"}')
aggregator_consumed_rate=$(awk -v n="$aggregator_consumed" -v t="$load_duration" 'BEGIN {if(t>0) printf "%.3f",n/t; else print "0"}')
aggregator_consumed_ratio=$(awk -v n="$aggregator_consumed" -v d="$offered_events" 'BEGIN {if(d>0) printf "%.6f",n/d; else print "0"}')
jq --arg aggregation_mode "$aggregation_mode" --argjson emit_count "$emit_count" \
  --argjson steady_received "$steady_received" --argjson steady_consumed "$steady_consumed" \
  --argjson steady_should_finalize "$steady_should_finalize" --argjson open_tail_received "$steady_open_unfinalized" \
  --argjson missing_lineage "$steady_missing_lineage" --argjson steady_lineage_sources "$steady_lineage_sources" \
  --argjson producer_acknowledged "$producer_acknowledged" --argjson producer_ack_rate "$producer_ack_rate" \
  --argjson aggregator_consumed "$aggregator_consumed" --argjson aggregator_consumed_rate "$aggregator_consumed_rate" \
  --argjson end_to_end_samples "$end_to_end_samples" --argjson unique_sources "$end_to_end_unique_sources" \
  --argjson aggregator_consumed_ratio "$aggregator_consumed_ratio" \
  '. + {aggregation_mode:$aggregation_mode, emitted_bar_records:$emit_count, steady_state_received_trade_events:$steady_received, steady_state_consumed_trade_events:$steady_consumed, steady_state_trade_events_expected_to_finalize:$steady_should_finalize, steady_state_open_or_unconsumed_trade_events:$open_tail_received, steady_state_missing_receive_to_emit_lineage:$missing_lineage, steady_state_receive_to_emit_unique_sources:$steady_lineage_sources, producer_acknowledged_trade_events:$producer_acknowledged, producer_acknowledged_trade_events_per_s:$producer_ack_rate, aggregator_consumed_trade_events:$aggregator_consumed, aggregator_consumed_trade_events_per_s:$aggregator_consumed_rate, aggregator_consumed_over_offered_trade_ratio:$aggregator_consumed_ratio, end_to_end_receive_to_emit_samples:$end_to_end_samples, end_to_end_unique_source_ids:$unique_sources}' \
  "$out/environment.json" > "$tmp/environment.with_completion.json"
mv "$tmp/environment.with_completion.json" "$out/environment.json"
jq --arg started "$load_start_unix_ns" --arg completed "$load_completed_unix_ns" \
  --argjson duration_seconds "$(awk -v a="$load_start_unix_ns" -v b="$load_completed_unix_ns" 'BEGIN{printf "%.6f",(b-a)/1000000000}')" \
  '. + {offered_load_process_started_unix_ns:$started,offered_load_process_completed_unix_ns:$completed,offered_load_process_elapsed_seconds:$duration_seconds}' \
  "$out/environment.json" > "$tmp/environment.with_load_duration.json"
mv "$tmp/environment.with_load_duration.json" "$out/environment.json"
for window in cold_start steady_state; do
  offered_window_events=$(jq -r '.stages.websocket_receive_to_parse_complete.count' "$out/${window}_report.json")
  offered_frames=$(((offered_window_events + trades_per_frame - 1) / trades_per_frame))
  jq --arg window "$window" --argjson cold_start_seconds "$cold_start_seconds" \
    --argjson offered_frames "$offered_frames" --argjson offered_events "$offered_window_events" \
    '. + {window:$window,cold_start_window_seconds:$cold_start_seconds,offered_frames_in_window:$offered_frames,offered_trade_events_in_window:$offered_events,websocket_receive_observations:.stages.websocket_receive_to_parse_complete.count,producer_acknowledged_observations:.stages.producer_enqueue_begin_to_produce_ack.count,consumer_observed_observations:.stages.producer_enqueue_begin_to_consume.count}' \
    "$out/${window}_report.json" > "$tmp/${window}.json"
  mv "$tmp/${window}.json" "$out/${window}_report.json"
done
steady_state_completed=$(jq -r '.stages.producer_enqueue_begin_to_consume.count' "$out/steady_state_report.json")
if (( steady_state_completed < min_steady_events )); then
  echo "only $steady_state_completed steady-state trades were consumed; at least $min_steady_events are required" >&2
  exit 1
fi
printf 'steady_state_consumer_observations=%s\n' "$steady_state_completed"
printf 'artifacts=%s\n' "$out"
cat "$out/report.json"
