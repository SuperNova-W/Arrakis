# Arrakis v2 — progress tracker

Mirrors the Arrakis v2 completion checklist exactly. An item is checked only with evidence
(merged commit/PR link, passing test or CI run, a command that reproduces the number, or a figure
in `docs/`). "Implemented but untested" stays unchecked. Evidence is written after each item.

Last updated: 2026-12-05 (evidence audit + root review: 5 items unchecked as insufficient evidence)

## Phase completion

| Phase | Checked / total | % |
|---|---|---|
| Data in | 1 / 4 | 25% |
| Latency anatomy (Phase 1) | 3 / 3 | 100% |
| Ingest | 0 / 4 | 0% |
| Kafka | 1 / 3 | 33% |
| Event-time engine (Phase 2) | 1 / 4 | 25% |
| State and recovery (Phase 3) | 3 / 3 | 100% |
| Verification | 3 / 5 | 60% |
| Scale (Phase 4) | 0 / 1 | 0% |
| Observability and ops (Phase 5) | 2 / 4 | 50% |
| Deployment and cost | 0 / 2 (+2 optional) | 0% |
| ML honesty (Phase 7) | 0 / 1 | 0% |
| Write-up (Phase 8) | 0 / 6 | 0% |

## Checklist

### Data in
- [ ] Capture tool records the real Finnhub stream with receive timestamps (respects terms/rate limits)
  - Status: in progress — authorized by D007; runner `bench/capture_live.sh` and terms note `docs/operations/finnhub-free-tier-capture.md`; 60 s weekend smoke connected/subscribed 18 symbols, 1 ping frame, 0 trades (`data/captures/2026-12-05/`, gitignored); first market-hours capture scheduled Mon 2026-12-07 09:31 ET
- [ ] Replayer at 1x-Nx speed preserving real disorder, duplicates and bursts
  - Status: partial — pacer now tested at 1×/10×/100×/max finite speed with order, duplicates and scaled gaps preserved (`arrakis_capture_tests` passed 2026-12-05); still needs a replay of a real capture. See `handoff/ARRAKIS_V2_HANDOFF.md` (Verified evidence item 6) and `backend/tests/fixtures/capture_replay_two_trade_frames.jsonl`
- [x] Coordinated-omission-correct open-loop load generator with HDR histograms
  - Evidence: `bench/results/2026-12-03-summary.md`; scheduled-arrival open-loop harness and HDR distributions, reproducible via `bench/summarize.sh`
- [ ] Real-data characterization: lateness distribution per symbol, duplicate rate, burstiness, hot-symbol skew
  - Blocked: requires representative provider data; live capture is OFF and account/retention permissions are unverified — needs DECISION-P01

### Latency anatomy (Phase 1)
- [x] Timestamps at every stage (exchange, receive, parse, enqueue, produce ack, consume, watermark, emit)
  - Evidence: all 8 stages recorded per event with explicit clock domains (`docs/operations/latency-anatomy.md`); exercised end to end in 6 isolated Linux single-time-namespace runs, 3 legacy + 3 hybrid, 39,600 synthetic trades each (`bench/results/2026-12-05-latency-{legacy,hybrid}-{1,2,3}/`), each passing a lineage audit with zero steady-state watermark-finalized trades missing a receive→emit edge (`docs/operations/evidence/2026-12-05-latency-anatomy.md`). Exchange time is synthetic here and treated as an unbounded source-clock offset
- [x] Stage-by-stage p50/p99/p99.9 breakdown answering "where do the 42 ms go"
  - Evidence: `docs/operations/evidence/2026-12-05-latency-anatomy.md` — pooled steady-state per-stage p50/p99/p99.9 tables (raw-sample pooling, HDR) for legacy and hybrid, 3 isolated runs each, with receive→emit reported separately. Answer: the 42 ms target is not met. Legacy receive→emit is 243 / 655 / 673 ms (p50/p99/p99.9); the median is dominated by event-time policy (consume→watermark 204 ms, 60 s bars with 5 s lateness), and the p99 by watermark→emit (439 ms). Transport is a minor share (produce-ack→consume 20.9 / 53.6 ms). Hybrid is at capacity at 180 trades/s: a ~7 s backlog forms and never drains (root review note in the same file). Charts: `docs/figures/latency-anatomy-{legacy,hybrid}-2026-12-05.svg`. Synthetic load on a shared Docker host
- [x] perf flame graphs + top 3 costs with evidence
  - Evidence: running-pipeline flame graphs `docs/figures/pipeline-{ingestion,aggregator}-2026-12-05.svg`; per-thread CPU and ranked top-3 in `docs/operations/evidence/2026-12-06-throughput-bottleneck.md`. The aggregator app thread used 10.31% of one core at saturation, so the ceiling is serial synchronous I/O on one consumer thread, not CPU. Top 3 by measured spans: (1) hybrid per-record PG checkpoint 1.82/6.12 ms + Kafka txn/offset 1.79/4.58 ms p50/p99; (2) legacy synchronous PG bar txn 0.67/1.64 ms, outbox flush 0.21/0.72 ms, offset commit 0.23/0.66 ms; (3) exact-ledger pre-check in batch modes 0.26/0.64 ms. Trace-off A/B showed tracing does not explain the `clock_gettime` share. Kernel symbols restricted on Docker Desktop

### Ingest
- [ ] Threading model (I/O → parse → produce) with bounded queues, chosen by benchmark
  - Status: partial — bounded ingestion spool/producer queues exist; a complete I/O→parse→produce model selected by comparative benchmark is not evidenced. See `backend/src/market_stream.cpp` and `handoff/ARRAKIS_V2_HANDOFF.md` remaining work 3
- [ ] Queue choice benchmarked (mutex vs lock-free only if contention shown)
  - Status: not started — no mutex-versus-lock-free comparison or measured contention finding is documented; see `handoff/ARRAKIS_V2_HANDOFF.md` remaining work 3
- [ ] simdjson / CPU pinning / arenas each adopted or rejected by benchmark
  - Status: not started — no comparative evidence deciding these options is recorded; see `handoff/ARRAKIS_V2_HANDOFF.md` remaining work 3
- [ ] Backpressure behavior defined, implemented and measured
  - Status: partial — bounded queues/spool and finite retry/error behavior exist, but production capacity and blocking point are not selected by a scale test. See `backend/src/market_stream.cpp` and `handoff/ARRAKIS_V2_HANDOFF.md` remaining work 3

### Kafka
- [ ] Symbol-keyed partitions + hot-symbol mitigation, compared with data
  - Status: partial — symbol-keyed partitioning is implemented; no real-data skew characterization or hot-symbol mitigation comparison. See `backend/src/market_stream.cpp`, `backend/docs/stream-delivery-semantics.md`, and `handoff/ARRAKIS_V2_HANDOFF.md` remaining work 3
- [ ] Batching sweep (linger.ms / batch.size / compression): throughput vs p99 plot and chosen operating point
  - Status: partial — synthetic baseline transport results exist, but the requested parameter sweep, throughput-vs-p99 plot and selected operating point do not. See `bench/results/2026-12-03-summary.md` and `handoff/ARRAKIS_V2_HANDOFF.md` remaining work 3
- [x] Idempotent or transactional producer per the exactly-once DECISION
  - Evidence: `experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1/`, `experiments/results/2026-12-04-hybrid-fault-matrix-smoke-10-v1/`, `experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5/`; opt-in hybrid Kafka transactions plus checkpoint IDs passed bounded audits (14 trials); PostgreSQL is not atomic with Kafka and global exactly-once is not claimed

### Event-time engine (Phase 2)
- [ ] Lateness sweep: completeness vs latency plot; operating point chosen from data
  - Blocked: numeric watermark operating point needs representative disorder/completeness data and a user-selected operating policy point — needs DECISION-P02
- [ ] Fixed vs adaptive per-symbol watermarks compared
  - Status: partial — heuristic watermark direction and implementation exist; no same-input fixed-versus-adaptive comparison or selected numeric operating point. See `DECISIONS.md` D001 and `docs/operations/decision-gates.md`
- [ ] Late-data side output and/or retractions; signal-change rate measured
  - Status: partial — dedicated late-data side output and exact payload audit exist; signal-change rate/impact is unmeasured. See `DECISIONS.md` D002 and `experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5/`
- [x] Dedup: exact set with TTL vs Bloom/cuckoo filter, memory vs false-positive rate measured
  - Evidence (root rerun 2026-12-05): `bench/dedup/` benchmark on the production `RotatingBloomHint` and production-shaped exact TTL maps, deterministic seeds, 20,000 unique IDs, 20% duplicates; exact maps 314.622 bytes/ID (allocator delta); Bloom swept 4–20 bits/ID × 2/4/8 slices. D009 choice: 12 bits/ID, 2 slices = 1.504 bytes/ID class-owned (1.642 allocator delta), 0.55% FPR over 10,000 unseen probes, 0% active-window false negatives, 0 valid-event loss (exact ledger decides). Raw `bench/dedup/results.csv`, figure `docs/figures/dedup-memory-fpr.svg`, note `docs/operations/evidence/2026-12-05-dedup-memory-fpr.md`. Synthetic IDs, native macOS microbenchmark; cuckoo not evaluated

### State and recovery (Phase 3)
- [x] Exactly-once invariant written down precisely
  - Evidence: `formal/README.md` states the scoped hybrid invariant in English and as TLA+ formulas (`formal/HybridCheckpointReplay.tla`: one disposition per checkpointed offset, no occurrence double-counted in PostgreSQL bar state, each committed output ID with exactly its failure-free multiplicity, no stale PG/Kafka commit), and names where PostgreSQL and Kafka are not atomic and how reconciliation closes it; TLC-checked via `formal/run_tlc.sh` (exit 0, 2026-12-05). Bounded hybrid-path property, not global exactly-once
- [x] Checkpointed state (WAL or RocksDB) with chosen fsync policy and measured latency cost of each option
  - Evidence: PostgreSQL WAL checkpoints per D014. Options measured: per-record vs batch 8/32/128 × `synchronous_commit` on/local, per-commit p50/p99/p99.9 (`docs/operations/evidence/2026-12-05-checkpoint-durability.md`), plus finer open-loop sweeps before and after the round-2 fix (`docs/operations/evidence/2026-12-06-throughput-bottleneck.md`). Recovery audits: 8/8 SIGKILL, plus a 20/20 randomized fault batch on the fixed build. **Chosen per D014: batch 32, `synchronous_commit=on` (fsync on).** It was the only option sustaining 270 trades/s in both independent sweeps and had the highest peak (474/s); `local` ≡ `on` without a sync standby; `off` is rejected as unsafe. Per-commit cost at this choice: PG 3.6/14.8 ms, Kafka 1.8/4.6 ms p50/p99. Code default stays per_record; hybrid itself is opt-in
- [x] Recovery produces output identical to a failure-free run
  - Evidence: `experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1/`, `experiments/results/2026-12-04-hybrid-fault-matrix-smoke-10-v1/`, `experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5/`; 14 bounded process-fault trials passed stated DB/C++/read_committed/exact-late audits

### Verification
- [x] Fault-injection harness: kill -9 (incl. mid-checkpoint), broker restart, partition, reconnect storms, clock skew, duplicate floods
  - Evidence: `bench/experiment_hybrid_fault_matrix.sh` (randomized mode, pinned binaries) exercised in the 2026-12-05 campaign (`docs/operations/evidence/2026-12-05-fault-campaign.md`): SIGKILL at all three commit boundaries incl. between PG checkpoint and Kafka transaction (305/361/334 trials), broker restart (500 trials), container network disconnect cycles and `tc netem loss 100%` packet partitions (up to 5 cycles = reconnect storm), clock skew up to 4,000 ms, duplicate floods up to 1,000 deliveries, out-of-order input
- [ ] Invariant checker; thousands of randomized trials; bugs found are documented and fixed
  - Status: partial — invariant checks per trial (PG identity/checkpoint, C++ expected bars, read_committed bar audit, exact late-payload audit, completeness auditor, Beam on 200 sampled trials). Campaign `hybrid-fault-matrix-v2` on one pinned build: 1,000 randomized trials, 998 passed every audit, 2 failed (`docs/operations/evidence/2026-12-05-fault-campaign.md`). Both failures are documented product bugs (`docs/operations/bugs/2026-12-05-kafka-offset-transaction-timeout-after-partition.md`). Fixed 2026-12-05: abortable Kafka transaction errors now abort, rewind and reconcile instead of exiting (root cause confirmed); the stall now fails closed after 30 s without progress (exact root cause not recoverable from saved evidence). Verified: 29/29 native tests, PG integration 1/1, TLC with new `AbortAndRewind` action, each failing seed 10/10 on the fixed build, 100/100 randomized regression (`experiments/results/2026-12-05-recovery-fix-*`). Fixed build pinned (`experiments/results/2026-12-05-recovery-fix-pinned-build/`). Remaining: the 2,000-trial campaign on that build (D013 amendment)
- [x] Apache Beam reference pipeline; differential tests pass with and without faults
  - Evidence (root rerun 2026-12-05, `JAVA_HOME=/opt/homebrew/opt/openjdk@21`, Beam 2.78.0 DirectRunner): `beam_oracle/run_differential.sh` exit 0 (1m and hierarchical 5m MATCH); `beam_oracle/run_fault_differential.sh` exit 0 — 28 recovered fault-trial outputs from saved SIGKILL/broker-restart/chaos/netem artifacts match Beam's failure-free output (bar IDs, OHLCV, late-event set) using a feed-idleness watermark adapter; plus a native duplicate-flood/out-of-order fixture (`beam_oracle/fixtures/fault_bursts.jsonl`). Note: each trial yields 1 bar + 1 late event, so per-trial outputs are small; some older artifacts lack recovered files (listed in `docs/operations/evidence/2026-12-05-beam-differential-faults.md`)
- [x] TLA+ (or PlusCal) model of checkpoint + replay + dedup, model-checked with TLC; findings documented
  - Evidence: `formal/run_tlc.sh` (TLC v1.8.0 pinned by SHA-256, 2 workers, seed 1) reproduced by root 2026-12-05, exit 0: base 34,843 distinct states and out-of-order fixture 61,729 distinct states pass; liveness (`RecoveryProgress`, `Termination`) passes; 5 mutations (no exact IDs, trust negative Bloom, no PG fence, no Kafka fence, duplicate Kafka send) each produce their expected counterexample. Findings and modeling limits (1 partition, 2 instances, bounded crashes/fixtures) in `formal/README.md`
- [ ] Sanitizers (ASan/TSan/UBSan), unit and property tests in CI
  - Status: partial — 10 native CTest unit targets passed locally in this audit; no CI workflow runs these tests (removed 2026-12-12), and sanitizer/property coverage is not established. Command: `ctest --test-dir backend/build/v2-verify --output-on-failure -R '^(arrakis_(capture_recorder|completeness_auditor|finnhub_occurrence|market_core|market_feature|news_nlp|proto_compatibility|stage_trace|streaming|trade_spool)_tests)$'` (10/10 passed)

### Scale (Phase 4)
- [ ] Multi-node run on the 3-node homelab with real replayed data: throughput and tail latency vs node count
  - Blocked: current measurements use shared-host Docker; choose physical 3-node homelab or a different accepted scale target before evidence work — needs DECISION-P04

### Observability and ops (Phase 5)
- [ ] Prometheus metrics: event-time lag, watermark lag, late-event rate, dedup hit rate, checkpoint duration, consumer lag, p99 per stage
  - Status: partial — all seven now implemented with a written contract (`docs/operations/observability-audit-2026-12-04.md`): `arrakis_event_time_lag_seconds`, `arrakis_watermark_lag_seconds`, `arrakis_late_events_total`/`arrakis_market_events_processed_total`, `arrakis_dedup_exact_duplicates_total`/`arrakis_dedup_total`, `arrakis_checkpoint_duration_seconds`, `kafka_consumer_partition_lag_messages`, `arrakis_stage_duration_seconds` (fixed-bucket histograms, `histogram_quantile` p99 panels); unit tests + `promtool check metrics` on rendered output pass. Missing: a scrape from a running pipeline showing all seven populated
- [x] Grafana dashboards checked into the repo
  - Evidence: `backend/grafana/dashboards/market-stream.json` and `backend/grafana/provisioning/`
- [ ] SLOs with error budgets and alerts
  - Status: partial — alert-rule generator exists, but numeric SLOs/error budgets and operational trigger/clear validation are open. See `backend/prometheus-alerts.yml`, `backend/observability/`, `docs/operations/decision-gates.md`
- [x] Runbook + one real postmortem from a bug found in verification
  - Evidence: `backend/docs/local-operations-runbook.md` and `docs/operations/postmortem-phase3-late-reclassification-recovery.md` (verified Kafka offset incident: `docs/kafka-offset-initialization-2026-12-03.md`)

### Deployment and cost
- [ ] Live during market hours with a public read-only dashboard and "not investment advice" disclaimer
  - Blocked: live Finnhub capture is OFF; provider permissions/rate limits and public dashboard scope are undecided — needs DECISION-P01 and DECISION-P05
- [ ] Cost per hour and per million events, broken down by component; dominant cost identified and acted on or justified
  - Status: partial — no reproducible per-hour/per-million component cost breakdown or identified dominant cost is recorded; managed cloud and public deployment choices are open. See `docs/operations/decision-gates.md`
- [ ] (Optional, by DECISION) Pub/Sub + Dataflow comparison: latency, correctness, ops effort, cost
  - Status: partial — local Pub/Sub SDK/emulator framing evidence exists, but no equivalent pipeline/Dataflow latency, correctness, operations or cost comparison. See `docs/operations/evidence/2026-12-04-pubsub-sdk-build.md`
- [ ] (Optional) Public signal API/feed with rate limits; usage reported only as measured
  - Blocked: public API/feed and usage publication require a public launch/scope decision — needs DECISION-P05

### ML honesty (Phase 7)
- [ ] Walk-forward backtest with transaction costs and no look-ahead; Sharpe reported whatever it is
  - Status: partial — native C++ XLK next-close XGBoost run has 36 chronological monthly periods and transaction costs, with negative Sharpe -0.5040; publication timestamps for cached FinBERT features remain unverified, so strict no-look-ahead is not established. See `docs/report/arrakis-streaming-technical-report.md` §9 and `backend/artifacts/v2-xlk-next-close/2026-12-03-v3/`
  - ML evidence update (2026-12-24): C++ v3.1 feature screening has 48 expanding development folds through 2022. The selected 81-feature set has AUC 0.5181 (fold-bootstrap 95% CI for AUC lift vs fold-local base rate [0.0077, 0.0374], unadjusted multiple screens); the 2023 set was AUC 0.5107 with net long/flat Sharpe -0.892 vs equal-weight intraday 1.362. Pooled 11-sector XGBoost scored AUC 0.4851 vs fold-local base rate 0.4948. Across 11 SPY-relative direction models, development AUC ranges 0.4847–0.5195. These results do not support a directional edge. H006's registered capped/full comparison is complete: mean per-sector AUC 0.5033/0.4958, all 11 paired AUC month-block CIs included zero, and costed long/flat strategy averages were poor; see the result note and H006 ledger row. Do not open another 2023 look without a new frozen registration.
  - Data and validation caveats: FNSPID publication timestamps remain unverified; FRED monthly history is not vintage-safe; SEC N-PORT holdings coverage begins in 2019 and mapped holdings are incomplete. No model promotion is justified. H007's 5-session raw-return ranker failed development and costed strategy gates; H008 closed before training because its required schema is missing. H009's volatility-scaled ranker also failed both 5-session development gates (rank IC -0.021658, 95% CI [-0.068343, 0.026000]; top-three excess -0.000181, [-0.001636, 0.001204]); its 2023 holdout was not accessed. Details and checksums: `docs/operations/evidence/2026-12-24-h006-h009-results.md`.
  - Forward-return ranking attempt (H007, 2026-12-24): C++ builder and XGBoost ranker ran 40 expanding development folds (2019-07–2022-10), using an 81-feature market/context-only allowlist. The primary 5-session model mean rank IC was -0.000504 (95% fold CI [-0.041844, 0.040315]); uncosted top-3 excess vs equal weight was -0.000393 ([-0.001535, 0.000715]). A non-overlapping cost-aware top-3 portfolio returned net Sharpe 0.275 (block-bootstrap CI [-0.817, 1.365]), below equal-weight Sharpe 0.420; its mean interval excess vs equal weight was -0.000416 ([-0.002166, 0.001333]). The 20-session ranker had positive point estimates with intervals including zero and was development-only. H007's 2023 holdout was not opened. See `docs/operations/evidence/2026-12-24-forward-return-ranking-development.md`.
  - Volatility regression H008: cutoff guard and fixture built and passed, but the preregistered trainer stopped before fitting because the available v3.1 feature panel lacks its expected legacy schema. No model result or 2023 look; see `docs/operations/evidence/2026-12-24-volatility-regression-development.md`.

### Write-up (Phase 8)
- [ ] README: architecture diagram, latency anatomy, completeness vs latency figure, exactly-once results, "What surprised me," "Limitations," one-command reproduction
  - Status: partial — README includes the architecture diagram, semantics, limitations and reproduction guidance; the requested latency anatomy and completeness-vs-latency figure and an explicit “What surprised me” section are missing. See `README.md`
- [ ] Technical report (8-12 pages) with related work (Dataflow Model, MillWheel, Photon, Kafka transactions, Tail at Scale)
  - Status: draft — per rule 5, Phase 8 numbers wait until producing phases are checked; must be regenerated then. Draft: `docs/report/arrakis-streaming-technical-report.pdf` (rendered/inspected 10 pages per `handoff/ARRAKIS_V2_HANDOFF.md` item 12) and related-work sections in `docs/report/arrakis-streaming-technical-report.md`
- [ ] INTERVIEW.md: 60-second pitch, 5-minute deep dive, top 5 trade-offs with numbers, 2-3 surprises, 25 host Q&As
  - Status: draft — trade-off numbers depend on unchecked phases (rule 5). Draft: `INTERVIEW.md` contains 60-second pitch, five-minute walkthrough, trade-offs/evidence, surprises and 30 likely host questions
- [ ] Resume bullets + host-match form paragraph using only measured numbers
  - Status: draft — final bullets wait for producing phases (rule 5). Draft: `INTERVIEW.md` “Resume bullets and host-match form text” gives measured synthetic/model figures with limitations
- [ ] Public repo polished: clean history, CI badge, license
  - Blocked: publication/history cleanup and license selection require user approval and scope decision; no public CI-green run is evidenced — needs DECISION-P06
- [ ] Every number in README/report/bullets traced to a script, command or figure (audit table in `docs/numbers.md`)
  - Status: partial — key reported figures cite evidence/reproduction, but the required complete audit table `docs/numbers.md` does not exist

## Definition of done
All non-optional boxes are checked with evidence, `docs/numbers.md` audits every published number, and `make all` reproduces every figure from a clean clone.

## Pending DECISIONs

None open. P01–P09 were decided on 2026-12-05 under the user's delegation (no spending; Finnhub free
tier) — see `DECISIONS.md` D007–D015. Decisions unblock work; they are not evidence.

## Next 3 tasks

1. Verification: the 2,000-trial campaign (v3) was stopped by the user on 2026-12-07 partway through batch 05 (artifacts kept under `experiments/results/2026-12-06-fault-campaign-v3-*`, no evidence doc written). The "thousands of randomized trials" item stays partial until a full 2,000-trial run completes.
2. Ingest: opt-in worker mode (`ARRAKIS_HYBRID_WORKERS` 2–6, queue capacity 64, pause/resume backpressure) is implemented and passes native/ASan/TSan tests + TLC; after the campaign frees Docker, rerun the 7 integration targets, then `bench/consumer_concurrency.sh` (workers 1/2/3/6 × per_record/batch 32 + SIGKILL recovery) to choose the threading model by benchmark.
3. Data in: Monday 2026-12-07 Finnhub free-tier capture (scheduled 14:31Z), then real-data characterization feeding the Phase 2 lateness sweep (D008).
