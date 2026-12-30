#!/usr/bin/env bash
set -euo pipefail
if [[ $# != 2 ]]; then echo "usage: $0 AGGREGATION-TRACE.jsonl OUTPUT.json" >&2; exit 2; fi
input=$1
output=$2
samples="${output%.json}.samples.tsv"
: > "$samples"
jq -r 'select(.stage=="postgres_checkpoint_begin" or .stage=="postgres_checkpoint_commit" or
             .stage=="postgres_bar_transaction_begin" or .stage=="postgres_bar_transaction_commit" or
             .stage=="kafka_transaction_begin" or .stage=="kafka_transaction_commit" or
             .stage=="legacy_outbox_publish_begin" or .stage=="legacy_outbox_publish_complete" or
             .stage=="offset_commit_begin" or .stage=="offset_commit_complete" or
             .stage=="exact_ledger_precheck_begin" or .stage=="exact_ledger_precheck_complete") |
          [.event_id,.stage,.monotonic_ns] | @tsv' "$input" |
  awk -F '\t' -v out="$samples" '
    BEGIN {
      begin["postgres_checkpoint_begin"]="postgres_checkpoint_transaction";
      finish["postgres_checkpoint_commit"]="postgres_checkpoint_transaction";
      begin["postgres_bar_transaction_begin"]="postgres_bar_transaction";
      finish["postgres_bar_transaction_commit"]="postgres_bar_transaction";
      begin["kafka_transaction_begin"]="hybrid_kafka_transaction_including_offset_commit";
      finish["kafka_transaction_commit"]="hybrid_kafka_transaction_including_offset_commit";
      begin["legacy_outbox_publish_begin"]="legacy_outbox_publish_including_flush";
      finish["legacy_outbox_publish_complete"]="legacy_outbox_publish_including_flush";
      begin["offset_commit_begin"]="legacy_offset_commit";
      finish["offset_commit_complete"]="legacy_offset_commit";
      begin["exact_ledger_precheck_begin"]="hybrid_exact_ledger_precheck";
      finish["exact_ledger_precheck_complete"]="hybrid_exact_ledger_precheck";
    }
    {
      key=$1 SUBSEP (begin[$2] != "" ? begin[$2] : finish[$2]);
      if (begin[$2] != "") { started[key]=$3+0; next; }
      if (finish[$2] != "" && key in started) {
        printf "%s\t%.6f\n", finish[$2], (($3+0)-started[key])/1000000 >> out;
        delete started[key];
      }
    }
  '
names=(hybrid_exact_ledger_precheck postgres_checkpoint_transaction postgres_bar_transaction hybrid_kafka_transaction_including_offset_commit legacy_outbox_publish_including_flush legacy_offset_commit)
printf '[' > "$output"
first=1
for name in "${names[@]}"; do
  count=$(awk -F '\t' -v name="$name" '$1==name {n++} END {print n+0}' "$samples")
  p50=$(sort -t $'\t' -k2,2n "$samples" | awk -F '\t' -v name="$name" -v n="$count" '$1==name {i++; if(i==int((n-1)*0.50)+1) print $2}')
  p99=$(sort -t $'\t' -k2,2n "$samples" | awk -F '\t' -v name="$name" -v n="$count" '$1==name {i++; if(i==int((n-1)*0.99)+1) print $2}')
  [[ -n "$p50" ]] || p50=null
  [[ -n "$p99" ]] || p99=null
  (( first )) || printf ',' >> "$output"
  first=0
  jq -cn --arg name "$name" --argjson count "$count" --argjson p50 "$p50" --argjson p99 "$p99" \
    '{span:$name,count:$count,p50_ms:$p50,p99_ms:$p99}' >> "$output"
done
printf ']' >> "$output"
