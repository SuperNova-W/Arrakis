# Benchmarks

Every number here is **synthetic, single-broker, and measured on a shared Docker host**. None is a
production capacity claim. How to run them is in [bench/README.md](../bench/README.md).

## Summary

| Measurement | Result | Scope |
|---|---|---|
| Kafka transport, 3 × 100K events | 340,795–441,354 events/s, median 397,950; p95 32 ms (median run), 42 ms (worst) | Serialize, produce, consume, deserialize only |
| Open-loop load generator | 99.3–99.8K events/s, p99 8.9–24.2 ms | Transport at a fixed arrival rate |
| Receive → bar visible, legacy path | p50 243 ms, p99 655 ms, p99.9 673 ms | Real ingestion and aggregation services |
| Legacy path throughput | about 535 trades/s peak; 180–360 sustained | One consumer |
| Hybrid batch-32 throughput | about 474 trades/s peak; 180–270 sustained | One consumer |
| Randomized fault trials | 998 of 1,000 passed | Hybrid mode, two bugs found and fixed |
| Bloom hint at 12 bits/ID | 0.55% false positives vs 314.6 bytes/ID for the exact set | A false positive costs a lookup, not an event |

**Targets not met:** 42 ms end-to-end latency (only transport p95 reached it) and 340K updates/s through the
whole pipeline.

## Transport benchmark (2026-07-29)

Apple M5 laptop, 10 cores, 24 GB; Kafka 3.8.0 in Docker; one broker, six partitions, replication factor one; one
producer, one consumer; about 171-byte events; `acks=all`, idempotent, Zstandard; 5,000-event warmup; no
delivery failures. With a commit per event, a 10,000-event run reached 254,482 events/s.
Raw data: `backend/benchmarks/results/kafka-local-2026-07-29.json`.

Accurate wording: "Benchmarked the C++20/Protobuf Kafka transport layer at 340K+ events/s with p95 latency no
worse than 42 ms across three 100K-event local trials." Do not call it pipeline throughput.

## Why the full path is slow

One consumer thread does synchronous PostgreSQL and Kafka round trips in series. CPU is not the limit. Batching
checkpoints helps; changing `synchronous_commit` barely matters. The next lever is parallel I/O
(`ARRAKIS_HYBRID_WORKERS`).

- [Throughput bottleneck](operations/evidence/2026-12-06-throughput-bottleneck.md)
- [Latency by stage](operations/evidence/2026-12-05-latency-anatomy.md); timestamp meanings in
  [bench/LATENCY_STAGES.md](../bench/LATENCY_STAGES.md)
- [CPU profile](operations/evidence/2026-12-05-pipeline-profile.md)
- [Checkpoint durability options](operations/evidence/2026-12-05-checkpoint-durability.md)

## Correctness evidence

- [Fault campaign](operations/evidence/2026-12-05-fault-campaign.md): process crashes, broker restarts and network
  faults with exact output audits. The two failures were real bugs, since fixed. A 2,000-trial rerun on the fixed
  build was stopped early, so it is not evidence.
- [Beam differential test](operations/evidence/2026-12-05-beam-differential-faults.md): output matches an
  independent Apache Beam pipeline.
- [TLA+ models](../formal/README.md): bounded checks of the recovery protocol.
- [Dedup memory](operations/evidence/2026-12-05-dedup-memory-fpr.md)

## Not measured

Real Finnhub traffic, 72-hour retention survival, multi-broker failover, physical multi-node scale, and latency
from trade to browser.
