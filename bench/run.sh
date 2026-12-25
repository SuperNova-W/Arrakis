#!/usr/bin/env bash
# Save command, environment, machine-readable results, and failures together.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
mode=${1:-loopback}
out=${2:-"$root/bench/results/$(date -u +%Y%m%dT%H%M%SZ)-$mode"}
mkdir -p "$out"
out=$(cd -- "$out" && pwd)
backend_build=${ARRAKIS_BACKEND_BUILD:-"$root/backend/build/release"}
{
    date -u
    uname -a
    git -C "$root" rev-parse HEAD
    git -C "$root" status --porcelain
    cmake --version
    c++ --version
    if [[ $(uname -s) == Darwin ]]; then
        sysctl -n machdep.cpu.brand_string hw.memsize
    elif [[ -r /proc/cpuinfo ]]; then
        sed -n '1,12p' /proc/cpuinfo
        sed -n '1,3p' /proc/meminfo
    fi
    if command -v pkg-config >/dev/null; then
        pkg-config --modversion rdkafka protobuf 2>/dev/null || true
    fi
} > "$out/environment.txt"
if command -v shasum >/dev/null; then
    (cd "$root"; git ls-files --cached --others --exclude-standard -- \
        'bench/*.cpp' 'bench/*.hpp' 'bench/*.c' 'bench/*.h' 'bench/*CMakeLists.txt' 'bench/*.sh' \
        'backend/include/arrakis/observability/*' | sort -u | \
        while IFS= read -r file; do shasum -a 256 "$file"; done
        shasum -a 256 backend/src/kafka.cpp backend/include/arrakis/streaming/kafka.hpp \
            backend/libs/serialization/src/serialization.cpp backend/proto/trade_event.proto \
            backend/proto/event_metadata.proto) > "$out/source-SHA256SUMS"
fi
if [[ "$mode" != loopback ]] && command -v docker >/dev/null; then
    docker image inspect bitnamilegacy/kafka:3.8 --format '{{json .RepoDigests}}' > "$out/broker-image.txt" 2>/dev/null || true
fi
run() {
    if command -v shasum >/dev/null; then shasum -a 256 "$1" > "$out/binary-SHA256SUMS"; fi
    printf '%q ' "$@" > "$out/command.txt"
    printf '\n' >> "$out/command.txt"
    local status=0
    "$@" > "$out/result.json" 2> "$out/stderr.txt" || status=$?
    printf '{"exit_code":%d}\n' "$status" > "$out/status.json"
    return "$status"
}
case "$mode" in
  loopback)
    cmake -S "$root/bench" -B "$root/backend/build/v2-bench" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$root/backend/build/v2-bench" --parallel 4
    run "$root/backend/build/v2-bench/arrakis-stream-benchmark" \
        --events "${EVENTS:-10000}" --rate "${RATE:-10000}" \
        --samples "$out/samples.json"
    ;;
  kafka)
    cmake -S "$root/backend" -B "$backend_build" -DCMAKE_BUILD_TYPE=Release -DARRAKIS_BUILD_STREAM_BENCHMARKS=ON
    cmake --build "$backend_build" --target arrakis-stream-benchmark --parallel 4
    run "$backend_build/v2-bench/arrakis-stream-benchmark" --transport kafka \
        --brokers "${BROKERS:-localhost:9094}" --events "${EVENTS:-100000}" \
        --rate "${RATE:-100000}" --warmup "${WARMUP:-5000}" --samples "$out/samples.json"
    ;;
  legacy)
    cmake --build "$backend_build" --target arrakis-kafka-benchmark --parallel 4
    topic="arrakis.v2.legacy.$(date -u +%s).$$"
    docker exec "${KAFKA_CONTAINER:-arrakis-v2-bench-kafka-1}" kafka-topics.sh \
        --bootstrap-server localhost:9092 --create --topic "$topic" --partitions 6 --replication-factor 1
    # Legacy harness requires a fresh topic and does not guard producer exceptions
    # with a joining thread. Kept as historical evidence, not used for correctness.
    run "$backend_build/arrakis-kafka-benchmark" --brokers "${BROKERS:-localhost:9094}" \
        --topic "$topic" --events "${EVENTS:-100000}" --warmup "${WARMUP:-5000}" --no-commit
    ;;
  *) echo 'usage: bench/run.sh {loopback|kafka|legacy} [artifact-directory]' >&2; exit 1 ;;
esac
if command -v shasum >/dev/null; then
    shasum -a 256 "$out/result.json" "$out/command.txt" > "$out/SHA256SUMS"
fi
cat "$out/result.json"
