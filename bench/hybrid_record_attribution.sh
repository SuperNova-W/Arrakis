#!/usr/bin/env bash
set -euo pipefail
if [[ $# -ne 2 ]]; then
  echo "usage: $0 AGGREGATION-TRACE.jsonl OFFERED-TRADES-PER-SECOND" >&2
  exit 2
fi
trace=$1
rate=$2
[[ -r "$trace" && "$rate" =~ ^[1-9][0-9]*$ ]] || { echo "trace must be readable and offered rate a positive integer" >&2; exit 2; }
jq -s --argjson offered_rate "$rate" '
def pct($values; $p): ($values|sort) as $s | if ($s|length)==0 then null else $s[((($s|length)-1)*$p|floor)] end;
(reduce (.[] | select(.stage=="consume" or .stage=="aggregation_admitted" or .stage=="postgres_checkpoint_begin" or .stage=="postgres_checkpoint_commit" or .stage=="kafka_transaction_begin" or .stage=="kafka_transaction_commit")) as $r ({}; .[$r.event_id][$r.stage]=($r.monotonic_ns|tonumber))) as $events |
[ $events | to_entries[] | .value as $t |
  select($t.consume!=null and $t.postgres_checkpoint_begin!=null and $t.postgres_checkpoint_commit!=null and $t.kafka_transaction_begin!=null and $t.kafka_transaction_commit!=null) |
  {consume_to_pg_begin_ms:(($t.postgres_checkpoint_begin-$t.consume)/1000000),
   pg_checkpoint_ms:(($t.postgres_checkpoint_commit-$t.postgres_checkpoint_begin)/1000000),
   pg_commit_to_kafka_begin_ms:(($t.kafka_transaction_begin-$t.postgres_checkpoint_commit)/1000000),
   kafka_transaction_including_offset_commit_ms:(($t.kafka_transaction_commit-$t.kafka_transaction_begin)/1000000),
   consume_to_kafka_commit_ms:(($t.kafka_transaction_commit-$t.consume)/1000000)}
] as $rows |
{event_count:($rows|length),offered_rate_trades_per_second:$offered_rate,
 per_record_offered_interval_ms:(1000/$offered_rate),
 p50_ms:{consume_to_pg_begin:pct([$rows[].consume_to_pg_begin_ms];0.50),pg_checkpoint:pct([$rows[].pg_checkpoint_ms];0.50),pg_commit_to_kafka_begin:pct([$rows[].pg_commit_to_kafka_begin_ms];0.50),kafka_transaction_including_offset_commit:pct([$rows[].kafka_transaction_including_offset_commit_ms];0.50),consume_to_kafka_commit:pct([$rows[].consume_to_kafka_commit_ms];0.50)},
 p99_ms:{consume_to_pg_begin:pct([$rows[].consume_to_pg_begin_ms];0.99),pg_checkpoint:pct([$rows[].pg_checkpoint_ms];0.99),pg_commit_to_kafka_begin:pct([$rows[].pg_commit_to_kafka_begin_ms];0.99),kafka_transaction_including_offset_commit:pct([$rows[].kafka_transaction_including_offset_commit_ms];0.99),consume_to_kafka_commit:pct([$rows[].consume_to_kafka_commit_ms];0.99)},
 clock_boundary_note:"consume is marked after consumer.poll returns; poll wait is unmeasured. The Kafka transaction span includes the transactional source-offset commit. Percentiles are per component and are not additive."
}' "$trace"
