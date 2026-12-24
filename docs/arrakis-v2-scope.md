# Arrakis v2 whole-upgrade scope audit

Historical scope audit, originally started 2026-12-03 and updated 2026-12-04. It describes
code present separately from behavior verified by saved artifacts. For current evidence, use the
2026-12-04 [continuation handoff](../handoff/ARRAKIS_V2_HANDOFF.md), especially its Verified evidence
section; this document preserves earlier notes and is not authoritative where they differ.
It does not authorize provider access, cloud spend, data redistribution, service-policy changes, or
any later DECISION choice.

## Current architecture and evidence boundaries

The application is a C++20/CMake monorepo. `backend/src/market_stream.cpp` owns Finnhub WebSocket
ingestion, normalization, source timestamps, local durable spool, and Kafka publishing. Kafka
adapters are in `backend/src/kafka.cpp`; protobuf event schemas are in `backend/proto/`. The
`bar_aggregator` service consumes keyed trades, maintains event-time windows and per-symbol state,
persists bars/outbox rows in PostgreSQL, and emits downstream bars. `feature_engine` incrementally
derives the `market.features` schema with PostgreSQL checkpoint/replay. Separately, the daily
research path assembles market/news features for XGBoost from historical daily bars plus cutoff-
filtered intraday rows; it is not a direct consumer of incremental `market.features`. `news_nlp`
implements frozen
FinBERT ONNX scoring/embedding, point-in-time news aggregation, membership-aware features, and
themes. `ml_model` contains C++ dataset, XGBoost training/inference and walk-forward/backtest tools.
`prediction_service`, `market_api`, and `frontend` expose research signals. Compose, migrations,
Prometheus/Grafana, health endpoints, runbooks, and broker-backed integration scripts exist.

Phase 1 implementation includes a C++20 open-loop synthetic benchmark, vendored HDR histogram, seeded
checks, same-process stage traces/reporter, scripts for archived trials and Linux profiling, sanitizer
workflow wiring, a fixture ingestion path, and a Kafka offset initialization fix. Evidence for these
components and the ARM64-only container smoke is itemized in `handoff/ARRAKIS_V2_HANDOFF.md`
(Verified evidence items 4, 5, 9, 10 and 12). Saved logs in `bench/results/` show the scoped benchmark sanitizer checks and related bounded runs. A
The handoff records the native production/capture/Protobuf suite and pinned Java Beam differential
as separate bounded checks, with their precise local artifacts. They are not evidence of GitHub CI success.
See `handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence items 2 and 12). Synthetic Kafka
results measure transport with synthetic payloads, not source-to-signal service latency. Stage
traces do not encode complete many-to-one event lineage. Linux `perf`/flamegraph evidence and real
captured replay are absent.

These paths do not yet form a single raw-tick-to-model latency measurement. A bar aggregates many
trades; the daily news/model path aggregates many articles and market rows. Diagnostic edge hooks
now cover raw occurrence→bar, incremental bar→`market.features`, and daily feature→signal lineage,
but a complete trace has not been verified. The reporter excludes cross-session and exchange-clock
durations, so full-path latency still needs compatible clock measurements.

Legacy boundaries remain at-least-once. In the opt-in hybrid path, Kafka transactions cover Kafka read-process-write boundaries while PostgreSQL checkpoint/outbox state is reconciled by identity; they are not one cross-system transaction. The newer saved hybrid fault matrix contains 14 process-fault trials (3 + 10 + 1 broker-restart trial), each passing its stated database, C++ bar/checkpoint, read-committed bar and exact late-payload audits. This is bounded evidence, not thousands of trials, a packet-level network partition, or a global exactly-once proof. The production Bloom mode is only a bounded RAM hint before exact PostgreSQL identity/digest verification on every delivery; filter-only suppression has no accepted loss budget. See `handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence), `experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1/`, `experiments/results/2026-12-04-hybrid-fault-matrix-10-v1/`, `experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5/`, and `DECISIONS.md` D003–D006. The versioned opaque-frame container,
bounded local WebSocket recorder, and paced replayer exist; a TLS loopback CLI test passed without
contacting a provider. Parser-backed fixture replay assigns capture occurrence IDs and emits one
normalized protobuf per parsed trade. No real provider call has been made. Finnhub account
entitlement and applicable redistribution permission remain unverified; provider terms reviewed in
the plan restrict redistribution of both raw and derived data.
Never publish captures or derived real-data artifacts without checking permission. User explicitly
directed that live capture remain off for now.

Correctness reports must identify denominators: late side-output count/rate versus expected primary
window contributions (primary completeness); retained-ID duplicate matches versus duplicates after
expiration/restart; probabilistic false positives that suppress valid unique inputs separately from
true duplicate hits. None alone proves crash-safe exactness. FNSPID publication timestamps are
unverified; current research data ends in 2023 and SEC N-PORT holdings coverage starts in 2019.

`legacy_content_event_id` retains the content-derived identity based on source, symbol, exchange
time, price, volume, frame-local sequence and conditions. It is not provider-issued: repeated
legitimate prints may be indistinguishable, while reordering frame contents can change the hash.
Parser-backed ingestion assigns `event_id` from capture session, record, frame and trade index;
the raw frame is preserved for replay and DLQ evidence. These occurrence coordinates establish
captured-arrival identity, not unique exchange-trade identity.

## Live implementation and evidence matrix

| Area | Code present | Local evidence | External/decision status |
|---|---|---|---|
| Capture container and paced replay | `backend/include/arrakis/capture/`, `backend/libs/capture/`; opt-in bounded `market-ingestion --capture`; frame-level pack/reader/pacer; parser-backed fixture publisher in `backend/tests/market_stream_fixture.cpp` | Local TLS CLI capture test passed; capture, market-core and streaming tests passed. The broker spool test verifies original occurrence IDs and exact serialized payload bytes survive recovery once, with separate IDs for fresh content-identical arrivals. | Live provider calls remain off per user. Fixture evidence is synthetic/local. |
| Late side output | `late_trade_event.proto`, config/topic initialization, aggregator publisher, deterministic source-coordinate ID, original payload/window metadata, PG exact occurrence ID + durable late intent/outbox before publish | Domain/checkpoint tests pass. The handoff lists the stateful aggregation late publish/replay broker regression as remaining work; producer/offset broker evidence does not close it. See `handoff/ARRAKIS_V2_HANDOFF.md` remaining work item 3. | Accepted behavior; PostgreSQL and Kafka remain distinct durability boundaries. |
| Recovery | V015–V017 PostgreSQL checkpoint, global exact-ID/digest ledger, active window/constituent state, offset/output intent and candidate watermark state; Kafka transaction API and opt-in hybrid service mode; durable symbol-partition ownership | C++ PostgreSQL API integration covers claim/load/transition/duplicate/stale-owner/conflict/bounds/recovery provenance. Broker suites cover aborted-output invisibility, retention gaps, backpressure and spool identity. The current saved fault matrix has 14 process-fault trials with the audits stated in the handoff; it does not close all transaction ambiguity, packet-level partition or broad chaos cases. See `handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence items 1 and 3). | D004/D005/D006 selected. No cross-system atomicity or global exactly-once claim. |
| Producer sweep controls | Optional `ARRAKIS_KAFKA_LINGER_MS`, `ARRAKIS_KAFKA_BATCH_SIZE_BYTES`, `ARRAKIS_KAFKA_COMPRESSION` wired into librdkafka config | Compile and broker boundary tests pass; measured sweep outputs are separate work. | Idempotence and `acks=all` remain enforced; no tuning winner selected. |
| Observability and packaging | Role-specific Compose probes; exclusive StageTrace output with bounded parent edges; raw-occurrence→bar and daily-feature→signal hooks; hybrid counters/availability gauges for finalized-bar membership/identity invariants; effective PostgreSQL durability settings are queried and logged | StageTrace tests pass. Metrics audit actual finalized-bar `trade_count`/membership agreement, unique nonempty occurrence IDs, and receive bounds; this is not a primary-completeness check. Raw occurrence→bar→incremental feature lineage and full source-to-signal latency remain unverified. Daily XGBoost assembly is separate from incremental `market.features`. | SLO values and correctness denominators remain evidence/config driven. No per-record physical fsync or full input-completeness claim. |
| Model/research | Frozen FinBERT/XGBoost pipeline; verified next-close labels, fold-local monthly evaluation, held-out predictions, retained fold models, hashes and costed strategy report in `backend/artifacts/v2-xlk-next-close/2026-12-03-v3/` | v3 covers 36 monthly windows and 752 held-out rows from 2021-01-04 through 2023-12-28. Calibrated accuracy 0.4880, ROC AUC 0.4856, log loss 0.7613; next-open-to-close modeled strategy Sharpe -0.504 after stated costs. This is negative/inconclusive evidence. | Final target is `close[t+1] > close[t]`. FNSPID publication-time provenance and source coverage remain limitations; SEC N-PORT coverage begins in 2019. |

Prior research artifacts include walk-forward data and negative/inconclusive results. They do not
validate the aspirational 1.30 Sharpe claim. Model scope is FinBERT + XGBoost; no Logistic Regression
artifacts are to be designed, trained, evaluated, compared, or retained for this path. No real
brokerage or trading is in scope.

## Eight-phase scope

| Phase | Existing components and evidence | Missing work / acceptance artifacts | Dependencies and gates |
|---|---|---|---|
| 1. Baseline and latency anatomy | `bench/stream_benchmark.cpp`, `bench/core.hpp`, vendored HDR, `bench/trace_report.cpp`, `bench/run.sh`, `bench/profile.sh`, service instrumentation in `backend/src/market_stream.cpp` and bar aggregation, fixtures and CI config. Saved synthetic trials, harness sanitizer logs, offset recovery log. | Compare historical harness workload within documented scope; stage-level p50/p99/p99.9 from linked causal traces; explain trace coverage and clock boundaries; Linux perf/flamegraph with environment/revisions; address unresolved source-to-signal lineage. Artifacts: commands, checksums, environment, result JSON, trace report, perf/flamegraph. | No DECISION required for diagnostic-only work. Linux host needed for `perf`. Keep claims scoped to workload. |
| 2. Real data and watermark trade-off | Finnhub live client (live use explicitly off); frame-level opaque capture/replayer and bounded local recorder; parser-backed fixture publisher; opt-in heuristic candidate and Bloom hint in hybrid mode; durable exact PostgreSQL ledger; additive late topic and intent | Analyze disorder/duplicates/burstiness/clock age; sweep heuristic parameters against expected-window completeness and latency; measure production Bloom memory/FPR at realistic cardinality; complete late-topic crash/replay acceptance fixture. | Candidate policy is opt-in and parameterized; default/operating point remains unchanged. Live provider stays off by user direction; account limits and redistribution permissions are unknown. |
| 3. Failure correctness | Local spool; V015–V017 scoped PostgreSQL checkpoint with exact IDs/digests, active bar state, candidate watermark state, output intent and explicit initial offsets; Kafka transactions/read-committed consumers; durable symbol-partition ownership. Cross-system boundaries remain separate. | Expand the bounded 14-trial process-fault evidence to cover remaining commit ambiguity, mid-PG transaction, late output, packet-level broker/network partition and retained-range cases; compare IDs, bytes, bars and terminal classes against failure-free references. Kafka is never atomic with PostgreSQL. | D004/D005/D006 selected. Java Beam oracle is independently implemented; strict identity is captured occurrence IDs, not unique exchange trades from content hashes. |
| 4. Performance and scale | Benchmark harness, keyed Kafka producer/consumer, bounded queues/spool, six-partition synthetic transport harness and profiling script. | First establish perf baseline; then independently sweep threading/queues, batching/compression, key skew mitigations, backpressure behavior and homelab scale. Artifacts: benchmark matrix, raw run manifests, profiling, tail distributions and resource use. | Separate DECISIONs for queue/thread model, Kafka batching, skew strategy, and block/load-shed policy; measured bottleneck and reproducible input needed before optimization. Homelab access required for cluster results. |
| 5. Observability and operations | Prometheus exporter, metrics, Grafana dashboards, health checks, Compose, recovery scripts, local operations runbook. | Define measured freshness/correctness denominators, SLOs and error budgets; alert rules and dashboard validation; one postmortem grounded in verified incident. Artifacts: SLO spec, tested alerts/dashboard, runbook updates, postmortem. | SLO target selection is an operating decision; base denominators on Phase 2/3 findings. |
| 6. Cloud comparison (optional) | A local Pub/Sub SDK build/emulator check exists; no managed Pub/Sub/Dataflow deployment is evidenced (handoff Verified evidence item 11). | C++ Pub/Sub adapter and Beam/Dataflow pipeline; comparison of semantics, latency, operational effort and cost. | DECISION whether to execute; per-run cost estimate and explicit spend approval; credentials/quotas and account setup. No spend is authorized. |
| 7. Model honesty | Frozen FinBERT ONNX feature code, named schema, XGBoost-only training/runtime, next-close label check, 36 monthly folds, 752 held-out predictions, hashes and costed strategy comparison in v3 artifacts. | Audit publication-time provenance and 2019 holdings coverage; reproduce from a clean licensed input bundle; preserve negative metrics; avoid promotion until source-time and leakage questions are resolved. Generalize beyond XLK only after its evidence is sound. | Finnhub/FNSPID/SEC usage and redistribution constraints; historical constituent coverage; runtime/model dependencies. No Logistic Regression or unsupported prediction/profitability claims. |
| 8. Write-up/interview pack | Existing README, architecture/deployment docs, plan, decisions and evidence assets. | README with Google connections, architecture, verified plots/results and reproduction; 8–12 page technical report; `INTERVIEW.md` with pitch, walkthrough, decision evidence, surprises, questions, resume bullets; clean public packaging only after data/license review. | Depends on completed phases and evidence. Public publishing requires permissions for any source or derived data. No clean-history/license claim until verified. |

## Explicit exclusions and prerequisites

- No live trade execution, brokerage integration, profitability claims, or invented measurements.
- No live Finnhub capture until account-specific WebSocket entitlement, limits, and applicable data
  permissions are confirmed. Store captures locally only; do not redistribute raw or derived data.
- No cloud deployment/run or spend without cost estimate and the required explicit authorization; the Pub/Sub SDK/emulator build is local-only (handoff Verified evidence item 11). The local Pub/Sub SDK/emulator build is not managed cloud execution; see `handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence item 11).
- No changes that silently replace current watermark, late-event, dedup, checkpoint, queue, batching,
  backpressure, or partitioning behavior before the associated DECISION.
- No “exactly once” label until the end-to-end invariant and failure evidence pass.
- Synthetic fixtures and synthetic Kafka transport remain labeled as such.
- Real data/model artifacts are evidence only when dataset, timestamp provenance, checksums, target,
  validation windows, costs, and held-out predictions are recorded.

Open numeric SLO/error-budget, Bloom loss/sizing, watermark operating point, checkpoint batching, tuning winner, license, publication/history review, cloud execution and live-capture gates are listed with their required evidence in [decision gates](operations/decision-gates.md). Do not infer a selected value from code defaults.

## Ordered reviewable vertical slices

### Current modules and slice acceptance

The shared container and pacer implementation is
`backend/include/arrakis/capture/capture_replay.hpp` and
`backend/libs/capture/src/capture_replay.cpp`; bench files are wrappers. It stores source label,
session ID, one record per received frame, receive wall/monotonic timestamps, raw frame bytes,
optional opaque annotations, record count and SHA-256. Temporary files are unique; finalization
uses exclusive no-overwrite semantics but does not fsync. Replay emits one frame per occurrence,
including repeated content at a different frame coordinate. `market-stream-fixture publish-capture`
parses each frame once and emits one normalized protobuf per trade. Normal capture, TLS-loopback
CLI, parser/core and broker spool identity tests pass. Reduced ASan/UBSan and TSan tests pass for
market core, streaming core and StageTrace; ASan builds use the documented protobuf temporary
MESSAGE_GLOBALS opt-out to match the installed uninstrumented runtime. Formatter/tidy coverage
remains to be checked.

The opt-in Finnhub recorder exists and live use remains OFF by explicit instruction; the TLS loopback fixture passed without a provider call (see handoff Verified evidence item 6 and `docs/operations/evidence/2026-12-04-container-image-smoke.md`). Its local TLS fixture
test checks bounds and malformed-frame preservation without provider calls. Live calls stay off until
credentials, subscription symbol limits, WebSocket connection limits and retention permissions are
confirmed. Synthetic fixture runs do not call the provider. Real captures and manifests remain
local and ignored.

Phase 3's fault runner, state snapshot comparator and `beam_oracle/` must assign capture occurrence
IDs to expected outputs. Test faults at spool append,
spool durability, Kafka publication acknowledgement, PostgreSQL outbox commit, state checkpoint,
offset release and recovery boundaries, plus broker restart, network partition, reconnect storm,
clock skew, duplicate floods and out-of-order input. Every run stores seed, injected fault, source
checksum and normalized outputs. The recorded current hybrid matrix has 14 process-fault trials, not thousands; see `handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence item 1). `DECISIONS.md` records D004/D005/D006. The service now queries and logs effective
PostgreSQL durability/timeout settings, but the v7 SIGKILL manifest does not capture those values
yet; the Java Beam implementation is an oracle, not a production state engine.

Phase 4 cluster acceptance requires a verified inventory and access to three nodes (CPU, memory,
disk, network topology and broker placement) before a homelab scale result can be produced. Record
load source, replay factor, node count, partition/consumer counts, message size, duration, offered and
completed rate, p50/p95/p99/p99.9, resource use, and failures. Existing six-partition Kafka tests are
single-node synthetic transport evidence, not this acceptance.

For Phase 2, calculate per-symbol event-time disorder as `max_event_time_seen_so_far - current_event_time`
(floored at zero), exchange-time-to-receive age only with clock uncertainty recorded, and arrival
gaps/burstiness from receive monotonic deltas. Never sort replay by event time. Side-output event
counts do not substitute for primary-window completeness.

Phase 5 SLO acceptance requires explicit denominators and tested alerts for source freshness,
watermark lag, late-data side output, true duplicate matches, filter false-positive suppression,
consumer lag and recovery. Test alert thresholds with controlled fixtures/failures; no SLO target
or error budget is implied by existing metric names.

Phase 7 model acceptance targets at least 28 documented out-of-sample periods, but this is not an
existing achieved count for the specified final XLK pipeline. Each fold must record chronology,
training-only preprocessing/threshold/calibration, point-in-time news cutoff, constituents source,
feature schema/hash, FinBERT/tokenizer/model version, costs, predictions and untouched test dates.

Phase 8 public release acceptance requires selecting and adding a compatible `LICENSE`, verifying
all distributed assets, documenting clean-clone setup, linking a passing CI status badge, and
reviewing/replacing the current unreviewed development history. The repository currently has many
pre-existing changes; no cleanup or public-release preparation is implicit in this implementation.

1. Complete focused malformed-data, source-clock, trace-lineage and migration compatibility checks;
   preserve all existing working-tree changes and report run evidence separately from available code.
2. Complete verification of the opt-in hybrid/checkpoint path, including consumer ownership,
   restored heuristic candidate state, exact-backed Bloom mode, finalized-bar invariant counters and
   effective PostgreSQL settings.
3. Complete the stateful aggregator late-output broker regression and expand hybrid PG/Kafka crash
   ambiguity tests; compare recovered bars, late/DLQ classes and output intent against a failure-free oracle.
4. Expand seeded SIGKILL, broker restart/partition and bounded chaos trials; record trial counts,
   seeds, configuration fingerprints, source hashes and PostgreSQL durability settings.
5. Complete parser-backed disorder/burst/skew and filter-size/FPR experiments without live provider
   access; make operating parameter choices only from saved evidence and accepted decisions.
6. Add verified end-to-end trace and timing artifacts for raw occurrence→bar→incremental
   `market.features`; measure daily news/XGBoost assembly separately with its own cutoff lineage.
7. Finish Phase 4 scale/profile sweeps in the approved Docker Linux environment, clearly labelling
   shared-host containers rather than physical homelab evidence; validate Phase 5 alert rules and
   dashboards with explicit configurable thresholds.
8. Audit and reproduce the saved 36-fold XLK FinBERT/XGBoost next-close evaluation from a clean
   licensed input bundle; keep the target separate from strategy returns and disclose publication-time
   and historical constituent limits.
9. Assemble report/interview/README evidence, verify data and license permissions, and leave cloud
   execution, public release, or history changes behind their explicit authorization gates.

No performance or profitability estimate is supplied here because no corresponding reproducible
measurement was produced by this audit.
