#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 4 ]]; then
  echo "usage: $0 INPUT.tsv OUTPUT.tsv ARTIFACT_ROOT [ARTIFACT_ROOT ...]" >&2
  exit 2
fi
input=$1
output=$2
shift 2
roots=("$@")
[[ -r "$input" ]] || { echo "missing input summary: $input" >&2; exit 2; }

span_stats() {
  local samples=$1 span=$2
  awk -F '\t' -v span="$span" '$1==span {print $2}' "$samples" | sort -n | awk '
    { values[NR]=$1 }
    END {
      n=NR
      if (!n) { print "null\tnull\tnull"; exit }
      p50=values[int((n-1)*0.50)+1]
      p99=values[int((n-1)*0.99)+1]
      p999=values[int((n-1)*0.999)+1]
      printf "%.6f\t%.6f\t%.6f\n", p50, p99, p999
    }'
}

printf 'sync_commit\tmode\tbatch_records\toffered_trades_per_second\tcheckpoint_commits\tp50_ms\tp99_ms\tp99_9_ms\toffered\tacknowledged\tconsumed\tconsumed_over_ack_ratio\tsteady_p99_first_ms\tsteady_p99_last_ms\tpersistent_backlog\tsustainable\tkafka_p50_ms\tkafka_p99_ms\tkafka_p99_9_ms\trecovery_pass\tdatabase_bars\tread_committed_kafka_bars\tduplicate_committed_event_ids\tdurability_configuration_safe\n' > "$output"
while IFS=$'\t' read -r sync mode batch rate rest; do
  [[ "$sync" == sync_commit ]] && continue
  if [[ "$mode" == per_record ]]; then config="per_record-sync-$sync"; else config="batch-$batch-sync-$sync"; fi
  samples=""
  recovery=""
  for artifact_root in "${roots[@]}"; do
    candidate="$artifact_root/$config/rate-$rate/operation_spans.samples.tsv"
    [[ -r "$candidate" ]] && { samples=$candidate; break; }
  done
  [[ -n "$samples" ]] || { echo "missing span samples for $config at $rate" >&2; exit 1; }
  for artifact_root in "${roots[@]}"; do
    if [[ "$config" == per_record-sync-on && -r "$artifact_root/fault-per_record-sync-on/01-result.txt" ]]; then
      recovery="$artifact_root/fault-per_record-sync-on"
      break
    fi
    if [[ -r "$artifact_root/fault-retry-$config/01-result.txt" ]]; then
      recovery="$artifact_root/fault-retry-$config"
      break
    fi
  done
  [[ -n "$recovery" ]] || { echo "missing recovery audit for $config" >&2; exit 1; }
  read -r kafka_p50 kafka_p99 kafka_p999 <<< "$(span_stats "$samples" hybrid_kafka_transaction_including_offset_commit)"
  result_line=$(cat "$recovery/01-result.txt")
  recovery_pass=false
  [[ "$result_line" == *'status=137'* && "$result_line" == *'database_bars=108'* && "$result_line" == *'read_committed_kafka_bars=108'* && "$result_line" == *'duplicate_committed_event_ids=0'* ]] && recovery_pass=true
  db_bars=$(sed -n 's/.*database_bars=\([0-9][0-9]*\).*/\1/p' <<< "$result_line")
  kafka_bars=$(sed -n 's/.*read_committed_kafka_bars=\([0-9][0-9]*\).*/\1/p' <<< "$result_line")
  duplicates=$(sed -n 's/.*duplicate_committed_event_ids=\([0-9][0-9]*\).*/\1/p' <<< "$result_line")
  durability_safe=$(jq -sr 'map(select(.event=="postgres_durability_settings")) | if length>0 then .[-1].durability_configuration_safe else "unavailable" end' "$recovery/01-base-service.log")
  awk -F '\t' -v sync="$sync" -v mode="$mode" -v batch="$batch" -v rate="$rate" -v kafka50="$kafka_p50" -v kafka99="$kafka_p99" -v kafka999="$kafka_p999" -v recovery="$recovery_pass" -v db="$db_bars" -v kafka="$kafka_bars" -v dup="$duplicates" -v safe="$durability_safe" '
    NR>1 && $1==sync && $2==mode && $3==batch && $4==rate {print $0 "\t" kafka50 "\t" kafka99 "\t" kafka999 "\t" recovery "\t" db "\t" kafka "\t" dup "\t" safe; found=1}
    END {if (!found) exit 1}' "$input" >> "$output"
done < "$input"
