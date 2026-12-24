# Arrakis: Event-Time Market Stream Processing, Recovery Boundaries, and Evidence

**Status:** engineering report on the repository state as of 2026-12-04. This is a progress report,
not a claim that all phases or acceptance criteria are complete. **Load source for every benchmark
reported here is synthetic.** The system is a research platform and does not execute trades.

## Abstract

Arrakis is a C++20 market-data and research application that connects a Finnhub-compatible market
ingestion path to Kafka, event-time bar aggregation, PostgreSQL persistence, incremental market
features, a separate daily FinBERT/XGBoost news-research path, an API, and a frontend. This report
examines the parts that currently have implementation and recorded local evidence: Kafka transport
benchmarking, stage tracing, new-consumer-group offset initialization, explicit offset handling,
PostgreSQL outbox/checkpoint boundaries, and local monitoring. It uses the vocabulary of the Dataflow
Model - event time, processing time, watermarks and late data - to explain the custom windowing path.

The current data plane is **at least once across service boundaries**. Kafka idempotent publishing,
manual source-offset commits, exact retained-ID checks, PostgreSQL transactions and an outbox reduce
duplicate effects and make replay practical, but they do not create one atomic transaction spanning
Kafka and PostgreSQL. A bounded C++/Apache Beam DirectRunner differential and ten SIGKILL/restart
trials across named Kafka/PostgreSQL boundaries passed on synthetic input. They are useful local
evidence, not broad randomized failure-free equivalence or an exactly-once proof. The DirectRunner
is not a managed Dataflow pipeline.

Saved benchmark trials use synthetic messages and a local single-node Kafka container. Three
scheduled-arrival open-loop trials offered approximately 100,000 events/s; completed rates were
99,801.38, 99,324.76 and 99,715.83 events/s. Their p50 latencies were 3.583, 3.745 and 4.691 ms, p99 values
8.879, 24.159 and 11.615 ms, and p99.9 values 13.455, 31.519 and 14.231 ms. The spread between
trials is a reason to retain raw runs and avoid a single-number headline. These data do not reproduce
the historical 340K events/s and 42 ms figures as a full pipeline result, and they do not measure
source-to-signal latency.

The clearest operational surprise is a concrete Kafka client state-machine bug: on a new consumer
group, attempting a seek after the partition had failed with `auto.offset.reset=error` returned
`Local: Erroneous state`. The correction initializes a missing offset in the eager assignment
callback and continues to fail closed if an existing offset is outside retained bounds. A local
recovery suite now exercises this path. A separate whole-CLI test uses a local trusted TLS
WebSocket peer to preserve malformed and valid frames and verify record-cap stop behavior without
Kafka availability. On 2026-12-04 the application images were also built and exercised on local
ARM64 Docker: synthetic trades passed through containerized ingestion, hybrid aggregation and
features; a synthetic article passed through containerized news ingestion, FinBERT, XGBoost,
PostgreSQL, the API and the frontend proxy. These checks do not contact Finnhub. Remaining gaps
include live provider capture/replay, an operational completeness denominator for expected source
contributions, Linux host profiling, complete raw-trade-to-daily-signal lineage, broad randomized
crash trials, a managed Beam/Dataflow source, and selected production freshness/correctness SLOs.

The whole-CLI capture test also found an interaction not exposed by the isolated socket tests:
Beast's internal idle timer remained in the `io_context` after a successful read, and `context.run()`
drained it before the next read. The CLI captured one frame and stopped even though the peer sent two.
Disabling Beast's internal idle timer and keeping the explicit per-operation deadline made the
two-frame TLS test pass. This is bounded local test evidence, not a real feed run.

## 1. Goals and scope

The engineering goal is to make event-time and recovery behavior inspectable, reproducible and
measurable before making claims about performance or predictive value. The system is for educational
market-signal research. It must never execute a brokerage order, and model output must not be
described as profitable without reproducible held-out evidence.

This report describes the working tree and artifacts present on the report date. It does not imply
that a connected Finnhub account has been exercised or that any real market capture may be
redistributed. The C++ ingestion CLI supports explicitly bounded live raw-frame capture and has
been exercised against a trusted loopback TLS peer. This validates the CLI/network path, not a
Finnhub connection, account entitlement, provider completeness, or permission to share provider
data. Raw and derived provider data stay private pending account-specific terms and permission
review.

The approved final news model architecture is frozen FinBERT ONNX article features followed by
per-ETF XGBoost. XGBoost consumes a named numeric schema; its artifacts should preserve dataset
checksum, chronology, target, threshold, feature order, FinBERT/tokenizer/aggregation versions and
held-out predictions. The daily news path aggregates articles and market context independently of
the incremental `market.features` stream. Those paths currently have incomplete many-to-one
lineage. No Logistic Regression work belongs in the final news-prediction path. Existing exploratory
artifacts must be distinguished from the final approved model path; they do not establish the target
1.30 net Sharpe.

## 2. Architecture and boundaries

The primary market path is:

```text
Finnhub WebSocket / deterministic fixture
  → C++ parsing, validation, local durable frame spool
  → Kafka market.raw.trades (keyed by symbol)
  → bar-aggregator (event-time windows and per-symbol state)
  → PostgreSQL bars + outbox → Kafka market.bars.1m / market.bars.5m
  → feature-engine (aligned incremental market features)
  → Kafka market.features
```

Separately, the research path filters/deduplicates news by publication cutoff, computes frozen
FinBERT ONNX probabilities and embeddings, joins daily market/context features, and feeds
sector-specific XGBoost inference. Research signals are persisted and emitted to Kafka, then exposed
through the C++ API and frontend. A daily research feature is not a one-to-one descendant of a raw
trade: bars and features aggregate many inputs, and daily news aggregates many articles. The current
trace reporter rejects ambiguous repeated points and calculates only same-process monotonic
intervals; no report should claim it has reconstructed a complete raw-event-to-signal causal path.

Kafka topics are partitioned by the documented ordering key (symbol for raw trades); the local
Compose broker has one node and replication factor one. Aggregator and feature engine run in separate
consumer groups. Consumers use explicit offset commits. The market bar path persists bars, source
trade identifiers and serialized output records in PostgreSQL before draining its outbox. A crash
after Kafka output flush but before the outbox status update can publish that output again. The
consumer must be duplicate-safe. PostgreSQL cannot join Kafka's transaction boundary.

## 3. Event time, watermarks, and late input

Event time is the exchange timestamp carried by a trade; processing time is when the local process
receives or handles it. A watermark is the system's estimate that earlier event-time windows are
ready to finalize. Arrakis currently advances per-symbol event-time watermarks using a configured
allowed-lateness policy. This is an application-level policy, not a claim that the source is
complete. Idle symbols, clock drift, bursts, upstream delay and replay speed all affect the meaning
of a watermark.

The design is conceptually related to the Dataflow Model's separation of event time from processing
time and its explicit trade-off among correctness, latency and cost. A window can be emitted early
to reduce latency, held longer to admit more out-of-order events, or revised after late arrivals.
Arrakis routes input arriving after a finalized window to the dedicated `market.late.trades` side
output with source metadata; malformed and unsupported events use the separate dead-letter path. It
does not publish a versioned retraction that revises an earlier research signal. The original
lost-watermark recovery bug passed ten bounded SIGKILL/restart trials, including ten exact
read-committed late outputs; see the [Phase 3 postmortem](../operations/postmortem-phase3-late-reclassification-recovery.md).
Counting late messages is not a completeness denominator: completeness requires knowing how many
expected inputs should have contributed to the primary result and whether each appeared there.

The selected direction is a heuristic watermark, but its algorithm and operating parameters remain
open. There is no real captured disorder distribution to justify a setting. Until that evidence
exists, the current configuration must be treated as a testbed value, not a production operating
point. The selected late-data direction is implemented as a dedicated side output and its tested
crash/replay path passed a ten-trial matrix; broader recovery boundaries remain to be exercised.
The selected memory direction is a
Bloom/cuckoo family, but the correctness invariant forbids silently treating a filter hit as proof
of a duplicate: a false positive can suppress a valid unique event. Durable exact IDs must preserve
the final decision unless a valid-event loss budget is explicitly chosen and measured.

## 4. Delivery and recovery semantics

The implemented guarantee is at least once. Ingestion writes received frames to a bounded local
spool and synchronizes the journal before Kafka publication. It acknowledges a frame in the spool
only after Kafka reports successful delivery. A crash after broker delivery and before spool
acknowledgement can repeat a frame; consumers must deduplicate. Finnhub WebSocket has no durable
source offset in this design, so a provider disconnect can leave a gap that requires an independent
historical backfill.

The bar aggregator holds Kafka offsets while a bar is incomplete. It writes finalized bars, their
constituent trade IDs and outbox payloads in one PostgreSQL transaction. It publishes the outbox,
marks it published, and then advances source offsets. PostgreSQL uniqueness and retained IDs make
replays safe within their identity and retention contracts. The feature engine similarly persists
processed IDs and holds offsets for pending aligned work. Publication can be repeated if a crash
lands after output flush but before its database marker or source offset is durable. The news
prediction service uses deterministic source IDs for PostgreSQL idempotence, then publishes and
commits; Kafka output can repeat after a crash at the output/commit boundary. Live receive
occurrences use a session-scoped source identity and monotonic record/frame/trade sequence, preserved
through capture/replay. This identifies captured occurrences; it is not economic-trade deduplication
and does not prove source completeness.

The accepted design direction is hybrid Kafka transactions plus checkpointed IDs, with PostgreSQL
checkpoint transactions. The user selected per-record PostgreSQL checkpointing as the recovery
baseline; the local implementation and bounded fault tests are in place. No batch cadence or
throughput comparison has been performed, so no batch operating point is selected. Kafka transactions can atomically bind consumed
offsets and produced Kafka records within Kafka; they cannot make a PostgreSQL commit part of that
same transaction. The safe description remains
at-least-once until each boundary has implementation and fault-injection evidence. The current
occurrence identity is derived from the receive session and record/frame/trade sequence, not a
provider-issued unique execution ID. Exactly-once over captured receive occurrences is a different
invariant from exactly-once over economic trades.

## 5. Measurement method and recorded results

The benchmark harness uses scheduled arrivals and a vendored HDR histogram. Scheduled arrivals
avoid the classic coordinated-omission failure in which a closed-loop sender pauses while the
receiver is slow and therefore omits the latency that would have accrued for missed arrivals. A
completed-event rate is not maximum throughput when the offered rate is explicitly bounded. Each
result needs its source label, payload/workload configuration, duration, environment and percentile
method; the current trials label the source synthetic.

| Trial | Completed events | Completed rate | p50 | p99 | p99.9 |
|---|---:|---:|---:|---:|---:|
| `open-loop-trial-1` | 100,000 | 99,801.38/s | 3.583 ms | 8.879 ms | 13.455 ms |
| `open-loop-trial-2` | 100,000 | 99,324.76/s | 3.745 ms | 24.159 ms | 31.519 ms |
| `open-loop-trial-3` | 100,000 | 99,715.83/s | 4.691 ms | 11.615 ms | 14.231 ms |

Source JSON files are under `bench/results/2026-12-03-open-loop-trial-{1,2,3}/result.json`; the
summary is generated by `bench/summarize.sh`. These are synthetic Kafka transport runs on a local
container, not end-to-end market-path measurements. The legacy trial set reported synthetic Kafka
rates of 409,762-495,025 events/s and p50/p99 of 5-12/10-23 ms. It lacks a p99.9 measurement and
does not have identical offered-load semantics to the scheduled open-loop run. It is not evidence
for the historical “340K+ at 42 ms” goal, and neither set identifies what fraction of latency belongs
to CPU, network, broker scheduling, callback observation or downstream services.

Trace instrumentation records exchange timestamp, local receive, parse completion, enqueue start and
return, Kafka delivery callback, consumer poll return, watermark completion, aligned feature publish
and checkpoint, and, in the separate news path, daily-feature consumption through persisted/published
signal. A saved synthetic ingestion-only trace has 54 same-process receive/parse samples and 54
parse/enqueue samples. The updated bounded reporter produced:

| Interval | Samples | p50 | p99 | p99.9 |
|---|---:|---:|---:|---:|
| WebSocket read completion to parse completion | 54 | 29 µs | 164 µs | 164 µs |
| Parse completion to producer enqueue begin | 54 | 563 µs | 13,863 µs | 13,871 µs |
| Producer enqueue begin to Kafka delivery callback | 54 | 3,105 µs | 52,415 µs | 52,767 µs |

These are synthetic ingestion process timings, not a full stream. The saved trace contains 325 JSONL
records, zero suppressed records and zero lineage edges; it has no consumer/bar/feature/news stages.
The exchange-to-receive interval is explicitly unmeasured because exchange time is external. Across
process sessions, intervals are also left unmeasured unless the reporter can match a same-session
monotonic clock. Identity edges are separate from durations and report fan-in/fan-out plus recorded
first/last source receive wall-time bounds. A bar aggregates multiple raw trades, incremental
features join multiple bars, and the daily model path is independent of `market.features`; there is
no single raw-tick-to-daily-signal duration. The queue/enqueue and consumer intervals overlap. Their
percentiles cannot be summed. Synchronous bounded trace writing can perturb the path; tracing-off
and tracing-on runs must be compared.

The trace source and generated summary are in
[`bench/results/2026-12-03-synthetic-ingestion-trace-success/`](../../bench/results/2026-12-03-synthetic-ingestion-trace-success/).

A later ARM64 container smoke saved ingestion, hybrid aggregator, and feature-engine traces at
[`bench/results/2026-12-04-container-image-smoke/traces/`](../../bench/results/2026-12-04-container-image-smoke/traces/).
The reporter verified a common Linux boot ID but found a different time-namespace inode for each
container, so it explicitly excluded cross-container spans. The synthetic source receive clock is
also an event-time annotation, not a measurement of processing latency. These traces support local
service-level inspection only; they do not provide a comparable raw-trade-to-feature latency. The
daily FinBERT-to-XGBoost path has separate persistence and publish hooks, but this smoke's separately
containerized pipeline cannot join their stage clocks to the market services. Their values are not
summed into a single path percentile.

Recorded run summary:

```sh
bench/summarize.sh bench/results/2026-12-03-legacy-trial-{1,2,3}/result.json \
  bench/results/2026-12-03-open-loop-trial-{1,2,3}/result.json
bench/stages.sh bench/results/2026-12-03-open-loop-trial-3/result.json
```

The stage table shows the combined transport interval dominates the observed completion latency in
that trial, but that interval combines producer batching/network, broker, and consumer scheduling.
It is not a CPU profile. Linux `perf`, a flamegraph, and an independently measured top-three cost
ranking remain open. macOS correctly reports a skip for Linux-only perf collection.

## 6. Offset-initialization incident (Phase 1)

During synthetic fresh-topic baseline reproduction, the publisher completed but a new consumer group
did not warm up. The harness exposed `Kafka initial offset seek: Local: Erroneous state`. The
consumer wrapper had `auto.offset.reset=error`, then attempted to seek a partition after it had
already transitioned into an error state. The first harness obscured the cause because the
publishing thread waited for warmup while the consumer worker had failed; an exception could leave a
joinable worker at shutdown.

The fix resolves missing committed offsets in eager assignment, before the partition enters the
failed state. New partitions begin at the retained beginning. Existing commits must be within the
queried retained range; a retention gap fails closed. Revocation does not auto-commit. The benchmark
harness now joins/cancels the worker and shares the failure state. The test suite covers fresh groups,
owned versus revoked commit behavior, expired offsets, queue pressure, and spool replay. The bug and
fix are documented in [`docs/kafka-offset-initialization-2026-12-03.md`](../kafka-offset-initialization-2026-12-03.md).

This is one reproduced Phase 1 bug, not a Phase 3 postmortem and not evidence of thousands of
randomized failures. The tests use synthetic input and local single-node Kafka. They do not prove
provider gap repair, arbitrary network partitions, multibroker recovery, Kafka/PostgreSQL atomicity
or end-to-end exactly once.

## 7. Synthetic end-to-end product fixture

The local product integration test now drives the market and news paths through a shared Kafka and
PostgreSQL test stack. The market fixture contains 18 symbols. The test removes the final XLK and
SPY daily bars before ingestion, streams the fixture, and verifies the five-minute bars, aligned
incremental features, and daily returns against closes reconstructed from Kafka-produced bars. A
separate synthetic article then passes through the FinBERT ONNX feature path, daily news aggregation,
the deployed XLK XGBoost model, PostgreSQL signal persistence, the market API and the frontend API
proxy. It asserts the article citation and reports the signal as experimental with uncalibrated
confidence. The signal fixture is a functional integration check, not a prediction-quality result.

The initial recorded run used Docker Engine 29.10.1, jq 1.8.1 and npm 11.17.0. Kafka and PostgreSQL
ran in a unique Docker Compose project; application binaries and Vite ran as host processes. A
second local smoke built both application images from pinned bases on ARM64, ran Compose API/UI/news
prediction services, and launched market ingestion, hybrid bar aggregation, feature engine,
daily-bar loading, news ingestion and FinBERT enrichment from the backend image. It produced 18
five-minute bars and 18 feature checkpoints, and the API/frontend proxy returned the experimental,
uncalibrated persisted XGBoost signal with the synthetic fixture article. Exact response bodies,
service logs, image IDs, traces, database checks and checksums are recorded in
[`bench/results/2026-12-04-container-image-smoke/`](../../bench/results/2026-12-04-container-image-smoke/)
and summarized in
[`docs/operations/evidence/2026-12-04-container-image-smoke.md`](../operations/evidence/2026-12-04-container-image-smoke.md).
The initial host-process product run's evidence boundary is recorded in
[`docs/operations/evidence/2026-12-03-product-fixture.md`](../operations/evidence/2026-12-03-product-fixture.md).
The container smoke verifies the local ARM64 image and synthetic service path, not x86 runtime,
cloud deployment, live provider ingestion, production readiness, or complete raw-event-to-daily-
signal lineage. Its services used separate Docker time namespaces; the reporter excluded
cross-container durations instead of inferring a shared clock. No end-to-end latency is claimed.

## 8. Observability and operational controls

Prometheus scrapes ingestion, bar aggregation, feature processing, API and news prediction endpoints.
The current rules cover target scrape failures; high, partial and unavailable cached consumer-lag
estimates; lag query errors; transient Kafka errors; producer queue retries; ingestion spool
backlog/capacity; per-record handler latency; rejected/dead-letter traffic; and ID-cache capacity.
Grafana plots throughput, persistence failures, cache utilization, lag coverage, handler durations,
source-receive-to-feature-checkpoint, daily-feature-to-signal checkpoint, and ingestion spool state.

The consumer-lag values use each consumer's committed offsets and librdkafka's cached high
watermarks. Assigned partitions without usable offset samples are omitted. Operators should compare
sampled partitions against assigned partitions and treat partial or unavailable as unknown, not
zero. Handler duration starts after poll, so it excludes time waiting for Kafka. Feature freshness
histograms discard missing, future, and stale receive timestamps to avoid contaminating live-path
latency with historical replay; counters record excluded samples. The dashboard now places valid
first-receive histogram counts beside missing/future and over-one-hour exclusions. If there are no
valid samples, the target cannot be measured; the display and optional rules leave the state unknown
rather than treating the absence as a healthy zero. This freshness boundary is source-receive to
feature checkpoint, distinct from exchange-event-time lag, and synthetic replay can materially
change their relationship.

Prometheus rule evaluation is not paging. The local stack has no Alertmanager receiver configured.
There is not yet an accepted numeric SLO for freshness or correctness, nor an explicit error budget.
A separate generator creates multiwindow burn rules only when an operator explicitly supplies an
exact histogram boundary, budget fraction and rolling budget period; its promtool tests use
synthetic test-only values and do not claim production compliance. The generated rules omit
zero-traffic and unavailable series, so absence remains unknown.
For correctness, a denominator needs at minimum the expected primary contributions, late side-output
events, true duplicate matches, valid-input filter false positives, rejected/malformed records and
replay/restore state. A late-event rate by itself cannot establish completeness. Any alert target
must be configuration, not a hidden claim that the platform meets an SLO.

## 9. Research pipeline evidence and limits

Historical model artifacts include multiple walk-forward and backtest experiments. Their dates,
features, target definitions and data provenance differ; they cannot be pooled into one performance
claim. The legacy IWM result is a reference hypothesis, not a guarantee of edge. The v2 XLK run
below verifies 36 monthly out-of-sample periods for the next-close label, so the period-count
threshold is met for that bounded single-ETF experiment. It does not satisfy full acceptance:
publication timestamps and historical holdings availability are not independently verified,
all-sector coverage is absent, and the target 1.30 net Sharpe is not supported by the checked
artifacts. Each performance number should link to its reproducible model manifest and evaluation
command.

The XLK historical news experiment has a data coverage caveat: validated SEC N-PORT holdings start
in 2019. FNSPID publication timestamps need independent verification before they can support strict
point-in-time claims. Issuer-to-ticker resolution does not cover every filing. FinBERT is frozen and
versioned; its outputs are features, not proof that news caused or predicted a return. Signal themes
currently use a transparent keyword taxonomy. They are not an unsupervised topic model. Confidence
is not calibrated unless a training-only calibration procedure and held-out reliability evidence
are recorded.

### Bounded next-close XLK reproduction

The new native C++ run uses the final `target_next_close_up` classification label, defined as
`close[t+1] > close[t]`. A separate C++ label verifier compared every row with local XLK daily bars:
1,257 rows from 2019-01-02 through 2023-12-28 and zero mismatches. The monthly expanding evaluation
contains 36 chronological test periods and 752 held-out rows from 2021-01-04 through 2023-12-28.
The saved booster and serialized fold calibrator verifier reloaded each fold model, rebuilt test
windows from the source dataset, and matched all saved probabilities to the 17-digit held-out CSV
with maximum absolute delta zero (tolerance `1e-7`). The calibration method is a bounded Platt
variant; the same validation window is used for early stopping and calibration, so calibration is
not independently selected in this run.

| Held-out classifier output | Accuracy | ROC AUC | Log loss |
|---|---:|---:|---:|
| Raw XGBoost | 0.505319 | 0.484049 | 0.702136 |
| Fold-calibrated XGBoost | 0.488032 | 0.485586 | 0.761276 |

The fitted calibration worsened accuracy and log loss here. The executable strategy result is
reported separately: the model produces a next-session-open entry and same-session-close exit,
with 1 bp fee, 2 bp half-spread and 2 bp slippage per turnover. It returned `-22.2843%` total,
`-8.0911%` CAGR, Sharpe `-0.5040`, Sortino `-0.6817`, maximum drawdown `-29.9226%`, turnover 754,
and profit factor `0.8909`. These returns are not the classification target. The continuous
buy-and-hold benchmark returned `+50.6838%` over a different holding interval; the comparison is
informative but not interval matched. The run supports no positive edge claim.

The run reused cached FinBERT feature rows; it did not rerun article inference. Input dataset
SHA-256 is `8a484a249efe2af61f46ca38cff3003bfdf1e205daf03a86690d3291143cec8`; schema hash is
`18245b973b202619d0aa9212eaf4d43ce58966e3b173fc66858760b915cf0830`; pooled FinBERT ONNX hash is
`c7f8304257b2a587d9d9b348410b3809cc9403da909cc0331a63294426e4205a`; tokenizer hash is
`07eced375cec144d27c900241f3e339478dec958f92fddbc551f295c992038a3`. Run manifest, fold models,
held-out predictions, strategy returns, label checks and reloaded-model verification are in
[`backend/artifacts/v2-xlk-next-close/2026-12-03-v3/`](../../backend/artifacts/v2-xlk-next-close/2026-12-03-v3/).
Reproduce with `backend/scripts/run_v2_xlk_evaluation.sh NEW_RUN_ID`; it fails rather than
overwriting a prior run and checks the cached dataset/model/schema hashes. Publication timestamps
remain unverified and the news dataset ends in 2023, so this does not substantiate strict historical
intraday point-in-time availability.

### Target-definition and provenance audit

An important mismatch remains between some existing experiment artifacts and the final product
target. Several Nov-2026 sector walk-forward and backtest reports use **next-session open-to-close**
labels/returns. The accepted final research target is **next-close direction**. Open-to-close
performance is not a proxy for next-close classification and must not be relabeled to fit the final
claim. The final target's timestamp convention, cutoff, neutral-class policy, and execution boundary
should be stated in the model manifest and executable command. The v2 run above is distinct from
those legacy results and uses an explicit next-close label, but its reuse of cached FinBERT features
and unverified article publication timestamps limit its point-in-time claim. The legacy 36-fold
open-to-close results remain experiment infrastructure and exploratory model behavior only; they do
not validate the final next-close pipeline.

The current historical news files end in 2023. The publication-time field's source and accuracy
need independent verification before using it as a strict information-availability timestamp. A
headline ingestion date or date-only article field cannot establish a point-in-time cutoff with
intraday accuracy. Where timestamp uncertainty remains, observations should be excluded or the
evaluation should declare a conservative embargo, then rerun the full chronology. No inference
should be made that an article was available before it appeared to the data source.

SEC N-PORT holdings validation begins in 2019, which constrains point-in-time constituent features
to that starting date unless an earlier source is independently validated. Issuer-to-ticker mapping
is incomplete; unresolved positions must remain visible as coverage gaps. Survivorship-free ETF
membership needs historical filing/effective dates and a consistent rule for whether a filing was
available on a prediction date. A current constituents file cannot stand in for historical
membership.

For every fold, store training and test date ranges, input checksums, target code/version, cutoff
source, membership source, feature schema/hash, FinBERT and tokenizer versions, XGBoost configuration,
seed, calibration/threshold procedure, transaction costs and held-out predictions. The test window
must remain untouched while these settings are selected. Save predictions so metric/report code can
be tested independently from model training.

The aspirational 1.30 net Sharpe remains unsupported by the checked artifacts. Omit it from resume
and host-match text until a reproducible held-out next-close strategy test demonstrates it with
costs, a declared rebalancing rule, benchmark comparisons and an untouched period. If the result is
negative or unstable, that is the conclusion to report. Predictive metrics and strategy metrics
belong in separate tables because classification skill does not guarantee positive net returns.

The confidence shown by a UI must be tied to calibration evidence and coverage. If a model has not
been calibrated on an appropriate chronological validation segment, label its probability as a raw
model score rather than calibrated confidence. Preserve both the raw XGBoost direction and the
user-facing research recommendation policy; otherwise a Neutral fallback can conceal a weak model
or make output difficult to audit.

Performance claims require fixed data checksums, source permissions, window boundaries, named feature
order/hash, model and tokenizer versions, threshold/calibration provenance, execution costs and
held-out predictions. Classification metrics (accuracy, balanced accuracy, ROC AUC, log loss and
calibration) must be separated from strategy metrics (Sharpe, Sortino, CAGR, maximum drawdown,
turnover, hit rate and profit factor). Every trade simulation must apply cost and execution
assumptions first. Negative and inconclusive results are valid outcomes.

## 10. Related systems and lessons

The Dataflow Model frames correctness, latency and cost as a policy choice for unbounded, unordered
data. Arrakis borrows the conceptual distinction of event time, processing time, watermarks, windows
and late data; it does not reproduce Dataflow's full trigger, accumulation, retraction, runner or
state semantics. The next useful experiment is a completeness-versus-latency sweep over replayed
arrival order with a clearly defined denominator.

An opt-in C++ Pub/Sub adapter now builds against pinned google-cloud-cpp 3.14.2 and passed a
loopback emulator test for ordering keys, binary payload framing, duration caps and invalid input.
The executable refuses managed publishing. It accepts already serialized records and is not wired
to the canonical Finnhub parser or Protobuf path. The Beam code remains a DirectRunner oracle, not a
Dataflow source; no managed cloud resource or API was used. The local build and emulator evidence is
recorded in [`docs/operations/evidence/2026-12-04-pubsub-sdk-build.md`](../operations/evidence/2026-12-04-pubsub-sdk-build.md).

MillWheel's design emphasizes durable per-key state, record identity, checkpointing and strong
production semantics. Arrakis has keyed state, event IDs, PostgreSQL checkpoints and replay, but the
implemented paths currently provide at-least-once delivery. The comparison motivates making state
and output boundaries explicit; it does not justify calling this implementation MillWheel-like in
its guarantees.

Photon is a useful analogy for joining independently arriving streams where duplicate or missing
effects can have billing consequences. The lesson for an ad click/impression pipeline is to define
identity and the business-effect invariant, retain evidence, handle late joins and duplicate delivery,
and reason about recovery across storage boundaries. Arrakis is not an ad system and does not
implement Photon.

Kafka transactions offer atomic Kafka input-offset/output writes when used consistently with
transaction-aware consumers. A PostgreSQL transaction is a separate system boundary. Exactly-once
inside Kafka must not be generalized to end-to-end application exactly once without idempotent
external effects, coordinated checkpoints or reconciliation and tests.

The Tail at Scale argues for attention to tail latency and variance. Arrakis records p50/p99/p99.9
for synthetic trials and is adding service histograms, but its current sample duration, event volume,
single-node environment and absent real-capture workload are too narrow to characterize deployment
tails. Increasing batch size may raise throughput while worsening queueing and tail latency. The
decision requires a controlled sweep and a declared operating target.

## 11. Next experiments and acceptance criteria

1. Define the heuristic watermark algorithm and production operating point only after representative
   disorder is available. Compare fixed and heuristic candidates against the same preserved replay.
2. Add a per-window expected-occurrence denominator so primary completeness, late output counts,
   true duplicates, and Bloom false positives can be audited separately. Existing finalized-bar
   internal invariant metrics do not provide this denominator.
3. Extend recovery verification beyond the ten passing seeded trials and one broker-restart smoke
   to checkpoint corruption, retention gaps and multi-partition skew. Keep the test-only failpoint
   scope and single-broker limitations explicit.
4. Preserve exact ID decisions behind Bloom/cuckoo hints and measure memory/false-positive behavior.
   No valid-event loss budget is selected, so a filter hit cannot be the final drop decision.
5. Keep separate tests for Kafka transactional input/output and PostgreSQL checkpoint/outbox
   boundaries; a PostgreSQL commit is not part of Kafka's transaction.
6. The local C++/Beam DirectRunner differential has matched bounded synthetic fixtures. Build a
   Dataflow-compatible source/window path before describing the DirectRunner oracle as a deployable
   pipeline; managed execution remains unapproved and unrun.
7. Keep live capture off until explicitly enabled and provider rights are confirmed. Only then can
   real disorder, burstiness, symbol skew, completeness and market-data throughput be measured.
8. Profile and scale on a bounded Linux container workload. Report the host/kernel, compiler, broker,
   partitions, payload size, source, duration, offered/completed rates, failures and p50/p95/p99/p99.9.
9. No numeric freshness/correctness SLO was selected. The configurable rules and test-only fixtures
   exist; an operator must supply targets, and source-contribution coverage must remain visible.
10. Verify FNSPID publication timestamps and historical holdings availability before expanding the
    36-period XLK result into a point-in-time claim. Preserve the current negative metrics and
    promotion=false state unless new held-out evidence supports a change.

## 12. Conclusion

Arrakis now has a multi-service C++ path, explicit Kafka offsets, PostgreSQL persistence/outbox,
replay, schema fixtures, monitoring, and reproducible synthetic fault and benchmark evidence. This
bounded local evidence does not establish real-feed completeness, production correctness,
end-to-end exactly-once output, full-path latency, market-data scale, model profitability, cloud
cost or public data rights. Next, measure completeness, recovery boundaries, source provenance and
permissions before making headline claims; throughput alone cannot answer those questions.

## References

1. Tyler Akidau et al., [The Dataflow Model: A Practical Approach to Balancing Correctness, Latency, and Cost in Massive-Scale, Unbounded, Out-of-Order Data Processing](https://www.vldb.org/pvldb/vol8/p1792-Akidau.pdf), PVLDB 8(12), 2015.
2. Tyler Akidau et al., [MillWheel: Fault-Tolerant Stream Processing at Internet Scale](https://research.google/pubs/millwheel-fault-tolerant-stream-processing-at-internet-scale/), PVLDB 6(11), 2013.
3. S. Ananthanarayanan et al., [Photon: Fault-tolerant and scalable joining of continuous data streams](https://doi.org/10.1145/2463676.2465272), SIGMOD, 2013.
4. Apache Kafka, [Design: Delivery Semantics](https://kafka.apache.org/44/design/).
5. Jeffrey Dean and Luiz André Barroso, [The Tail at Scale](https://doi.org/10.1145/2408776.2408794), Communications of the ACM 56(2), 2013.
6. Google SRE, [Service Level Objectives](https://sre.google/sre-book/service-level-objectives/).

## Reproduction and evidence index

```sh
# Summarize the checked-in synthetic benchmark results.
bench/summarize.sh bench/results/2026-12-03-legacy-trial-{1,2,3}/result.json \
  bench/results/2026-12-03-open-loop-trial-{1,2,3}/result.json

# Report stage intervals from existing run outputs.
bench/stages.sh bench/results/2026-12-03-open-loop-trial-3/result.json

# Broker recovery integration (requires local Docker and built binaries).
bash backend/tests/kafka_commit_rebalance_integration.sh \
  "$PWD/backend/build/release/market-stream-fixture" \
  "$PWD/backend/build/release/market-ingestion"

# Main stream replay integration (requires local Docker and a configured build).
ctest --test-dir backend/build/release -R arrakis_market_stream_replay_integration --output-on-failure
```

Evidence files: `bench/results/2026-12-03-summary.md`, per-trial `result.json` and `samples.json`,
`bench/results/2026-12-03-checks/kafka-recovery.log`,
`docs/kafka-offset-initialization-2026-12-03.md`, `docs/arrakis-v2-scope.md`,
`backend/docs/stream-delivery-semantics.md`, `backend/docs/local-operations-runbook.md`,
`backend/prometheus-alerts.yml`, and `backend/grafana/dashboards/market-stream.json`. Current
benchmark fixtures and transport trials are synthetic. Keep private provider captures outside the
public repository. No repository-wide license has been selected; the vendored HDR histogram license is in
`bench/vendor/hdr/COPYING.txt` and must remain with that code. The stage-trace code under
`backend/include/arrakis/observability` is separate from that dependency.

The frozen FinBERT weights are derived from ProsusAI/FinBERT. Its upstream model card declares
CC-BY-NC-SA-4.0, which includes noncommercial and share-alike terms. The local bootstrap uses a
hash-pinned public ONNX export and does not grant permission to use it commercially or redistribute
the weights. See [`backend/models/finbert/README.md`](../../backend/models/finbert/README.md) for
artifact pins, the conversion source, and the current model license provenance. The repository has
not selected a top-level license.
