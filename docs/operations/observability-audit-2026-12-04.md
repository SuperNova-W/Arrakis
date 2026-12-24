# Observability configuration audit (2026-12-04)

## Metric-name audit

Compared metric names used by `backend/prometheus-alerts.yml`, `backend/grafana/dashboards/market-stream.json`, and the freshness-rule generator with literal metric registrations in `backend/src/`, `backend/include/`, and `backend/services/`.

- No definite absent C++ metric registration was found for an alert expression or Grafana panel query. The check accounted for Prometheus histogram `_bucket`/`_count` suffixes and metric names with labels embedded in source registration strings.
- Native `promtool check rules backend/prometheus-alerts.yml` passed and reported 16 rules.
- `python3 -m json.tool backend/grafana/dashboards/market-stream.json` parsed the dashboard JSON successfully. `promtool` does not provide a dashboard-validation command; this validates JSON syntax, not Grafana query execution or rendering.
- No Prometheus server/TSDB or Docker runtime validation was performed. Alert trigger/clear behavior and dashboards still need fixture/runtime validation under the SLO decision gate.

## Source-side gaps (not configuration mismatches)

- The C++ bar-aggregator exposes internal finalized-bar invariants for constituent count, constituent identity, and receive bounds (`backend/services/bar_aggregator/src/main.cpp`). They do not establish expected-input or primary-window completeness. The handoff explicitly identifies a durable admission-disposition/completeness auditor as missing (`handoff/ARRAKIS_V2_HANDOFF.md`, Remaining work item 6).
- No numeric freshness/correctness SLO or error budget is selected. Rule thresholds in `backend/prometheus-alerts.yml` are operational defaults/configuration, not user-approved targets. The configurable freshness-rule generator is not a selected SLO.
- Existing source metrics include Bloom positive hints, exact ledger lookups, Bloom duplicate misses/false-positive hints, watermark advances, and a safe-PostgreSQL-configuration gauge in `backend/services/bar_aggregator/src/main.cpp`; the distinct outcome contract and dashboard presentation are added below.
- Stage histograms cover bar-handler processing, feature source-receive-to-checkpoint, and daily-feature-to-signal checkpoint. They do not compose into one compatible-clock raw-event-to-signal/UI latency. The ARM64 container smoke used separate time namespaces and the full end-to-end latency remains unmeasured (`handoff/ARRAKIS_V2_HANDOFF.md`, Verified evidence item 5).
- Alert rules have no notification receiver configured (also noted in `docs/operations/runbook.md`).

No numeric thresholds were tuned and no SLO, error budget, or alert receiver was added by this audit.

- In `bloom_exact` mode, the bar aggregator exports mutually exclusive counters for hint-negative new occurrences, hint-positive durable duplicates, hint-positive durable misses (Bloom false positives; events remain eligible for admission), and hint-negative durable duplicates (reported by the pre-existing `arrakis_dedup_bloom_duplicate_misses_total`; expected after restart because the RAM hint is not reseeded, and after slice rotation, so no alert is attached); counters have no symbol label and are visualized in the stream dashboard.

## Seven-metric contract

### State before this change

- Event-time lag: absent. Existing ingestion-to-feature freshness metrics measure source receive to a later checkpoint, not event-time lag at aggregator consume.
- Watermark lag: absent as a lag gauge. `arrakis_watermark_event_time_advances_total` and `arrakis_watermark_idle_advances_total` were counters, not lag.
- Late-event rate: absent. `trade_events_dead_lettered_total` did not include the late-trade side output, and there was no matching processed-event denominator.
- Dedup hit rate: partial. `trade_events_duplicate_total` and the Bloom/exact classification counters were counters without a mode-labeled denominator; Bloom metrics describe hints, not the overall exact hit rate.
- Checkpoint duration: partial histograms existed as `arrakis_aggregation_postgres_checkpoint_seconds` and `arrakis_aggregation_kafka_transaction_seconds`, both unlabeled and without a `per_record`/`batch` split. They used the local registry's fixed buckets, but no explicit metric contract.
- Consumer lag: partial gauges existed (`kafka_consumer_lag_messages_estimate`, `kafka_consumer_lag_partitions_estimated`, `kafka_consumer_lag_partitions_assigned`, and `kafka_consumer_lag_available`). The sampled value was broker high watermark minus committed offset, aggregate only, not current consumer position per partition.
- p99 per stage: partial. `bar_aggregator_processing_seconds` existed, plus feature/news histograms for their own checkpoint intervals. They did not provide the four requested named transition intervals.

All newly introduced families are emitted from the corresponding C++ runtime services. Existing generic processing and Bloom classification metrics remain available for continuity.

Labels are intentionally limited to configured mode names, the configured ETF symbol universe, four fixed stage names, two checkpoint stores, and the bounded Kafka partition set. No event ID, offset, arbitrary topic, or unbounded symbol label is permitted. Histograms are fixed-bucket cumulative Prometheus histograms (not summaries), with second bounds `0.0001, 0.0005, 0.001, 0.0025, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10, 15, 20, 25, 30, 45, 60` and `+Inf`. This spans 0.1 ms through the requested 30 s and retains coarser overflow visibility up to 60 s.

| Metric family | Type / unit | Labels | Exact meaning and denominator |
|---|---|---|---|
| `arrakis_event_time_lag_seconds` | histogram / seconds | none | At bar-aggregator consume, `system_clock` wall time minus the trade's Unix event time, for non-future timestamps only. This compares the host wall clock with the exchange/provider event clock; clock skew and timestamp quality can bias it and it is not monotonic-clock processing latency. |
| `arrakis_watermark_lag_seconds` | gauge / seconds | `symbol` | Per configured symbol, maximum accepted event time observed minus current candidate watermark, clamped at zero. Updated on accepted unique trades; values can remain stale while a symbol is idle. |
| `arrakis_late_events_total` and `arrakis_market_events_processed_total` | counters / events | none | Late counter increments by late side-output count. Processed denominator increments once for each valid, supported, unique trade passed through aggregation. `rate(late)/rate(processed)` is the late side-output fraction; exact duplicates are excluded. |
| `arrakis_dedup_exact_duplicates_total` and `arrakis_dedup_total` | counters / lookups | `mode` (`per_record`, `batch`) | Exact duplicate outcomes divided by valid/supported exact dedup decision attempts. Includes duplicates detected by the occurrence lookup, batch-local exact set, or PostgreSQL uniqueness race. |
| `arrakis_checkpoint_duration_seconds` | histogram / seconds | `store` (`postgres`, `kafka`), `mode` (`per_record`, `batch`) | Wall duration measured with `steady_clock` around each PostgreSQL checkpoint transaction or Kafka transactional publish/offset commit. Kafka includes retries, pending outbox publishing, and transaction work. |
| `kafka_consumer_partition_lag_messages` | gauge / messages | `partition` | Cached broker high watermark minus current consumer position for each assigned partition, clamped at zero. This is position lag, not committed-offset lag. Existing `kafka_consumer_lag_messages_estimate` is the sum of the same per-partition position estimates; assignment sampling is refreshed during idle polls. |
| `arrakis_stage_duration_seconds` | histogram / seconds | `stage` (`receive_to_enqueue`, `enqueue_to_ack`, `consume_to_watermark`, `watermark_to_emit`) | Monotonic durations: frame receipt to producer enqueue; enqueue to asynchronous Kafka delivery callback; record consume to watermark advancement; watermark advancement to construction of emitted bar/late output payloads. These are local stage measurements and do not compose across processes. |

The first and stage histograms use no summaries; quantiles are estimated in PromQL with `histogram_quantile`. The event-time lag intentionally excludes future-dated messages, so histogram `_count` also reports usable event-time samples. The watermark gauge is updated only when a symbol has a newly accepted occurrence.

## Validation update

Prometheus alert rules are limited to target/lag sample availability and positive error, backpressure, capacity-failure, replay-failure, or dead-letter observations. No fixed lag, latency, utilization, or rate threshold is an SLO or alert criterion. Grafana includes seven panels for the contracts above; dashboard JSON is checked with `jq`.
