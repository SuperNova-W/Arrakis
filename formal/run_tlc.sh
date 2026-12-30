#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FORMAL="$ROOT/formal"
JAR="$FORMAL/tools/tla2tools.jar"
JAVA="${JAVA:-/opt/homebrew/opt/openjdk@21/bin/java}"
WORKERS=2
SEED=1

if [[ ! -f "$JAR" ]]; then
  echo "Missing pinned TLC jar: $JAR" >&2
  exit 2
fi
if [[ ! -x "$JAVA" ]]; then
  echo "Java 21 executable not found: $JAVA (set JAVA to a Java 21 binary)" >&2
  exit 2
fi

run_id="$(date -u +%Y%m%dT%H%M%SZ)"
result_dir="$FORMAL/results/$run_id"
suffix=0
while [[ -e "$result_dir" ]]; do
  suffix=$((suffix + 1))
  result_dir="$FORMAL/results/${run_id}-${suffix}"
done
mkdir -p "$result_dir"
printf 'run_id=%s\njava=%s\nworkers=%s\nseed=%s\n' \
  "$(basename "$result_dir")" "$JAVA" "$WORKERS" "$SEED" > "$result_dir/run.meta"

overall=0
for config in "$FORMAL"/*.cfg; do
  name="$(basename "$config" .cfg)"
  log="$result_dir/$name.log"
  module="$FORMAL/HybridCheckpointReplay.tla"
  if [[ "$name" == HybridCheckpointBatch* ]]; then
    module="$FORMAL/HybridCheckpointBatch.tla"
  elif [[ "$name" == HybridConcurrentWorkers* ]]; then
    module="$FORMAL/HybridConcurrentWorkers.tla"
  fi
  set +e
  (
    cd "$result_dir"
    "$JAVA" -XX:+UseParallelGC -Xmx1g -cp "$JAR" tlc2.TLC \
      -workers "$WORKERS" -seed "$SEED" -metadir "$result_dir/$name-states" \
      -config "$config" "$module"
  ) >"$log" 2>&1
  status=$?
  set -e

  printf '\n=== %s (exit %s) ===\n' "$name" "$status"
  grep -E 'Model checking completed|states generated|distinct states|depth of the complete|Invariant .*violated|Error:|Finished in' "$log" || true

  expected=""
  case "$name" in
    *NoExactIds*|*TrustNegativeBloom*) expected='NoOccurrenceDoubleCount' ;;
    *DuplicateKafka*) expected='ReadCommittedOutputsAtMostOnce' ;;
    *IgnoreIntraBatchDedup*) expected='NoOccurrenceDoubleCount' ;;
    *NoPgFence*) expected='NoStalePgCommit' ;;
    *NoKafkaFence*) expected='NoStaleKafkaCommit' ;;
    *HybridConcurrentWorkers-OutOfOrder*) expected='PerPartitionProcessingOrder' ;;
  esac
  if [[ -n "$expected" ]]; then
    if [[ $status -eq 0 ]] || ! grep -q "Invariant $expected is violated" "$log"; then
      echo "Expected mutation counterexample $expected was not observed for $name." >&2
      overall=1
    else
      printf 'Expected mutation counterexample observed: %s.\n' "$expected"
    fi
  elif [[ $status -ne 0 ]]; then
    echo "TLC failed for $name; see $log" >&2
    overall=1
  fi
done

printf '\nFull TLC output: %s\n' "$result_dir"
exit "$overall"
