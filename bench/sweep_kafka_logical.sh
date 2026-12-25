#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
compose_file="$root/bench/sweep_kafka_logical.compose.yml"
mode="${1:-}"; out="${2:-}"
if [[ "$mode" != prepare && "$mode" != run ]] || [[ -z "$out" ]]; then echo "usage: $0 prepare|run OUTPUT_DIR" >&2; exit 2; fi
if [[ "$mode" == prepare ]]; then
  [[ ! -e "$out" ]] || { echo "refusing to reuse an existing result path" >&2; exit 2; }
  mkdir -p "$out"
  project="arrakis-logical-$(date -u +%Y%m%d%H%M%S)"; echo "$project" >"$out/project-name.txt"
else
  [[ -d "$out" ]] || { echo "run requires an existing prepared output directory" >&2; exit 2; }
  [[ -s "$out/project-name.txt" ]] || { echo "run requires prepared OUTPUT_DIR" >&2; exit 2; }
  project="$(cat "$out/project-name.txt")"
  [[ "$project" =~ ^arrakis-logical-[0-9]{14}$ ]] || { echo "refusing non-generated Compose project name" >&2; exit 2; }
  [[ ! -e "$out/results.tsv" ]] || { echo "refusing to overwrite prior sweep results" >&2; exit 2; }
fi
dc=(docker compose -f "$compose_file" -p "$project")
if [[ "$mode" == prepare ]]; then
  { docker version; docker info --format 'docker_vm_os={{.OperatingSystem}} docker_vm_arch={{.Architecture}} docker_vm_cpus={{.NCPU}} docker_vm_memory_bytes={{.MemTotal}}'; docker ps --no-trunc --format 'ambient_container={{.Names}} status={{.Status}} image={{.Image}}'; docker stats --no-stream --format 'ambient_stats={{.Name}} cpu={{.CPUPerc}} memory={{.MemUsage}}'; } >"$out/host-before.txt"
  "${dc[@]}" config >"$out/compose-resolved.yml"
  "${dc[@]}" up -d broker1 broker2 broker3 >"$out/compose-up.log"
  for attempt in $(seq 1 90); do
    ready=1
    for broker in broker1 broker2 broker3; do
      id=$("${dc[@]}" ps -q "$broker")
      status=$(docker inspect -f '{{if .State.Health}}{{.State.Health.Status}}{{else}}{{.State.Status}}{{end}}' "$id" 2>/dev/null || true)
      [[ "$status" == healthy ]] || ready=0
    done
    [[ "$ready" -eq 1 ]] && break; sleep 2
  done
  [[ "${ready:-0}" -eq 1 ]] || { "${dc[@]}" ps; echo "logical brokers did not become healthy" >&2; exit 3; }
  "${dc[@]}" run --rm client '/opt/kafka/bin/kafka-metadata-quorum.sh --bootstrap-server broker1:9092 describe --status' >"$out/metadata-quorum.txt"
  "${dc[@]}" ps >"$out/compose-ready.txt"
  echo "prepared project=$project; three logical brokers healthy; one Docker Desktop Linux VM; no benchmark yet"
  exit 0
fi
cleanup(){ set +e; "${dc[@]}" down -v --remove-orphans >"$out/compose-down.log" 2>&1; set -e; }
trap cleanup EXIT INT TERM
events="${ARRAKIS_EVENTS_PER_TRIAL:-2000}"; warmup="${ARRAKIS_WARMUP_EVENTS:-250}"; offered="${ARRAKIS_OFFERED_RATE:-2000}"; record_bytes="${ARRAKIS_RECORD_BYTES:-512}"; trials="${ARRAKIS_TRIALS:-2}"
for value in "$events" "$warmup" "$offered" "$record_bytes" "$trials"; do [[ "$value" =~ ^[0-9]+$ ]] || { echo "sweep numeric options must be non-negative integers" >&2; exit 2; }; done
[[ "$events" -gt 0 && "$offered" -gt 0 && "$trials" -gt 0 && "$trials" -le 3 ]] || { echo "sweep values outside bounded range" >&2; exit 2; }
printf 'case\ttrial\tpartitions\tconsumers\tlinger_ms\tbatch_bytes\tcompression\tevents\twarmup\toffered_rate\trecord_size\tstatus\tp50_ms\tp95_ms\tp99_ms\tconsumer_events_per_s\tack_events_per_s\n' >"$out/results.tsv"
printf '[]\n' >"$out/errors.json"
run_index=0
for partitions in 6 12; do
  for consumers in 1 3; do
    for linger in 0 5; do
      for batch in 16384 65536; do
        for compression in none lz4; do
          for trial in $(seq 1 "$trials"); do
            run_index=$((run_index+1)); topic="arrakis-scale-$run_index"; group="arrakis-scale-group-$run_index"
            "${dc[@]}" run --rm client "/opt/kafka/bin/kafka-topics.sh --bootstrap-server broker1:9092 --create --topic $topic --partitions $partitions --replication-factor 3 --config min.insync.replicas=2" >"$out/$topic-create.log" 2>&1
            args=("--brokers" "broker1:9092" "--topic" "$topic" "--group" "$group" "--events" "$events" "--warmup" "$warmup" "--consumers" "$consumers" "--partitions" "$partitions" "--record-bytes" "$record_bytes" "--rate" "$offered" "--linger-ms" "$linger" "--batch-bytes" "$batch" "--compression" "$compression" "--timeout-s" "90")
            printf '%q ' "$root/bench/kafka_scale/build/arrakis-kafka-scale" "${args[@]}" >"$out/$topic-command.txt"; printf '\n' >>"$out/$topic-command.txt"
            set +e
            "${dc[@]}" run --rm --no-deps native-client /opt/kafka-scale-build/arrakis-kafka-scale "${args[@]}" >"$out/$topic.json" 2>"$out/$topic.log"
            rc=$?
            set -e
            if [[ "$rc" -eq 0 ]]; then
              jq -e --argjson events "$events" --argjson warmup "$warmup" \
                -f "$root/bench/kafka_scale/validate_result.jq" "$out/$topic.json" >/dev/null || {
                echo "native benchmark result failed validity predicate; preserving output and failing trial" >&2
                exit 1
              }
              jq -r --arg topic "$topic" --arg trial "$trial" '[ $topic, $trial, (.configured_topic_partitions|tostring), (.consumers|tostring), (.linger_ms|tostring), (.batch_size_bytes|tostring), .compression, (.events_requested|tostring), (.warmup_events|tostring), (.offered_rate_per_sec|tostring), (.configured_record_bytes_minimum|tostring), "pass", (.p50_latency_ms|tostring), (.p95_latency_ms|tostring), (.p99_latency_ms|tostring), (.consumer_measured_events_per_second|tostring), (.ack_measured_events_per_second|tostring) ] | @tsv' "$out/$topic.json" >>"$out/results.tsv"
            else
              jq -cn --arg topic "$topic" --argjson exit "$rc" --arg log "$out/$topic.log" '{topic:$topic,exit:$exit,log:$log}' >>"$out/errors.json.tmp"
              printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\tfailed\tNA\tNA\tNA\tNA\tNA\n' "$topic" "$trial" "$partitions" "$consumers" "$linger" "$batch" "$compression" "$events" "$warmup" "$offered" "$record_bytes" >>"$out/results.tsv"
            fi
          done
        done
      done
    done
  done
done
if [[ -f "$out/errors.json.tmp" ]]; then jq -s '.' "$out/errors.json.tmp" >"$out/errors.json"; rm "$out/errors.json.tmp"; fi
{
  echo "execution_mode=local_docker_open_loop_bounded_scale_experiment"
  echo "physical_node_count=1 Docker Desktop Linux VM; logical_kafka_broker_containers=3"
  echo "application=standalone C++20 librdkafka producer with N concurrent consumer workers; not backend service path"
  echo "synthetic workload; target producer schedule=${offered} events/s; warmup=${warmup}; measured events=${events}; record bytes minimum=${record_bytes}; trials/config=${trials}"
  echo "consumer assignment stabilization=all workers assigned and stable for 1s before producer start"
  echo "docker_vm=$(docker info --format '{{.OperatingSystem}} {{.Architecture}} {{.NCPU}} CPUs {{.MemTotal}} bytes')"
  echo "container service limits=broker x3 each 0.75 CPU/768MiB; native/client 1 CPU/1GiB"
  echo "host resource/candidate activity at end:"
  docker stats --no-stream --format '{{.Name}} cpu={{.CPUPerc}} memory={{.MemUsage}}'
  echo "other docker containers:"
  docker ps --no-trunc --format '{{.Names}} status={{.Status}} image={{.Image}}'
} >"$out/host-after.txt"
shasum -a 256 "$out"/* >"$out/SHA256SUMS"
echo "completed bounded logical experiment; all failed trials retained; artifact_dir=$out"
