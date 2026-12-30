#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
mode=${1:?mode must be legacy or hybrid}
artifact=${2:?artifact directory required}
image=${ARRAKIS_LATENCY_IMAGE:-arrakis-latency:20261205-hybrid-review}
[[ "$mode" == legacy || "$mode" == hybrid ]] || { echo "mode must be legacy or hybrid" >&2; exit 2; }
[[ ! -e "$artifact" ]] || { echo "refusing to overwrite artifact path: $artifact" >&2; exit 2; }
mkdir -p "$(dirname "$artifact")"
artifact=$(cd "$(dirname "$artifact")" && pwd)/$(basename "$artifact")
run_id="$(date -u +%Y%m%d%H%M%S)-$$"
project="arrakis-latency-${mode}-${run_id}"
container="arrakis-latency-run-${run_id}"
compose=(docker compose -p "$project" -f "$root/bench/latency-infra.compose.yml")
started=0
container_started=0
cleanup() {
  if (( container_started )); then docker rm -f "$container" >/dev/null 2>&1 || true; fi
  if (( started )); then "${compose[@]}" down -v --remove-orphans >"$artifact/compose-down.log" 2>&1 || true; fi
}
mkdir -p "$artifact"
trap cleanup EXIT INT TERM
"${compose[@]}" up -d kafka postgres kafka-init postgres-migrations >"$artifact/compose-up.log" 2>&1
started=1
for service in kafka-init postgres-migrations; do
  id="${project}-${service}-1"
  [[ "$(docker inspect --format '{{index .Config.Labels "com.docker.compose.project"}}' "$id" 2>/dev/null || true)" == "$project" ]] || { echo "missing owned compose service: $service" >&2; exit 1; }
  for _ in $(seq 1 180); do
    state=$(docker inspect --format '{{.State.Status}}' "$id" 2>/dev/null || true)
    [[ "$state" == exited ]] && break
    sleep 1
  done
  [[ "$(docker inspect --format '{{.State.Status}}' "$id")" == exited ]] || { echo "$service did not finish" >&2; exit 1; }
  [[ "$(docker inspect --format '{{.State.ExitCode}}' "$id")" == 0 ]] || { echo "$service failed" >&2; exit 1; }
done
"${compose[@]}" ps >"$artifact/compose-ps.txt"
for topic in \
  "arrakis.v2.latency.$run_id.raw" \
  "arrakis.v2.latency.$run_id.bars.1m" \
  "arrakis.v2.latency.$run_id.bars.5m" \
  "arrakis.v2.latency.$run_id.late" \
  "arrakis.v2.latency.$run_id.dead"; do
  "${compose[@]}" exec -T kafka kafka-topics.sh --bootstrap-server kafka:9092 \
    --create --topic "$topic" --partitions 6 --replication-factor 1 \
    >>"$artifact/kafka-topics.log" 2>&1
done
container_started=1
docker_args=(--name "$container" --network "${project}_default")
if [[ "${ARRAKIS_LATENCY_PERF_PROFILE:-0}" == 1 ]]; then
  docker_args+=(--cap-add SYS_ADMIN --security-opt seccomp=unconfined)
fi
artifact_relative=${artifact#"$root"/}
container_artifact="/workspace/$artifact_relative"
docker run "${docker_args[@]}" \
  -v "$root:/workspace" -w /workspace \
  -e KAFKA_BOOTSTRAP_SERVERS=kafka:9092 \
  -e DATABASE_URL=postgresql://market_app:arrakis-local-dev-only@postgres:5432/market_data \
  -e POSTGRES_HOST=postgres -e POSTGRES_PORT=5432 -e POSTGRES_DB=market_data \
  -e POSTGRES_USER=market_app -e POSTGRES_PASSWORD=arrakis-local-dev-only -e POSTGRES_SSLMODE=disable \
  -e ARRAKIS_BACKEND_BUILD=/opt/arrakis -e ARRAKIS_BAR_AGGREGATION_MODE="$mode" \
  -e ARRAKIS_LATENCY_COMPOSE_PROJECT="$project" \
  -e ARRAKIS_LATENCY_TOPIC_SUFFIX="$run_id" -e ARRAKIS_LATENCY_TOPICS_PRECREATED=1 \
  -e ARRAKIS_LATENCY_FRAMES -e ARRAKIS_LATENCY_RATE -e ARRAKIS_LATENCY_DRAIN_SECONDS \
  -e ARRAKIS_LATENCY_COLD_START_SECONDS -e ARRAKIS_LATENCY_PERF_PROFILE \
  -e ARRAKIS_LATENCY_PERF_FREQUENCY \
  -e ARRAKIS_LATENCY_STAGE_TRACE \
  -e ARRAKIS_TRACE_SYNC_SPANS \
  -e ARRAKIS_LATENCY_SUMMARY_ONLY \
  -e ARRAKIS_LATENCY_METRICS_SAMPLE_SECONDS \
  -e ARRAKIS_LATENCY_THREAD_SAMPLE_INTERVAL \
  -e ARRAKIS_LATENCY_MIN_OFFERED_TRADE_EVENTS -e ARRAKIS_LATENCY_MIN_STEADY_TRADE_EVENTS \
  -e ARRAKIS_HYBRID_CHECKPOINT_MODE -e ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS \
  -e ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS -e ARRAKIS_HYBRID_WORKERS \
  -e ARRAKIS_PG_SYNCHRONOUS_COMMIT \
  -e ARRAKIS_PG_COMMIT_DELAY_US -e ARRAKIS_PG_COMMIT_SIBLINGS \
  -e ARRAKIS_DOCKER_VM_ARCH="$(docker info --format '{{.Architecture}}')" \
  -e ARRAKIS_DOCKER_VM_CPUS="$(docker info --format '{{.NCPU}}')" \
  -e ARRAKIS_DOCKER_VM_MEMORY_BYTES="$(docker info --format '{{.MemTotal}}')" \
  -e ARRAKIS_DOCKER_IMAGE_DIGEST="$(docker image inspect --format '{{.Id}}' "$image")" \
  -e ARRAKIS_CORESIDENT_CONTAINERS="$(docker ps --format '{{.Names}}' | tr '\n' ',')" \
  "$image" \
  ./bench/latency_anatomy.sh "$container_artifact"
docker rm "$container" >/dev/null
container_started=0
"${compose[@]}" down -v --remove-orphans >"$artifact/compose-down.log" 2>&1
started=0
printf 'compose_project=%s\nowned_container=%s\n' "$project" "$container" >"$artifact/owned-resources.txt"
