#!/usr/bin/env bash
set -euo pipefail
report=${1:?arrakis-trace-report binary required}
command -v jq >/dev/null || exit 77
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cat > "$tmp/valid.jsonl" <<'JSONL'
{"event_id":"trade-1","parent_id":"","stage":"websocket_receive","session":"session-1","load_source":"synthetic","unix_ns":1000,"monotonic_ns":100,"clock_domain":"linux-boot=test/time-ns=1/clock=CLOCK_MONOTONIC","clock_source":"CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":true,"external_time":false}
{"event_id":"trade-1","parent_id":"","stage":"exchange","session":"session-1","load_source":"synthetic","unix_ns":900,"monotonic_ns":0,"clock_domain":"provider=finnhub/event_time","clock_source":"provider_event_timestamp","clock_uncertainty_ns":0,"clock_domain_verified":false,"external_time":true}
{"event_id":"trade-1","parent_id":"","stage":"producer_enqueue_begin","session":"session-1","load_source":"synthetic","unix_ns":1020,"monotonic_ns":120,"clock_domain":"linux-boot=test/time-ns=1/clock=CLOCK_MONOTONIC","clock_source":"CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":true,"external_time":false}
{"event_id":"trade-1","parent_id":"","stage":"parse_complete","session":"session-1","load_source":"synthetic","unix_ns":1020,"monotonic_ns":120,"external_time":false}
{"event_id":"daily-1","parent_id":"","stage":"daily_feature_consume","session":"session-2","load_source":"synthetic","unix_ns":2000,"monotonic_ns":200,"external_time":false}
{"event_id":"signal-1","parent_id":"daily-1","stage":"signal_emit","session":"session-2","load_source":"synthetic","unix_ns":2060,"monotonic_ns":260,"external_time":false}
{"event_id":"trade-1","parent_id":"","stage":"consume","session":"session-3","load_source":"synthetic","unix_ns":3000,"monotonic_ns":300,"external_time":false}
{"event_id":"trade-1","parent_id":"","stage":"watermark_passed","session":"session-3","load_source":"synthetic","unix_ns":3010,"monotonic_ns":310,"external_time":false}
{"event_id":"trade-1","parent_id":"","stage":"produce_ack","session":"session-1","load_source":"synthetic","unix_ns":1030,"monotonic_ns":130,"external_time":false}
{"event_id":"trade-2","parent_id":"","stage":"websocket_receive","session":"session-1","load_source":"synthetic","unix_ns":1010,"monotonic_ns":110,"clock_domain":"linux-boot=test/time-ns=1/clock=CLOCK_MONOTONIC","clock_source":"CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":true,"external_time":false}
{"event_id":"trade-2","parent_id":"","stage":"consume","session":"session-3","load_source":"synthetic","unix_ns":3010,"monotonic_ns":310,"external_time":false}
{"event_id":"bar-1","parent_id":"trade-1","relation":"raw_occurrence_to_bar","stage":"lineage_edge","session":"session-3","load_source":"synthetic","unix_ns":3020,"monotonic_ns":320,"external_time":false,"source_first_receive_unix_ms":100,"source_last_receive_unix_ms":100}
{"event_id":"bar-1","parent_id":"trade-2","relation":"raw_occurrence_to_bar","stage":"lineage_edge","session":"session-3","load_source":"synthetic","unix_ns":3030,"monotonic_ns":330,"external_time":false,"source_first_receive_unix_ms":101,"source_last_receive_unix_ms":110}
{"event_id":"feature-1","parent_id":"bar-1","relation":"aligned_trigger_bar_to_incremental_feature","stage":"lineage_edge","session":"session-3","load_source":"synthetic","unix_ns":3040,"monotonic_ns":340,"external_time":false,"source_first_receive_unix_ms":100,"source_last_receive_unix_ms":110}
{"event_id":"bar-1","parent_id":"","stage":"feature_bar_consume","session":"session-3","load_source":"synthetic","unix_ns":3050,"monotonic_ns":350,"external_time":false}
{"event_id":"bar-1","parent_id":"","stage":"bar_checkpoint_persist","session":"session-3","load_source":"synthetic","unix_ns":3060,"monotonic_ns":360,"clock_domain":"linux-boot=test/time-ns=1/clock=CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":true,"external_time":false}
{"event_id":"bar-1","parent_id":"","stage":"emit","session":"session-3","load_source":"synthetic","unix_ns":3080,"monotonic_ns":380,"clock_domain":"linux-boot=test/time-ns=1/clock=CLOCK_MONOTONIC","clock_source":"CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":true,"external_time":false}
{"event_id":"bar-1","parent_id":"trade-1","relation":"raw_occurrence_to_emit","stage":"lineage_edge","session":"session-3","load_source":"synthetic","unix_ns":3070,"monotonic_ns":370,"external_time":false,"source_first_receive_unix_ms":100,"source_last_receive_unix_ms":100}
{"event_id":"feature-1","parent_id":"","stage":"incremental_feature_publish_complete","session":"session-3","load_source":"synthetic","unix_ns":3070,"monotonic_ns":370,"external_time":false}
{"event_id":"trade-cross","parent_id":"","stage":"producer_enqueue_begin","session":"session-1","load_source":"synthetic","unix_ns":5000,"monotonic_ns":1000,"clock_domain":"linux-boot=test/time-ns=1/clock=CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":true,"external_time":false}
{"event_id":"trade-cross","parent_id":"","stage":"consume","session":"session-5","load_source":"synthetic","unix_ns":5200,"monotonic_ns":2200,"clock_domain":"linux-boot=test/time-ns=1/clock=CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":true,"external_time":false}
{"event_id":"trade-unknown","parent_id":"","stage":"producer_enqueue_begin","session":"session-6","load_source":"synthetic","unix_ns":6000,"monotonic_ns":1000,"clock_domain":"process=6/clock=CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":false,"external_time":false}
{"event_id":"trade-unknown","parent_id":"","stage":"consume","session":"session-7","load_source":"synthetic","unix_ns":6100,"monotonic_ns":1100,"clock_domain":"process=7/clock=CLOCK_MONOTONIC","clock_uncertainty_ns":2,"clock_domain_verified":false,"external_time":false}
{"event_id":"transaction-1","parent_id":"","stage":"checkpoint_persist","session":"session-4","load_source":"synthetic","unix_ns":4000,"monotonic_ns":400,"external_time":false}
{"event_id":"transaction-1","parent_id":"","stage":"kafka_transaction_commit","session":"session-4","load_source":"synthetic","unix_ns":4050,"monotonic_ns":450,"external_time":false}
{"stage":"trace_summary","session":"session-1","written":2,"suppressed":0}
{"stage":"trace_summary","session":"session-2","written":2,"suppressed":0}
{"stage":"trace_summary","session":"session-3","written":5,"suppressed":0}
{"stage":"trace_summary","session":"session-4","written":2,"suppressed":0}
JSONL
"$report" "$tmp/valid.jsonl" > "$tmp/result.json"
jq -e '.parent_link_coverage.references == 5 and
    .parent_link_coverage.resolved == 5 and .parent_link_coverage.missing == 0 and
    .stages.daily_feature_consume_to_signal_emit.parent_linked_samples == 1 and
    .stages.daily_feature_consume_to_signal_emit.count == 1 and
    .stages.daily_feature_consume_to_signal_emit.p50_us == 1 and
    .stages.websocket_receive_to_parse_complete.p50_us == 1 and
    .stages.exchange_to_websocket_receive.source_clock_offset_unbounded == 1 and
    .stages.exchange_to_websocket_receive.source_clock_offset_status == "unbounded; source and host clocks are unsynchronized" and
    .stages.producer_enqueue_begin_to_produce_ack.count == 1 and
    .stages.consume_to_watermark_passed.count == 1 and
    .lineage_edges.raw_occurrence_to_bar.edges == 2 and
    .lineage_edges.raw_occurrence_to_bar.max_parents_per_child_fanin == 2 and
    .lineage_edges.raw_occurrence_to_bar.with_source_receive_bounds == 2 and
    .lineage_edges.aligned_trigger_bar_to_incremental_feature.edges == 1 and
    .lineage_spans.raw_occurrence_to_bar_to_bar_checkpoint_persist.linked_edges == 2 and
    .lineage_spans.raw_occurrence_to_bar_to_bar_checkpoint_persist.duration.count == 2 and
    .lineage_spans.raw_occurrence_to_emit_to_emit.duration.count == 1 and
    .lineage_spans.raw_occurrence_to_emit_watermark_passed_to_emit.duration.count == 1 and
    .lineage_spans.raw_occurrence_to_emit_watermark_passed_to_emit.duration.p50_us == 1 and
    .lineage_spans.aligned_trigger_bar_to_incremental_feature_to_incremental_feature_publish_complete.duration.count == 1 and
    .stages.producer_enqueue_begin_to_consume.count == 1 and
    .stages.producer_enqueue_begin_to_consume.cross_clock_unmeasured == 2 and
    .stages.producer_enqueue_begin_to_consume.measurement_clock == "shared verified linux boot/time-namespace CLOCK_MONOTONIC" and
    .stages.checkpoint_persist_to_kafka_transaction_commit.count == 1 and
    .stages.checkpoint_persist_to_kafka_transaction_commit.p50_us == 1 and
    (.path_scope.daily_news_signal | contains("independent of market.features"))' \
    "$tmp/result.json" >/dev/null
head -c 65537 /dev/zero | tr '\0' x > "$tmp/oversized.jsonl"
if "$report" "$tmp/oversized.jsonl" >/dev/null 2>&1; then
  echo 'reporter accepted an oversized JSONL line' >&2
  exit 1
fi
printf '{"stage":"incomplete"}' > "$tmp/truncated.jsonl"
if "$report" "$tmp/truncated.jsonl" >/dev/null 2>&1; then
  echo 'reporter accepted an incomplete final JSONL record' >&2
  exit 1
fi
echo 'PASS: bounded trace input, parent-linked stage and watermark-to-emit timing, market-vs-news path scope, and incomplete-line rejection'
