def pct($values; $percent):
  ($values | sort) as $sorted |
  if ($sorted | length) == 0 then null
  else $sorted[((($sorted | length) - 1) * $percent | floor)] end;
[
  {name:"postgres_checkpoint_transaction", begin:"postgres_checkpoint_begin", end_stage:"postgres_checkpoint_commit"},
  {name:"postgres_bar_transaction", begin:"postgres_bar_transaction_begin", end_stage:"postgres_bar_transaction_commit"},
  {name:"hybrid_kafka_transaction_including_offset_commit", begin:"kafka_transaction_begin", end_stage:"kafka_transaction_commit"},
  {name:"legacy_outbox_publish_including_flush", begin:"legacy_outbox_publish_begin", end_stage:"legacy_outbox_publish_complete"},
  {name:"legacy_offset_commit", begin:"offset_commit_begin", end_stage:"offset_commit_complete"}
] as $specs |
reduce inputs as $record (
  {begins:{}, values:{}};
  ([$specs[] | select(.begin == $record.stage)] | first) as $begin |
  if $begin != null then
    .begins[$begin.name][$record.event_id] = ($record.monotonic_ns | tonumber)
  else
    ([$specs[] | select(.end_stage == $record.stage)] | first) as $finish |
    if $finish != null and .begins[$finish.name][$record.event_id] != null then
      .values[$finish.name] = ((.values[$finish.name] // []) +
        [((($record.monotonic_ns | tonumber) - .begins[$finish.name][$record.event_id]) / 1000000)])
    else . end
  end
) |
[$specs[] as $span | (.values[$span.name] // []) as $values |
  {span:$span.name,count:($values|length),p50_ms:pct($values;0.50),p99_ms:pct($values;0.99)}]
