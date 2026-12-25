# Latency stage definitions

This document records where each requested stage is timestamped, which clock it uses, and which intervals are safe to calculate. The corrected synthetic result is in [the 2026-12-05 evidence report](../docs/operations/evidence/2026-12-05-latency-anatomy.md); its note explains why the earlier full-run percentiles mixed the consumer-group join transient into steady-state results. The aspirational end-to-end 42 ms figure remains unachieved.

## Stage coverage and clock domains

| Stage | Recording location | Clock domain and meaning | Gap / interpretation |
|---|---|---|---|
| Exchange | `backend/src/market_stream.cpp`, `StageTrace::mark_external` in `backend/include/arrakis/observability/stage_trace.hpp` | `provider=finnhub/event_time`; provider event timestamp | Recorded as external time with `monotonic_ns=0`. Provider and host clocks are unsynchronized. The report says `source_clock_offset_unbounded`; never subtract exchange from receive without an independently established bound. |
| Receive | `backend/src/market_stream.cpp` | Host `CLOCK_MONOTONIC`; wall timestamp is an annotation. Linux boot ID and time-namespace inode identify cross-process compatibility. | Live mode marks WebSocket read completion before buffer conversion. Fixture mode marks scheduled fixture-frame availability/read completion and is synthetic. |
| Parse | `backend/src/market_stream.cpp` | Host `CLOCK_MONOTONIC` | Timestamp is after Finnhub JSON parse. Per-trade normalization follows this frame-level parse mark. |
| Enqueue | `backend/src/market_stream.cpp` | Host `CLOCK_MONOTONIC` | `producer_enqueue_begin` and `producer_enqueue_return` bracket the librdkafka queue API call. Queue-call duration includes local backpressure/retries. |
| Produce ack | `backend/src/market_stream.cpp` delivery callback, reached through `KafkaProducer::publish_observed` in `backend/src/kafka.cpp` | Host `CLOCK_MONOTONIC` | `produce_ack` is the successful librdkafka delivery callback. Failed callbacks are marked separately as `kafka_raw_delivery_failed`. |
| Ack → consume | `bench/trace_report.cpp` pairs `produce_ack` with `consume` by event identity | Shared verified Linux `CLOCK_MONOTONIC` across the ingestion and aggregator sessions | Separates the post-ack interval from enqueue→ack. The interval still includes broker fetch and consumer scheduling; it is not broker-only service time. |
| Consume | `backend/services/bar_aggregator/src/main.cpp` | Host `CLOCK_MONOTONIC` captured immediately after consumer poll returns a record | Measures application observation of the consumed record, not broker fetch start. Both legacy and hybrid paths record `consume`; hybrid also retains `raw_kafka_consume` for prior reports. |
| Watermark | `backend/services/bar_aggregator/src/main.cpp` (`WatermarkTraceTracker`) | Host `CLOCK_MONOTONIC` when the consumer observes the watermark at or beyond the event window end | Recorded per occurrence when the event-time window has actually passed. A bounded 100,000-entry pending trace index caps this diagnostic; overflow contributes to the trace summary's suppressed count. `watermark_advance` is retained as an older advancement-completion mark, not a substitute for this stage. |
| Emit | `backend/services/bar_aggregator/src/main.cpp` | Host `CLOCK_MONOTONIC` after output publication has crossed its visibility boundary | Hybrid: immediately after Kafka transaction commit, which makes the bar visible to `read_committed` consumers. Legacy: after producer flush/delivery and durable outbox acknowledgement; this path is non-transactional. The `raw_occurrence_to_emit` lineage edge connects contributing raw events to the emitted bar ID. |

Stage trace is bounded JSONL, synchronous and diagnostic. The per-process `ARRAKIS_STAGE_TRACE_LIMIT` defaults to 100,000 records and reports suppressed records in its shutdown summary. Tracing can perturb timing; keep the same setting across trials and compare traced and untraced runs before making performance claims.

## What can be measured

`bench/trace_report.cpp` uses HDR Histogram with microsecond recording and three significant digits. It reports p50, p95, p99, p99.9 and max for each valid span. Exchange-to-receive is listed as an unbounded source-clock offset and has no percentile. Cross-process spans are accepted only when the Linux boot ID and time-namespace inode match and both records declare the domain verified. Same-process spans remain comparable within one trace session.

The report lists independent distributions. Do not add their percentiles: enqueue-to-ack and enqueue-to-consume overlap, and event-to-watermark and event-to-emit include different work and causal boundaries. Receive-to-emit is reported separately through the explicit many-to-many lineage edges; it is the closest measured application-path distribution, not a decomposition whose percentiles sum to an end-to-end percentile. The legacy v1 path publishes non-transactionally; hybrid output becomes `read_committed` visible at its Kafka transaction commit. PostgreSQL and Kafka are not one atomic transaction.

## Reproduction harness

The Linux benchmark image runs market ingestion, bar aggregation, and the trace reporter in one container so all application spans share one verified time namespace. Kafka and PostgreSQL run as separate services in a uniquely named Compose project. The helper scripts start those services, apply migrations, and create the default legacy output topics. The harness itself does not manage Docker. Before offered load starts, the harness waits for the aggregator’s direct `kafka_consumer_assigned_partitions` metric to equal the expected partition count and writes that readiness time to `readiness.json`.

```sh
docker build -f bench/latency.Dockerfile -t arrakis-latency:local .
docker compose -p arrakis-latency-example -f bench/latency-infra.compose.yml up -d kafka postgres
docker compose -p arrakis-latency-example -f bench/latency-infra.compose.yml run --rm postgres-migrations
docker compose -p arrakis-latency-example -f bench/latency-infra.compose.yml run --rm kafka-init
bench/latency_anatomy.sh --dry-run
```

The default run schedules 2,200 synthetic fixture frames at 10 frames/s, with 6 Kafka partitions, two Arrakis processes, one consumer, and a 5 second drain. It declares a 30 second cold-start window, reports it independently from later steady-state observations, and requires at least 20,000 steady-state consumed trades. For use in a minimal benchmark image, pre-create the five run-specific topics from the host and set `ARRAKIS_LATENCY_TOPICS_PRECREATED=1`; also run `kafka-init` so any previously persisted legacy outbox records have their default destinations. The run records Docker VM resources, image digest, co-resident container names, offered and acknowledged rates, unique process time namespace, frame size, partition count, concurrency, window bounds and percentile method in `environment.json`. It writes full-run, cold-start and steady-state HDR reports alongside the ingestion and aggregation JSONL traces.

For a longer run, set `ARRAKIS_LATENCY_FRAMES`, `ARRAKIS_LATENCY_RATE`, `ARRAKIS_LATENCY_PARTITIONS` or `ARRAKIS_LATENCY_DRAIN_SECONDS`. `ARRAKIS_LATENCY_FIXTURE` chooses the synthetic Finnhub-format input fixture. No Finnhub key is read and no provider connection is attempted. Provide the existing local endpoints with `KAFKA_BOOTSTRAP_SERVERS` and `DATABASE_URL`.

## Known limitations

- The dated evidence report is synthetic, uses one consumer and a single Kafka/PostgreSQL instance, and ran on a shared Docker VM. Its rates and tail values do not establish isolated-host capacity or a production latency bound.
- The fixture harness has synthetic, one-minute-spaced event times and one consumer. It does not represent provider burstiness, cross-region clock offset, production contention, or multiple consumer-group members.
- The reported emit mark is the output's protocol visibility boundary, not an observation from a separate `read_committed` client. If a downstream-client observation is needed, add a separately labeled stage.
- The 42 ms figure remains aspirational until the artifact demonstrates it under a documented benchmark environment.

## Updated measured breakdown

The earlier note describes stage timestamp semantics. The three-run steady-state p50/p99/p99.9 tables, raw-sample pooled values, watermark→emit attribution, measured saturation interpretation, and regenerated charts are in [the revised 2026-12-05 evidence report](../docs/operations/evidence/2026-12-05-latency-anatomy.md). The report explicitly separates the many-to-many receive→emit percentiles from the component spans. The 42 ms aspiration remains unmet in these artifacts.
