def pct($values; $percent):
  ($values | sort) as $sorted |
  if ($sorted | length) == 0 then null
  else $sorted[((($sorted | length) - 1) * $percent | floor)] end;
(reduce inputs as $record (
  {websocket_receive:{}, producer_enqueue_begin:{}, produce_ack:{}, consume:{}};
  if (.[$record.stage] != null and $record.event_id != null) then
    .[$record.stage][$record.event_id] = ($record.monotonic_ns | tonumber)
  else . end
)) as $points |
[$points.websocket_receive | to_entries[] |
  . as $receive |
  {event_id:$receive.key, receive_ns:$receive.value,
   enqueue_ns:$points.producer_enqueue_begin[$receive.key],
   ack_ns:$points.produce_ack[$receive.key], consume_ns:$points.consume[$receive.key]}] as $events |
($events | map(.receive_ns) | min) as $first_receive |
[$events[] | . + {bucket:(((.receive_ns - $first_receive) / 1000000000 / $period_seconds) | floor)}]
| group_by(.bucket)
| map(. as $bucket_events |
  ([$bucket_events[] | select(.enqueue_ns != null and .consume_ns != null)
     | (.consume_ns - .enqueue_ns) / 1000000]) as $enqueue_consume |
  ([$bucket_events[] | select(.ack_ns != null and .consume_ns != null)
     | (.consume_ns - .ack_ns) / 1000000]) as $ack_consume |
  {bucket:($bucket_events[0].bucket),
   interval_start_seconds:($bucket_events[0].bucket * $period_seconds),
   offered:($bucket_events|length),
   acknowledged:([$bucket_events[]|select(.ack_ns!=null)]|length),
   consumed:([$bucket_events[]|select(.consume_ns!=null)]|length),
   enqueue_to_consume_samples:($enqueue_consume|length),
   enqueue_to_consume_p50_ms:pct($enqueue_consume;0.50),
   enqueue_to_consume_p99_ms:pct($enqueue_consume;0.99),
   ack_to_consume_p99_ms:pct($ack_consume;0.99)})
