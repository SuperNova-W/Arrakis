# Arrakis interview pack

**Updated:** 2026-12-25. Benchmark loads below are synthetic Kafka transport runs on a
local single-node stack. The platform is for research only and does not place trades. None of the
full-path speed, real-capture, exactly-once, or 1.30 net Sharpe targets are met or claimed.

## 60-second pitch

Arrakis is a C++20 event-time market research platform. A market-ingestion service parses and
validates feed frames, writes them to a bounded local spool, and publishes symbol-keyed events to
Kafka. Separate consumer groups aggregate event-time bars and derive incremental market features;
PostgreSQL stores bars, processed IDs, checkpoints and an outbox. A separate daily research path
combines point-in-time news and market features using frozen FinBERT ONNX outputs and XGBoost, then
serves research signals through an API and UI. The key design question is correctness under disorder
and restart, not just peak throughput. I found and fixed a new-group Kafka offset initialization bug
while reproducing a synthetic benchmark. A randomized campaign then ran 1,000 synthetic fault trials against the hybrid path; 998 passed every audit and the two failures were real bugs that I fixed. Legacy boundaries remain at-least-once; the hybrid evidence does not establish global exactly-once. Three open-loop synthetic trials completed around 99.3–99.8 thousand
events per second; p99 varied from 8.9 to 24.2 ms. They measure local Kafka transport, not the full
market-to-signal path. The original product fixture ran application binaries on the host; a second
smoke built and exercised ARM64 application images with synthetic market/news inputs, hybrid bar
aggregation, feature persistence, FinBERT, XGBoost, API, and frontend proxy. The containers returned
an experimental, uncalibrated signal and their separate time namespaces meant cross-service latency
was excluded. The capture CLI also passed a local trusted TLS WebSocket test with malformed and
valid frames. No streaming test used live Finnhub data. Receive-to-bar latency is p50 243 ms and p99 655 ms on the legacy path. Remaining work includes permitted
real capture, complete contribution denominators, and broader crash comparisons.

## Five-minute walkthrough

1. **Start with the product boundary.** This is a research signal application, never an execution
   system. A recommendation is not investment advice or proof of predictive edge.
2. **Walk the streaming path.** Explain event time versus processing time, symbol-keyed Kafka
   ordering, per-symbol windows, PostgreSQL bar/outbox transaction, feature checkpoint, and separate
   daily FinBERT/XGBoost research stream. Point out that bars and news features are many-to-one, so
   the current trace is not a complete raw-event-to-signal lineage.
3. **Show actual measurement.** Open `bench/results/2026-12-03-summary.md`. The scheduled-arrival
   harness avoids coordinated omission. The three 100,000-event synthetic trials offered roughly
   100K/s and completed at 99.3–99.8K/s. p99 ranges 8.879–24.159 ms and p99.9 ranges
   13.455–31.519 ms. Explain that these are a single-node transport benchmark and cannot validate a
   340K/s full-path target or the historical 42ms number.
4. **Show the product fixture.** Compare the original host-process integration in
   `docs/operations/evidence/2026-12-03-product-fixture.md` with the ARM64 container smoke in
   `docs/operations/evidence/2026-12-04-container-image-smoke.md`. The latter verifies container
   startup, 18 bars, 18 feature checkpoints, FinBERT/XGBoost signal persistence, and the API/UI
   proxy. Its outputs and checksums are under `bench/results/2026-12-04-container-image-smoke/`.
   It is synthetic and is not an end-to-end latency measurement.
5. **Describe the surprising bug.** A fresh consumer group with `auto.offset.reset=error` entered a
   failed partition state; seeking afterward returned `Local: Erroneous state`. Initialize the
   missing offset during eager assignment instead, and fail closed for expired committed offsets.
   Link the incident note and the broker suite log.
6. **Be exact about delivery.** Ingestion spool acknowledgement follows Kafka delivery. Aggregator
   persists bars and outbox together in PostgreSQL, publishes the outbox, then commits source
   offsets. A crash can still repeat an output. Kafka transactions do not include the PostgreSQL
   commit. Legacy boundaries remain at-least-once; the opt-in hybrid has bounded fault-matrix evidence,
   not a global exactly-once guarantee.
7. **Close with the experiment plan.** Measure real disorder and completeness only after provider
   rights and account constraints are checked. Keep exact IDs behind any probabilistic filter. Test
   restart equivalence and the Java Beam oracle before making a correctness claim. Then profile on
   Linux before changing queue, threading or batching policy.

## Decisions and evidence

Full list and reasons: [DECISIONS.md](DECISIONS.md). Numbers: [docs/benchmarks.md](docs/benchmarks.md).

| Choice | Why it matters | Evidence and limits |
|---|---|---|
| Heuristic watermark | Finalizes bars based on observed stream behavior | Synthetic sweep only; no real captures yet |
| Late side output | Keeps trades classified as late for inspection and replay | Exact late payloads audited in the fault campaign |
| Bloom hint before exact IDs | Can cut memory for retained IDs | 0.55% false positives at 12 bits/ID; the exact PostgreSQL ledger still decides |
| Kafka transactions plus checkpointed IDs | Atomic inside Kafka, reconciled outside it | 998 of 1,000 randomized fault trials passed; both failures were bugs, since fixed. PostgreSQL is not part of the Kafka transaction |
| Batch-32 checkpoints with `synchronous_commit=on` | Fewer database round trips with the same recovery | About 474 trades/s peak against 230–245 per record; serial I/O is the limit |

Transport results come from `bench/summarize.sh` and stage results from `bench/stages.sh`. All input was
synthetic. The p99 spread between runs shows why one short run is not a latency guarantee.

### XLK model result

The native C++ next-close evaluation has 36 monthly chronological test periods and 752 held-out
rows. Raw XGBoost accuracy was 0.5053, ROC AUC 0.4840, and log loss 0.7021. The bounded fold
calibration worsened accuracy to 0.4880 and log loss to 0.7613. The distinct next-open-to-same-close
strategy returned -22.28% total with Sharpe -0.5040 after the recorded fee, spread and slippage
assumptions. This is a negative research result, not a platform promotion; the saved booster and
calibrator reload check matched all held-out probabilities at tolerance 1e-7. The model run reused
cached FinBERT features, and publication timestamps remain unverified.

## Likely host questions

### Streaming semantics

1. **What is the difference between event time and processing time?**  
   Event time is the timestamp assigned by the market source; processing time is when this service
   receives or handles the event. The gap can grow during network or queue delay, and exchange clock
   quality must be understood before interpreting it.

2. **What does a watermark mean here?**  
   It is the service's estimate that windows before a time can be finalized. It is not proof that all
   earlier events have arrived. Idle symbols, bursts and source stalls can make it inaccurate.

3. **Why a heuristic watermark?**  
   That is the selected policy direction. The exact heuristic and operating parameters remain open
   until the same replayed disorder can compare completeness, latency and state cost.

4. **What happens to a late event today?**  
   A trade classified after the finalized watermark goes to the dedicated late side output with
    source metadata; malformed and unsupported records use the dead-letter path. The fault campaign checked exact late payloads. The service does
    not revise an emitted bar, and the test does not establish provider completeness or broad
    production reliability.

5. **How would you implement retractions?**  
   Give each result a stable key and monotonically increasing revision, persist the correction
   evidence, and make consumers replace earlier versions idempotently. First quantify how often late
   arrivals change an output; correction complexity needs evidence.

6. **How would you measure completeness?**  
   Establish an expected-contribution denominator for each window or replay, then report which
   inputs contributed to primary output, which went to late output, which were rejected and which
   were duplicate occurrences. A late-event count alone has no denominator.

7. **How do you handle duplicates?**  
   Current production code uses bounded exact IDs with persistence/recovery. The chosen memory
   direction is a Bloom/cuckoo family, but probabilistic hits cannot make the final decision under
   the current correctness invariant because a false positive suppresses a valid event.

8. **How do you distinguish a true duplicate from a filter false positive?**  
   Track true-ID equality separately from a probabilistic prefilter hit that is not found in the
   durable exact ID set. Their denominators differ; neither should be labeled simply “dedup hit.”

### Delivery and recovery

9. **Is the system exactly once?**  
   No global exactly-once claim is supported. Legacy service boundaries are at-least-once; the opt-in
   hybrid uses Kafka transactions plus PostgreSQL checkpoint reconciliation, and the two systems are
   not one atomic transaction. The 1,000 randomized fault trials are bounded evidence, not a
   proof for every crash or partition mode.

10. **What does Kafka producer idempotence buy you?**  
    It deduplicates producer retries within a producer session. A process restart after a successful
    broker write with a lost acknowledgement may still republish unless an application identity or
    transaction/reconciliation handles it.

11. **Where do Kafka transactions help?**  
    They can atomically commit Kafka output records with consumed Kafka offsets when the transaction
    and consumer isolation are correctly configured. They cannot include a PostgreSQL commit.

12. **How is PostgreSQL recovery handled?**  
    Bars, constituent IDs and outbox payloads are written in one transaction. On restart the service
    retries pending outbox rows before consuming new source work. Idempotent keys and source-offset
    replay make duplicates manageable, but do not erase the at-least-once contract.

13. **What happens if a committed Kafka offset expires?**  
    The consumer fails closed when the committed offset is outside the retained range. The operator
    must inspect low/high watermarks and restore the missing input or explicitly accept an incomplete
    replay before changing the recovery point.

14. **What did the new consumer-group bug teach you?**  
    Seeking after `auto.offset.reset=error` had already failed the partition was invalid in the
    tested client state. Initialize missing offsets in the eager assignment callback. Validate both
    overall and per-partition results, and make worker failure visible rather than waiting on warmup.

15. **What is the source of truth for replay?**  
    Kafka retained records are the source for downstream consumers. Ingestion also has a bounded
    local spool of frames already received. The WebSocket source has no durable offset here, so a
    provider-side gap may require historical backfill.

16. **What is the identity invariant?**  
    The current identity represents a captured receive occurrence: a receive-session namespace plus
    monotonic record, frame and trade sequence, preserved through capture replay. It is not an
    economic-trade identifier or proof of provider completeness. Distinct same-content frames remain
    distinct occurrences, while replay of a captured occurrence keeps the same identity.

### Performance and operations

17. **How did you avoid coordinated omission?**  
    The scheduled-arrival open-loop generator measures latency from intended arrival deadlines; a
    slow receiver does not pause the sender and hide missed arrivals. I still report offered and
    completed rates, duration and source.

18. **Where do the 42 ms go?**  
    42 ms was the worst p95 of a transport-only benchmark, not the platform. The full receive-to-bar path
    measured p50 243 ms and p99 655 ms. Waiting for the event-time watermark dominates the median;
    publishing after the watermark dominates the tail.

19. **Why p99 and p99.9?**  
    Averages hide stalls that affect a subset of events. Tail percentiles show latency variability,
    but require enough samples, a clear method and environment. These trials are short and local, so
    I do not treat them as deployment SLO evidence.

20. **How do you handle consumer lag if the metric is partial?**  
    The current estimate uses committed offsets and librdkafka cached high watermarks. Compare
    sampled partitions with assigned partitions and check availability. Missing partitions mean
    unknown lag, not zero lag.

21. **What backpressure policy exists?**  
    Producer queues and the ingestion spool are bounded; queue-full retries wait a finite time and
    errors stop or leave source offsets uncommitted so work can replay. The production capacity and
    blocking operating point have not been selected from a scale test.

22. **How would you tackle a hot symbol?**  
    First measure key skew on permitted replay data and locate the actual bottleneck. Salting can
    distribute work but needs a merge/order stage, so I would benchmark it against dedicated
    partitions before changing key semantics.

23. **What do the freshness histograms measure?**  
    One histogram spans receive time through durable feature checkpoint; another spans daily-feature
    publication through persisted/published signal. They do not cover the entire source-to-UI path,
    and missing/future/old timestamps are excluded and counted.

24. **Do Prometheus alerts page anyone?**  
    No. The local Prometheus rules are visible in the UI, but no Alertmanager receiver is configured.
    There is also no accepted numeric freshness or correctness SLO yet.

### Product and broader systems

25. **How does this map to Pub/Sub and Dataflow?**  
    Symbol-keyed Kafka partitions resemble ordered keys; event-time windows and late data map to
    Beam/Dataflow semantics. I built an opt-in C++ Pub/Sub adapter and verified its binary framing
    and ordering behavior against the local emulator. It takes already serialized messages and is
    not wired to canonical ingestion. My Beam code is a local DirectRunner oracle, not a Dataflow
    source, and I made no managed-service API call or deployment.

26. **What does Photon have to do with ads?**  
    Photon joins continuous click and query streams where late and duplicate data affect downstream
    business effects. The transferable lesson is explicit identity, durable join state, late-data
    policy and fault-tolerant recovery—not that Arrakis implements Photon or billing-grade guarantees.

27. **What is the model actually predicting?**  
    The approved research path uses publication-cutoff-filtered FinBERT features with market/context
    features and XGBoost to classify a declared next-close direction. It is research output, not
    investment advice. Model and strategy metrics must be separate and transaction costs applied.

28. **What are the main data limitations?**  
    Validated SEC N-PORT holdings coverage begins in 2019; FNSPID publication-time provenance needs
    verification; issuer mapping is incomplete; Finnhub permissions and live capture entitlement
    need account-specific review. Real captures remain private.

29. **Can you claim the 1.30 Sharpe?**  
    No. It is an aspirational target and is not supported by the checked artifacts. I would cite only
    a reproducible held-out report with target, dates, data checksum, feature schema, threshold,
    costs and predictions. The current 36-period XLK next-close classification run is negative, and
    its separate next-open-to-close strategy Sharpe is -0.504 after recorded costs.

30. **What would you do with three more months?**  
    Get permissioned captures and measure real disorder and completeness. Make consumer I/O parallel, since
    serial round trips cap throughput. For the model, get a news archive with verified timestamps and test
    one registered candidate on an untouched period. I would prioritize evidence over service breadth.

## Resume bullets and host-match form text

These are conservative formulations supported by the checked repository artifacts. Update them only
when new runs produce evidence.

- Built a C++20/Kafka research-streaming prototype with symbol-keyed ingestion, event-time bars,
  PostgreSQL outbox persistence and replay-oriented consumer offsets; legacy boundaries are at-least-once, while the opt-in hybrid has bounded verified failure evidence and no global exactly-once claim.
- Reproduced and fixed a Kafka new-consumer-group offset initialization failure, then recorded local
  broker recovery tests for fresh groups, retained-offset bounds and commit fencing.
- Implemented scheduled-arrival synthetic Kafka transport benchmarks with HDR tail distributions;
  three 100K-event runs completed at 99.3–99.8K events/s, with p99 from 8.9 to 24.2 ms on the local
  test environment.
- Added same-process stage tracing, Prometheus/Grafana telemetry and runbooks while documenting that
  the measured synthetic transport is not full source-to-signal latency or a production SLO.
- Built and exercised the ARM64 backend/frontend images with a bounded synthetic market/news subset
  through Kafka, PostgreSQL, frozen FinBERT, XLK XGBoost, API and frontend proxy; this is a local
  container smoke, not a full-stack production deployment or end-to-end latency claim.
- Reproduced an XLK next-close XGBoost evaluation over 36 monthly periods and 752 held-out rows;
  recorded negative classification calibration and costed strategy results rather than a positive
  Sharpe claim.

**Host-match paragraph:** I built Arrakis to study the trade-offs behind reliable streaming rather
than report an unsupported headline. The interesting surprise was a new-group Kafka offset bug:
`auto.offset.reset=error` made a post-failure seek invalid, so I moved missing-offset initialization
to assignment and added retained-range checks. Three scheduled-arrival synthetic runs completed
about 99.3–99.8K events/s, but p99 ranged 8.9–24.2 ms, which reinforced the need to report variance
and source. Legacy boundaries remain at-least-once. The opt-in hybrid path has bounded fault-matrix evidence, but PostgreSQL and Kafka do not share an atomic commit and no global exactly-once claim is supported.
I’m interested in infrastructure/SRE work where identity, backpressure, replay and correctness
denominators matter as much as throughput.

## Reproduction commands

```sh
bench/summarize.sh bench/results/2026-12-03-legacy-trial-{1,2,3}/result.json \
  bench/results/2026-12-03-open-loop-trial-{1,2,3}/result.json
bash backend/tests/kafka_commit_rebalance_integration.sh \
  "$PWD/backend/build/release/market-stream-fixture" \
  "$PWD/backend/build/release/market-ingestion"
```

For a detailed walkthrough, use the [incident notes](docs/incidents/), [architecture](docs/architecture.md) and
the [technical report](docs/report/arrakis-streaming-technical-report.md).
