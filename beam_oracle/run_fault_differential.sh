#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
java_home="${JAVA_HOME:-/opt/homebrew/opt/openjdk@21}"
artifact_root="${1:-$root/experiments/results}"
out="${2:-$(mktemp -d)}"
only="${3:-}"
sample_limit="${4:-0}"
[[ "$sample_limit" =~ ^[0-9]+$ ]] || { echo "sample limit must be a nonnegative integer" >&2; exit 2; }
mkdir -p "$out"
artifact_names=(
  2026-12-04-hybrid-fault-matrix-smoke-v1 \
  2026-12-04-hybrid-fault-matrix-10-v1 \
  2026-12-04-hybrid-fault-matrix-broker-restart-v3 \
  2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild2 \
  2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild3 \
  2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild4 \
  2026-12-04-hybrid-fault-matrix-broker-restart-v5 \
  2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild5 \
  2026-12-05-hybrid-fault-matrix-netem-v1-retry1)
for artifact in "$artifact_root"/2026-12-05-fault-campaign-v1-batch[0-9][0-9] \
  "$artifact_root"/2026-12-05-fault-campaign-v1-batch[0-9][0-9]-continuation \
  "$artifact_root"/2026-12-06-fault-campaign-v3-batch[0-9][0-9]; do
  [[ -d "$artifact" ]] && artifact_names+=("${artifact##*/}")
done
for name in "${artifact_names[@]}"; do
  if [[ -n "$only" && ",$only," != *",$name,"* ]]; then continue; fi
  artifact="$artifact_root/$name"
  [[ -f "$artifact/all-input-traces.jsonl" && -f "$artifact/expected-bars-normalized.jsonl" && \
     -f "$artifact/read-committed-bars-normalized.jsonl" ]] || {
    printf 'SKIP %s: missing staged inputs or normalized recovered bars\n' "$name"
    continue
  }
  diff -u \
    <(jq -r '.bar_id' "$artifact/expected-bars-normalized.jsonl" | sort) \
    <(jq -r '.bar_id' "$artifact/read-committed-bars-normalized.jsonl" | sort) || {
      printf 'FAIL %s: recovered bar ID multiset differs from the trial audit expectation\n' "$name"; exit 1;
    }
  late_is_recovered=1
  if [[ ! -f "$artifact/read-committed-late.jsonl" ]]; then
    [[ -f "$artifact/late-expectations.jsonl" ]] || { printf 'SKIP %s: no recovered late output or saved late expectation\n' "$name"; continue; }
    late_is_recovered=0
  fi
  while IFS= read -r seed; do
    [[ -n "$seed" ]] || continue
    case_dir="$out/$name/$seed"
    mkdir -p "$case_dir"
    prefix="clock-fixture:$seed:"
    jq -c --arg s "$seed" 'select((.occurrence_id // "") | contains($s))' \
      "$artifact/all-input-traces.jsonl" >"$case_dir/input.jsonl"
    jq -r --arg p "$prefix" 'select(any(.trade_event_ids[]?; startswith($p))) | .bar_id' \
      "$artifact/expected-bars-normalized.jsonl" | sort -u | jq -R . | jq -s . >"$case_dir/bar-ids.json"
    jq -c --slurpfile ids "$case_dir/bar-ids.json" \
      'select(.bar_id as $id | $ids[0] | index($id))' \
      "$artifact/read-committed-bars-normalized.jsonl" >"$case_dir/expected-bars.jsonl"
    if (( late_is_recovered )); then
      jq -c --arg p "$prefix" 'select((.source_occurrence_id // "") | startswith($p))' \
        "$artifact/read-committed-late.jsonl" >"$case_dir/expected-late.jsonl"
    else
      jq -c --arg p "$prefix" 'select((.occurrence_id // "") | startswith($p))' \
        "$artifact/late-expectations.jsonl" >"$case_dir/expected-late.jsonl"
    fi
    [[ -s "$case_dir/expected-bars.jsonl" && -s "$case_dir/expected-late.jsonl" ]] || {
      printf 'FAIL %s %s: empty recovered bar or saved late subset\n' "$name" "$seed"; exit 1;
    }
    printf 'RUN %s %s input=%s bars=%s late=%s\n' "$name" "$seed" \
      "$(wc -l <"$case_dir/input.jsonl" | tr -d ' ')" \
      "$(wc -l <"$case_dir/expected-bars.jsonl" | tr -d ' ')" \
      "$(wc -l <"$case_dir/expected-late.jsonl" | tr -d ' ')"
    (cd "$root" && JAVA_HOME="$java_home" PATH="$java_home/bin:$PATH" \
      mvn -f beam_oracle/pom.xml -q compile exec:java \
      -Dexec.args="--input $case_dir/input.jsonl --expected $case_dir/expected-bars.jsonl --expected-late $case_dir/expected-late.jsonl --symbol XLK --watermark-mode feed-idleness --compare-core-fields true") \
      >"$case_dir/beam.log" 2>&1 || { cat "$case_dir/beam.log"; exit 1; }
    cat "$case_dir/beam.log" | grep -E 'late-event set: MATCH|canonical comparison: MATCH|runner=Apache Beam'
    if (( late_is_recovered )); then printf 'PASS %s %s bars+recovered-late\n' "$name" "$seed";
    else printf 'PARTIAL %s %s bars+late-expectation-only (recovered late JSONL absent)\n' "$name" "$seed"; fi
  done < <(jq -rs '[.[] | (.occurrence_id // empty | capture("clock-fixture:(?<seed>[0-9]+):").seed)] | unique[]' "$artifact/all-input-traces.jsonl" | if (( sample_limit > 0 )); then head -n "$sample_limit"; else cat; fi)
done
printf 'artifact_comparison_dir=%s\n' "$out"
