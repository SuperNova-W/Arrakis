# Throughput bottleneck investigation — 2026-12-06

## Scope and checkpoint

Synthetic Finnhub-format fixture only; no provider, cloud, trading, or other spend. The shared Docker Desktop Linux VM is Linux `7.0.14-linuxkit`, aarch64, 10 CPUs, and 7.75 GiB RAM, co-resident with the three `headroom-testbed-*` containers. Those containers are unrelated and are not owned by this investigation.

This note is the recovery checkpoint for the investigation. The 2.4.0 librdkafka experiment is recorded as a negative result below. Both Dockerfiles now pin the Debian Bookworm `librdkafka-dev=2.0.2-1` and `librdkafka1=2.0.2-1` packages. The fixed benchmark image is pinned at [`fixed round 2 build`](../../../bench/results/2026-12-06-bottleneck-fixed-round2-build/): source-tree SHA-256 `4ebceadb3e0641021bf428ee18ac517f7fa6c3bc9ced513f56a7ca4b01053204`, image digest `sha256:8520352bb1885253e78241ef1243115a629e7f26879f9c14a2f24b1c4d637873`, and runtime librdkafka `2.0.2-1`. The fixed eight-rate sweep is complete at [`fixed round 2 throughput`](../../../bench/results/2026-12-06-throughput-fixed-round2/), with its comparisons, correctness checks, and chart recorded below.

## librdkafka 2.4.0 experiment — negative result

The original pinned build used Debian Bookworm librdkafka `2.0.2-1`; its manifest, source-tree hash, and binary digests are in [`before build`](../../../bench/results/2026-12-06-bottleneck-before-build/). The 2.4.0 from-source replacement in `backend/Dockerfile` and `bench/latency.Dockerfile` did not improve throughput and regressed it. The existing comparison artifacts are [`2.0.2-1 baseline summary`](../../../bench/results/2026-12-06-throughput-before-retry1/summary.tsv) and [`2.4.0 partial summary`](../../../bench/results/2026-12-06-throughput-after/summary.tsv).

The 2.0.2-1 baseline's highest consumed rates were 531.8446195616608 trades/s for legacy, 231.47378007300617 for hybrid per-record, 416.1680400211987 for hybrid batch 8, and 449.66122887066456 for hybrid batch 32. The incomplete 2.4.0 run reached 534.711025465348 for legacy and 201.184519498943 for hybrid per-record; at the two highest completed hybrid per-record offers (1,080 and 1,440 trades/s), consumed rates collapsed to 30.141124493601364 and 13.314831883744834 trades/s. The 2.4.0 sweep was stopped after the 1,440/s per-record step; batch-mode AFTER data does not exist. These are negative diagnostic results, not the final before/after comparison.

### 2.0.2-1 baseline summary

| Mode | Offer at maximum consumed rate | Maximum consumed rate (trades/s) | Highest sustainable offer in saved sweep |
|---|---:|---:|---:|
| Legacy | 540/s | 531.8446195616608 | 360/s |
| Hybrid per-record | 540/s | 231.47378007300617 | none |
| Hybrid batch 8 | 540/s | 416.1680400211987 | 270/s |
| Hybrid batch 32 | 540/s | 449.66122887066456 | 270/s |

### 2.4.0 source-build partial summary

| Mode | Offer at maximum consumed rate | Maximum consumed rate (trades/s) | Highest sustainable offer in partial sweep |
|---|---:|---:|---:|
| Legacy | 540/s | 534.711025465348 | 180/s |
| Hybrid per-record | 360/s | 201.184519498943 | none |

The full rate-by-rate data for these two summaries is in the [2.0.2-1 baseline TSV](../../../bench/results/2026-12-06-throughput-before-retry1/summary.tsv) and [2.4.0 partial TSV](../../../bench/results/2026-12-06-throughput-after/summary.tsv), respectively.

The detailed columns, including offered/acknowledged/consumed counts, backlog rule, latency buckets, and transaction spans, remain in the linked TSVs. The old baseline included a 2,880/s step; this task's declared final comparison will use only 180, 270, 360, 540, 720, 1,080, 1,440, and 2,160 trades/s.

## Initial offline bottleneck evidence

The 2026-12-06 hybrid 1,800/s profile's thread sampler reports absolute CPU as `sum(delta_cpu_ms) / elapsed_wall_ms`, with one fully occupied core equal to 100%. On the 2.0.2-1 build, the `bar-aggregator` main thread (TID 12031) averaged 10.31% of one core over 84.023 seconds; the ingestion main thread averaged 6.54% of one core. The librdkafka `rdk:main` threads together used about 35.7% of one core. On the 2.4.0 profile, the aggregator main thread averaged 9.90% of one core, while ingestion main averaged 6.39%. The captured profile thread tables are in [`2.0.2-1 profile`](../../../bench/results/2026-12-06-bottleneck-profile-before/hybrid-1800/) and [`2.4.0 profile`](../../../bench/results/2026-12-06-bottleneck-profile-after/hybrid-1800/).

The app thread was therefore not saturated on CPU at these instrumented high-offer points; the evidence points to synchronous waits/round trips and does not support blaming CPU-heavy feature calculation. Before the fix, hybrid called its exact admission lookup for every unique valid record in both checkpoint modes. The helper executed `BEGIN`, a checkpoint ownership `SELECT ... FOR SHARE`, an exact identity-ledger `SELECT`, and `COMMIT` (`backend/libs/database/src/postgres.cpp`, `PostgresPool::aggregation_occurrence_exists`). In-batch duplicates were first caught by `HybridBatchOccurrenceIndex`; unique candidates still got a durable ledger check before admission. Legacy has no equivalent per-trade PostgreSQL lookup; its synchronous durable operations are bar persistence/outbox publication and the synchronous `rd_kafka_commit` invoked by `KafkaConsumer::commit_position` when the offset frontier releases positions.

The profile's per-thread CPU percentage is normalized to one core; the sampler calculates `100 × thread CPU time / elapsed wall time`. At 1,800/s the 2.0.2-1 hybrid sample recorded 8,660 ms on the aggregator main thread over an 84,023 ms capture (10.31%), and 3,880 ms on ingestion main over 59,327 ms (6.54%). The top librdkafka main thread used 8,170 ms/83,023 ms (9.84%); all five visible `rdk:main` threads together totaled 29,990 ms over the 84,023 ms capture (35.69% of one core). In the 2.4.0 sample the aggregator main thread used 8,200 ms/82,820 ms (9.90%) and ingestion main 3,790 ms/59,313 ms (6.39%).

These 1,800/s traces are deliberately saturated and instrumented. The producer itself took 86.982 seconds to acknowledge the hybrid 108,000-event offer in the prior profile, so that particular profile cannot independently rule out ingestion at the requested 1,800/s rate. The completed eight-rate sweeps show all 32 rows acknowledged exactly the offered count, including at 2,160/s. The higher-offer rows then show the consumer-side consumed rate and queue latency deteriorating.

The new pre-fix 180/s diagnostic completed all 10,800 offers, acknowledgements, and consumes in 59.930257 seconds. Its exact-ledger check took 0.372167 ms p50 and 1.040125 ms p99 across 10,800 records; the same run's PostgreSQL checkpoint took 1.812917/5.957 ms and its Kafka transaction with offset commit took 1.867167/4.110125 ms. In the pinned 2.0.2-1 legacy 360/s run, the PostgreSQL bar transaction was 0.654709/1.4935 ms p50/p99, legacy outbox publish plus flush was 0.1995/0.6495 ms, and synchronous offset commit was 0.216334/0.610333 ms. These serial durable waits are measured independently and their percentiles must not be summed.

## Planned fix and verification

The selected minimal change removes the standalone precheck in `per_record` mode and lets the existing exact identity insert inside `persist_aggregation_transition` decide admission in the same PostgreSQL checkpoint transaction. If the durable ledger already contains the occurrence, the transaction rolls back, the existing recovery path restores the projection from the last committed checkpoint, records the duplicate disposition, and only then commits the source offset. Batch-checkpoint modes retain a pre-admission exact check on each valid unique record, but each check now combines checkpoint fencing and ledger lookup in one statement (rather than `BEGIN`, two reads, `COMMIT`). Thus per-record mode removes an extra database round trip and batch mode removes two statement round trips from each check; this is a bounded optimization of the synchronous path, not a change to one lookup per entire poll batch. It preserves D009, exact identity conflict detection, intra-batch duplicate handling, and the rule that no duplicate can reach a durable bar/output. It does not change delivery settings or the Kafka/PostgreSQL commit protocol, so it does not change the TLA+ transition model.

The timing spans are now added around the exact-ledger precheck (`exact_ledger_precheck_begin`/`complete`), and the existing legacy `offset_commit_begin`/`complete` spans are included in the same operation-span reporter. The throughput summary records the exact-ledger p50/p99 separately from the PostgreSQL checkpoint and Kafka transaction. Summary-only sweep steps now discard their large trace and bucket files immediately after each row has been reduced; the retained TSV, environment, decision, and operation-span summary are sufficient for table generation. This keeps the new sweep's peak artifact footprint near one run at a time.

## Checkpoint 2 — package restoration and instrumentation

`backend/Dockerfile` and `bench/latency.Dockerfile` no longer build librdkafka from source. Their builder stages install explicit Debian Bookworm pins `librdkafka-dev=2.0.2-1` and `librdkafka1=2.0.2-1`; runtime stages install `librdkafka1=2.0.2-1`. Both images write `librdkafka-build.txt` with the resolved package version and Debian package source. The pre-fix timing run completed 10,800/10,800 events and measured exact-ledger precheck p50/p99 of 0.372167/1.040125 ms. The per-record mode now makes the exact identity insert in the existing checkpoint transaction authoritative; batch mode keeps its pre-admission check, now expressed as one fenced SQL statement. The fixed image, complete sweep, tests, and chart are recorded below.

## Checkpoint 3 — pinned build and sweep complete

The fixed image and Linux/arm64 binary hashes are recorded in [`fixed round 2 build`](../../../bench/results/2026-12-06-bottleneck-fixed-round2-build/). The baseline 2.0.2-1 sweep contains the same requested eight offers under the same declared sustainability rule, plus a 2,880/s step; its image and source hash are pinned in the [`baseline build`](../../../bench/results/2026-12-06-bottleneck-before-build/). The new 2.0.2-1 fixed-build sweep completed all 32 rows with acknowledged counts equal to offered counts. Under the declared rule, the before/after highest sustainable offers were legacy 360/180/s, hybrid per-record none/none, batch 8 270/180/s, and batch 32 270/270/s. The full per-rate summaries retain counts, consumed rates, p99 endpoints, backlog decisions, and transaction timings; raw traces and bucket files were deleted row by row.

## Final 2.0.2-1 before/after tables

Each cell gives measured consumed trades/s and whether that offer passed all three predeclared conditions: consumed/acknowledged >= 0.99, last steady 10-second p99 <= 1.10 times the first steady p99, and no two adjacent steady buckets with p50 >= 1,000 ms. The source TSVs contain exact offered, acknowledged, and consumed counts plus p99 endpoints and per-run spans: [before](../../../bench/results/2026-12-06-throughput-before-retry1/summary.tsv) and [after](../../../bench/results/2026-12-06-throughput-fixed-round2/summary.tsv). Both builds use the same pinned Debian Bookworm librdkafka `2.0.2-1` package and fixed synthetic fixture. All 32 after rows acknowledged exactly the offered count.

### Before fix — Debian librdkafka 2.0.2-1

| Offered trades/s | Legacy consumed/s (sustainable) | Hybrid per-record | Hybrid batch 8 | Hybrid batch 32 |
|---:|---:|---:|---:|---:|
| 180 | 180.1757193732474 (true) | 180.2018531057564 (false) | 180.220689245015 (true) | 180.22777787326885 (true) |
| 270 | 270.1431623688974 (true) | 231.05461390016953 (false) | 270.1494241489872 (true) | 270.1644581111342 (true) |
| 360 | 360.1219132717062 (true) | 229.53002843101504 (false) | 360.0893441677771 (false) | 360.1338617564149 (false) |
| 540 | 531.8446195616608 (false) | 231.47378007300617 (false) | 416.1680400211987 (false) | 449.66122887066456 (false) |
| 720 | 527.6881911524686 (false) | 224.26229403296324 (false) | 402.33582762547917 (false) | 441.5455999023624 (false) |
| 1080 | 516.137779025843 (false) | 222.03174924229418 (false) | 403.4828066632637 (false) | 417.4020101173129 (false) |
| 1440 | 506.06423111654004 (false) | 212.41563559006482 (false) | 390.68415709934754 (false) | 413.57711983600745 (false) |
| 2160 | 482.4946665210154 (false) | 196.2453616743927 (false) | 367.3883832880516 (false) | 359.6779898971866 (false) |

### After fix — Debian librdkafka 2.0.2-1

| Offered trades/s | Legacy consumed/s (sustainable) | Hybrid per-record | Hybrid batch 8 | Hybrid batch 32 |
|---:|---:|---:|---:|---:|
| 180 | 180.21890890499841 (true) | 180.22751922026367 (false) | 180.22343199982177 (true) | 180.20166969527833 (false) |
| 270 | 270.15961029776395 (false) | 244.78170887815702 (false) | 270.1483474625366 (false) | 270.1556186415248 (true) |
| 360 | 360.1162395201798 (false) | 245.23888811612125 (false) | 360.1412293831026 (false) | 360.10106836652153 (false) |
| 540 | 534.9504159866412 (false) | 241.86330879772953 (false) | 429.6753389472577 (false) | 457.12154262978805 (false) |
| 720 | 412.51464964416755 (false) | 237.7006336494976 (false) | 411.3957934671795 (false) | 474.3437758397793 (false) |
| 1080 | 365.1371215447382 (false) | 236.64835149728572 (false) | 406.09184080300116 (false) | 449.4534445425387 (false) |
| 1440 | 312.7440380159435 (false) | 218.23002701206852 (false) | 393.4015438161549 (false) | 441.7822691373573 (false) |
| 2160 | 322.79901552471546 (false) | 211.46589273262924 (false) | 370.3611551583185 (false) | 386.3150995575853 (false) |

The fixed run confirms the producer was not the limit: all offers were acknowledged, while consumption plateaued around 245/s for per-record, 430/s for batch 8, 474/s for batch 32, and 535/s for legacy at their highest consumed rows. The sustainable offer was lower than or equal to those drain-rate ceilings because the steady backlog/p99 rule is stricter than a complete final drain. These are shared-host measurements and do not establish quiet-host capacity.

## Root cause, fix, and measured call costs

The shared constraint is synchronous consumer work on one `bar-aggregator` app thread assigned all six Kafka partitions. Thread samples show that thread used 10.31% of one core (8,660 ms CPU / 84,023 ms capture) at the saturated hybrid 1,800/s profile, so this is serial durable I/O and waiting, not a CPU-saturated calculation loop. Ingestion's main thread used 6.54% of one core. The throughput ladder separately confirms ingestion completion because every 60-second offer, through 2,160 trades/s, was acknowledged in full.

The minimal semantics-preserving fix in [`main.cpp`](../../../backend/services/bar_aggregator/src/main.cpp#L1005) makes the exact identity ledger insert in the existing per-record PostgreSQL checkpoint transaction the admission authority. A duplicate insert rolls that transaction back; the existing recovery path restores the committed projection, records the duplicate disposition, then advances the source offset. Batch modes still pre-check each unique occurrence before projection mutation, but [`aggregation_occurrence_exists`](../../../backend/libs/database/src/postgres.cpp#L814) now checks checkpoint fencing and the identity ledger in one SQL statement rather than a transaction with separate reads. Intra-batch duplicates are still caught by `HybridBatchOccurrenceIndex`; PostgreSQL's exact ledger remains authoritative (D009). The change does not alter Kafka delivery settings or the durable commit order, so the TLA+ protocol was unchanged and did not require a model update.

The pre-fix 180/s hybrid diagnostic measured the exact-ledger check at 0.372167 ms p50 and 1.040125 ms p99 across 10,800 records. The retained post-fix batch-8 diagnostic at [after fixed batch 8](../../../bench/results/2026-12-06-throughput-profile-after-fixed-batch8/) processed and acknowledged 10,800/10,800 in 59.928894 seconds; its single-statement precheck measured 0.255833/0.635208 ms p50/p99 across 10,800 records. The same trace measured 3,519 PostgreSQL batch checkpoint transactions at 3.64325/14.772834 ms and 3,519 Kafka transactions with offset commits at 1.787208/4.562542 ms. In per-record mode, the post-fix run measured the PostgreSQL checkpoint transaction at 1.815875/6.121208 ms and the Kafka transaction plus offset at 1.785667/4.5765 ms, 10,800 calls each. The drained per-record maximum moved from 231.47378007300617/s before to 245.23888811612125/s after, but neither run passed the sustainable-offer rule.

For legacy mode, the post-fix 180/s row recorded 12,906 PostgreSQL bar transactions at 0.672209/1.635208 ms p50/p99, 12,906 outbox publish-plus-flush calls at 0.212959/0.719875 ms, and 10,764 synchronous offset commits at 0.227083/0.657792 ms. These are separate spans and their percentiles are not additive. The previous pinned legacy 360/s run measured the same three calls at 0.654709/1.4935, 0.1995/0.6495, and 0.216334/0.610333 ms, respectively.

| Rank | Cost on the shared host | Evidence |
|---|---|---|
| 1 | Hybrid per-record durable boundary: PostgreSQL checkpoint followed by Kafka transaction/offset commit for each source trade | Post-fix p50/p99: PostgreSQL 1.815875/6.121208 ms; Kafka 1.785667/4.5765 ms, 10,800 calls each. The exact precheck was an additional 0.372167/1.040125 ms before the fix. |
| 2 | Legacy synchronous persistence, outbox publication/flush, and offset commit in the single event loop | Post-fix p50/p99: PostgreSQL 0.672209/1.635208 ms; outbox 0.212959/0.719875 ms; offset commit 0.227083/0.657792 ms. |
| 3 | Per-record exact-ledger read retained in checkpoint-batch modes | The one-statement post-fix precheck measured 0.255833/0.635208 ms p50/p99. Batch-32 reached the highest consumed rate (474.3437758397793/s), while its only sustainable tested offer was 270/s. |

The existing trace-on/off experiment found a large saturated-run throughput difference but could not isolate aggregator trace cost from ingestion tracing and run-duration changes. At 1,800/s, measured consumed rates were 15,194/60.019871/s for trace-off and 13,576/74.294403/s for trace-on; the 180/s baselines drained completely in all combinations, but hybrid lag telemetry was unavailable with trace-off. The trace evidence therefore does not support assigning the shared ceiling to trace/logging. Metrics are always enabled in this benchmark, so a separate metrics-only cost was not measured. The A/B caveats are documented in the [pipeline profile evidence](../2026-12-05-pipeline-profile.md).

The plot below shows consumed throughput by offered rate; filled points passed the complete sustainability rule and hollow points failed at least one condition. It is generated by the Bash/AWK [`throughput_bottleneck_chart.sh`](../../../bench/throughput_bottleneck_chart.sh), not Python.

![Before and after throughput on librdkafka 2.0.2-1](../../figures/2026-12-06-throughput-bottleneck.svg)

## Correctness status

- Native `ctest -E integration`: 29/29 passed.
- PostgreSQL aggregation checkpoint API integration: 1/1 passed.
- Randomized fixed-bundle fault campaign: 20/20 trials passed, seed base `2026120601`, all 20 forced process kills exited 137, and 10 trials restarted Kafka. Trial-by-trial fault parameters and assertions are in [`trial summary`](../../../bench/results/2026-12-06-fault-fixed-round2-random20/trial-summary.tsv), [`run manifest`](../../../bench/results/2026-12-06-fault-fixed-round2-random20/run-manifest.txt), and [`result`](../../../bench/results/2026-12-06-fault-fixed-round2-random20/result.txt). The randomized campaign exercised repeated deliveries, network disconnects, packet-loss partitions, source-clock skew/rebase, out-of-order timestamps, broker restarts, and SIGKILL at the three recorded transaction boundaries. Its final `read_committed` audit found exactly 20 finalized bars with zero duplicate IDs and exactly 20 late-trade events retaining the original source protobufs. The run recorded 10,296 exact duplicate events before restart, 3,976 after restart, and 10 Bloom-negative exact-ledger duplicate misses after restart; Bloom remained a hint and every delivery was checked against the exact ledger.
- The owned fault-matrix Compose project was removed by the harness. A final Docker inventory contained only the three pre-existing `headroom-testbed-*` containers; none were stopped or modified.

The pinned throughput image is `sha256:8520352bb1885253e78241ef1243115a629e7f26879f9c14a2f24b1c4d637873` (330,895,264 bytes; Linux/arm64), built with Debian Bookworm librdkafka `2.0.2-1`. Its build-time source-tree SHA-256 is `4ebceadb3e0641021bf428ee18ac517f7fa6c3bc9ced513f56a7ca4b01053204`; executable and shared-library digests are in [`binary-digests.sha256`](../../../bench/results/2026-12-06-bottleneck-fixed-round2-build/binary-digests.sha256). The retained fixed sweep, fault campaign, fixed image bundle, and post-fix span profile occupy 614 MB on disk (303 MB, 26 MB, 19 MB, and 266 MB respectively; filesystem `du` display units). Including the Docker image, this evidence is about 929 MiB. The shared host reported 42 GiB free at closeout. No performance target beyond these observed measurements is claimed.
