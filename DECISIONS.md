# Arrakis v2 decisions

Yash selected the following directions on 2026-12-03. This records user-selected directions as of 2026-12-03. Implementation and verification status is
updated separately in `handoff/ARRAKIS_V2_HANDOFF.md`; selection alone is not evidence of benefit.

## D001 — Watermark operating policy (accepted direction)

- Context: v1 uses a fixed per-symbol event-time allowance; a permitted real capture and
  completeness/latency sweep are needed before selecting an operating point.
- Options: fixed allowance (auditable, insensitive to drift); per-symbol observed percentile
  (adaptive, needs cold-start/drift protection); feed/idleness heuristic (flexible, more assumptions).
- Recommendation: fixed baseline first, then evaluate alternatives on identical input.
- Choice: **heuristic watermark**, selected by Yash. Exact heuristic and parameters remain open.
- Why: user preference for the heuristic direction; no measured advantage is claimed yet.
- What would change my mind: measured per-symbol disorder/drift where adaptation materially
  improves completeness at the same latency without unbounded state or idle-symbol regressions.

## D002 — Finalized-window late data (accepted direction)

- Context at selection time: the prior aggregator dead-lettered finalized-window late events with Kafka source metadata.
- Options: dedicated side output (retains evidence, immutable primary results); versioned
  retractions/updates (corrects results, adds downstream state); explicit counted drops
  (simple, loses recoverable input).
- Recommendation: dedicated side output first, measuring frequency and signal impact.
- Choice: **dedicated late-data side output**, selected by Yash; implemented as an additive side-output path; broader stateful broker acceptance and failure comparisons remain open (see `handoff/ARRAKIS_V2_HANDOFF.md`, remaining work item 3).
- Why: retains late events for evidence and reprocessing without requiring signal retractions.
  This is the stated option's rationale, not an additional user-supplied justification.
- What would change my mind: frequent material signal corrections with verified versioned sinks.

## D003 — Dedup structure (accepted direction; corrected selection)

- Context: current per-symbol exact IDs have event-time retention and a fail-closed capacity bound.
- Options: exact TTL IDs (no in-window false positives, memory cost); Bloom/cuckoo filter
  (smaller, valid-event suppression risk); exact IDs plus probabilistic prefilter
  (exact decisions, extra complexity).
- Recommendation: exact baseline; measure bytes/ID, TTL-boundary behavior and false positives
  before considering an alternative.
- Choice: **Bloom/cuckoo filters**, explicitly corrected by Yash after initially selecting exact TTL.
  In the implemented hybrid path, Bloom is an optional bounded-RAM hint ahead of exact PostgreSQL ID/digest verification on every delivery. Filter-only suppression is diagnostic only. Filter parameters, sizing and any acceptable valid-event loss budget remain open decisions; no loss budget is authorized. See `handoff/ARRAKIS_V2_HANDOFF.md`, Accepted choices and Verified evidence.
- Why: Yash explicitly wants lower memory use. No memory savings or accuracy measurements exist yet.
  The exact implementation remains available as the differential experiment reference.
- What would change my mind: demonstrated memory pressure plus an explicitly accepted correctness
  budget; reconsider probabilistic suppression if it violates the agreed correctness invariant.
  False positives must be reported as valid-event suppression, not counted as true duplicates.

## D004 — Recovery boundary (accepted)

- Context: current path combines local spool, PostgreSQL outbox/recovery and explicit Kafka offsets,
  but an end-to-end invariant under failures is not yet implemented. Kafka transactions cannot make a
  PostgreSQL commit atomic.
- Options: Kafka transactions only (atomic Kafka read-process-write, but state outside Kafka remains
  a separate durability boundary); checkpointed record IDs with idempotent sinks (simple replay and
  DB reconciliation, but Kafka output/offset boundary remains at-least-once); hybrid Kafka
  transactions plus checkpointed IDs (covers Kafka-only steps transactionally and reconciles
  external state by identity).
- Recommendation: hybrid, with each cross-system boundary documented and tested independently.
- Choice: **Hybrid transactions + checkpointed IDs**, selected by Yash.
- Why: records the selected mechanism; the recommendation rationale is not an additional user-supplied
  justification. This does not assert atomicity across Kafka and PostgreSQL.
- What would change my mind: measured operational complexity or recovery gaps not covered by the
  declared invariant, plus an alternative that demonstrates the same failure-free/recovered outputs.

## D005 — Checkpoint storage (accepted)

- Context: durable event-ID/checkpoint state must be coordinated with existing PostgreSQL bar/outbox
  transactions and bounded replay. No RocksDB or custom WAL is currently part of the path.
- Options: PostgreSQL checkpoint transactions (shared durability/transaction boundary and simpler
  reconciliation; adds database writes/state load); RocksDB (local low-latency state; introduces a
  second recovery/backup/ownership system); custom WAL (tailored format; largest implementation and
  fsync/recovery burden).
- Recommendation: PostgreSQL checkpoint transactions to align with current durable bar/outbox state.
- Choice: **Existing PostgreSQL checkpoint transactions**, selected by Yash.
- Why: records the selected storage direction; this rationale is not a separate user-provided reason.
- What would change my mind: measured PostgreSQL throughput or recovery limitations that violate the
  selected correctness/latency requirements, and a tested alternative with simpler recovery evidence.

## D006 — Checkpoint cadence (accepted baseline)

- Context: a watermark/high-event-time value persisted without its associated dedup IDs, active
  windows, finalized outputs and source commit intent can make replay classify an uncommitted
  contribution as irrecoverably late. The transaction must checkpoint a coherent recovery state.
- Options: per-record PostgreSQL snapshot transaction (small replay tail and simple boundary, more
  writes); bounded batch checkpoint (fewer writes, larger replay interval and more recovery logic);
  implement both and benchmark before selecting an operating point.
- Recommendation: per-record coherent snapshot first as the correctness baseline, then measure the
  write/recovery cost before considering batching.
- Choice: **Per-record checkpoint baseline**, selected by Yash.
- Why: this records the selected cadence; the recommendation rationale is not an additional
  user-supplied justification. A maximum-event-time-only row is explicitly insufficient.
- What would change my mind: measured PostgreSQL write overhead that violates requirements, plus a
  bounded-batch implementation that reconstructs identical bars, IDs, watermark and output intent
  under the same recorded fault trials.

## Upcoming gates

Physical durability behavior, threading/queue changes, checkpoint batching, skew mitigation,
production backpressure and optional managed Cloud execution remain separate decisions. The
per-record choice is a coherent transaction baseline, not a claim of one physical fsync per record. The accepted hybrid
must use Kafka transactions only for the Kafka read/process/write boundary, plus PostgreSQL
checkpoint/outbox reconciliation; never describe those two systems as one atomic transaction.
Probabilistic dedup is authorized only as a RAM prefilter before durable exact-ID verification; the
filter-only valid-event loss budget remains unselected. No Cloud run or expenditure is authorized.
The Beam reference oracle is implemented in Java, an allowed external reference language; this is
an implementation choice rather than an extra user decision. Application/research implementation
remains C++20.


## 2026-12-05 decisions (P01–P09)

On 2026-12-05 Yash delegated the open checklist decisions to the root agent ("make the proper
decisions yourself"), with two explicit constraints: **spend no money**, and **Finnhub is used on
the free tier**. Choices below were made by the root agent under that delegation; each still needs
measured evidence before any related checklist item is checked.

### D007 (P01) — Live Finnhub capture: AUTHORIZED, free tier, private
- Capture the real Finnhub WebSocket trade stream with the existing C++ recorder, on the user's
  free-tier key, during US market hours only, one WebSocket connection, symbols limited to the
  configured ETF universe (within the free-tier symbol cap), with reconnect backoff that respects
  free-tier rate limits. Key stays in `backend/.env`, never logged or committed.
- Captures are private research data: stored locally (gitignored), never redistributed or published.
- Replaces the earlier "live capture OFF" instruction for capture/replay/characterization work.

### D008 (P02) — Watermark operating point: chosen by rule from replayed real data
- Run the lateness sweep on replayed real captures. Select the smallest lateness bound (fixed) or
  heuristic parameter set that achieves **≥ 99.9% event completeness** per symbol-day on held-out
  capture days; tie-break on lower emit p99. Fixed and heuristic (D001) are compared on identical input;
  the heuristic stays the default only if it meets the target with no worse p99.

### D009 (P03) — Bloom loss budget: ZERO valid-event loss
- Bloom/cuckoo remains a RAM hint in front of exact durable verification (current `bloom_exact`).
  Filter-only suppression is rejected. Size the hint for **≤ 1% false-positive rate** (cost is an
  extra exact lookup, never a dropped event); measure memory vs FPR against the exact TTL set.

### D010 (P04) — Scale target: logical 3-node on Docker, labelled as such
- No physical homelab is available to the agent. Phase 4 runs as a logical 1→2→3-node scale test on
  Docker (CPU/memory-capped containers per node) with replayed real captures. It must be labelled
  "logical nodes on one host" everywhere and never described as physical HA. The checklist item keeps
  its wording; the evidence note will state this substitution.

### D011 (P05) — Public dashboard / API: $0 only, no raw-data redistribution
- Hard cost ceiling **$0**: no paid cloud, no payment method on any account. AWS deployment stays
  dry-run only.
- A public read-only dashboard may show only pipeline operational metrics (throughput, latency,
  lag, error rates) with the "not investment advice" disclaimer. Finnhub's terms
  (https://finnhub.io/terms-of-service, read 2026-12-05) restrict plans to personal use and prohibit
  sharing data **or derived results** without written approval, so no prices, bars, signals or
  research labels computed from Finnhub data are published. Public figures about market data come
  only from non-Finnhub or synthetic inputs, or wait for written approval. Hosting must be a free tier needing no payment method; if that needs an account
  the user must create, the item waits on that account. Optional public API: same rules.
- Cost item: report measured local resource usage and $0 cloud spend, plus an estimated
  per-hour/per-million-event cost from public price sheets clearly labelled as an estimate.

### D012 (P06) — Public release: MIT code license, fresh sanitized export, no history rewrite
- Code is licensed **MIT**; data, model weights (FinBERT is CC-BY-NC-SA-4.0) and FNSPID/SEC-derived
  files are excluded and fetched by scripts instead.
- Local `master` history is never rewritten. "Clean history" is produced by a new sanitized export
  repository. Publication happens only at the end, after `docs/numbers.md` and the publication-readiness
  review are clean; the CI badge is added only after an observed green GitHub Actions run (free tier).

### D013 (P07) — Fault-trial budget: 1,000 trials in batches of 100
- Authorized after the 2026-12-05 chaos batch passes: 10 batches of 100 randomized trials (~45 min
  each at the observed rate), run when the host is otherwise idle, each in a new artifact directory.
  Counts are reported per batch and summed only across batches that used the same harness version.
- Amendment (2026-12-05, root agent): the 1,000-trial campaign found 2 product bugs. 1,000 is not
  "thousands", so after the fixes land, run **2,000 randomized trials (20 batches of 100) on one
  pinned fixed build**; only that run is used to check the "thousands of randomized trials" item.
  Still $0 (local Docker only).

### D014 (P08) — Checkpoint item: keep D005 PostgreSQL; satisfy it by measuring durability options
- PostgreSQL is itself a WAL-backed store; adding RocksDB or a custom WAL would add a second recovery
  system (rejected in D005). The checklist wording is kept; it is satisfied by measuring the latency
  cost of the PostgreSQL durability options: `synchronous_commit` on vs off, `commit_delay`, and
  per-record (D006) vs bounded-batch checkpointing, with recovery identity re-verified for any
  option chosen. Chosen policy: the cheapest option that keeps recovery identical under the fault matrix.
- Outcome (2026-12-06, by the rule above): **hybrid batch 32 with `synchronous_commit=on`**. Evidence:
  `docs/operations/evidence/2026-12-05-checkpoint-durability.md` and
  `docs/operations/evidence/2026-12-06-throughput-bottleneck.md`. `local` behaves the same as `on` without
  a sync standby; `off` is rejected because Kafka could get ahead of a lost checkpoint. Per-record stays
  the code default; this is the recommended hybrid operating configuration. The throughput ceiling
  (~270 sustainable / ~474 peak trades/s) comes from serial synchronous I/O on one consumer thread,
  to be addressed by the consumer threading work, not by the durability setting.

### D015 (P09) — SLOs and tuning winners: derived from measurements by rule
- Operating points (Kafka batching, queues, threads) are chosen as the highest sustained throughput
  whose end-to-end p99 stays within 1.5× the unloaded baseline p99, on the same harness.
- SLOs are set after the first real-data run: bar emit latency p99 ≤ 2× measured p99 and completeness
  ≥ 99.9% (D008), each with a 30-day error budget and burn-rate alerts. Numbers are written in once
  measured, never before.

## D016 — Full FNSPID comparison baseline (2026-12-23)

- Choice: abandon exact parity with the legacy pinned `sector_training/*.csv` datasets as a gate.
- Why: the legacy manifests omit selected sample hashes, ordering key, and index formula; the
  available corpus differs from the documented one; and XLK's legacy `holding_sentiment` and
  `entity_weighted_sentiment` equal `average_sentiment` on all 743 news days, showing the holding
  weights were not applied.
- New baseline: use the reproducible per-sector sample policy, selected occurrence associations,
  and point-in-time SEC holding weights in the new C++ builder. Compare capped and uncapped panels
  built by that same implementation on identical 2023 test rows. This is a research baseline, not
  evidence of predictive edge.

## D017 — Cross-sectional return ranking before direction promotion (2026-12-24)

- Choice: prioritize a development-only cross-sectional ranking experiment over another isolated
  next-close classifier sweep. Rank sector ETFs by a predeclared forward-return horizon and score
  within-date rank IC/Spearman, top-k return, turnover and cost-aware portfolio metrics. Keep the
  next-close direction probability as a separate secondary output.
- Holdout rule: all target, objective, feature and rebalance choices must be made with data through
  2022. The 2023 holdout is opened only after a frozen candidate and full protocol are added to
  `experiments/HOLDOUT_LEDGER.md`.
- Why: the best current selection AUC point estimates are weak, deployed direction models are near
  chance, and the 2023 long/flat strategy lost to equal-weight. The suggested multi-week
  cross-sectional question better matches the strongest observed momentum features and avoids
  treating a noisy next-session binary label as a portfolio-ranking objective.
- Status: implementation/evaluation pending. The current `train_xgboost_ranker.cpp` ranks binary
  next-close labels, not forward-return magnitude, and its output metrics are insufficient for a
  promotion decision. It must not be treated as evidence for this choice.
- What would change my mind: a frozen multi-week ranker that fails to improve development-period
  rank IC and net top-k portfolio outcomes over equal-weight, momentum and moving-average baselines,
  or a better leakage-safe objective established on the same pre-2023 folds.

## D018 — No promotion after the 2026-12-24 ranking development run

- Choice: keep deployed experimental models unchanged and do not open H007's 2023 holdout. The
  5-session ranker missed the development gate and its costed top-three portfolio trailed
  equal-weight with an interval spanning zero. Treat the positive 20-session point estimate as
  exploratory because its fold and strategy intervals include zero.
- Volatility follow-up: close H008 without training because the preregistered input schema was not
  available in the v3.1 feature panel. A future run needs a separately preregistered input adapter
  and complete date coverage.
- Evidence: `docs/operations/evidence/2026-12-24-forward-return-ranking-development.md`,
  `docs/operations/evidence/2026-12-24-volatility-regression-development.md`, and
  `experiments/HOLDOUT_LEDGER.md`.

## D019 — No promotion after H006 and H009 results (2026-12-24)

- Choice: keep the deployed experimental models unchanged. H006's full-coverage news comparison
  found no consistent improvement over the capped panel; its eleven per-sector comparisons were
  not multiplicity-adjusted, and its costed long/flat results were weak. H009 failed both
  pre-registered 5-session development gates. Do not open another H009 2023 holdout.
- Evidence: `docs/operations/evidence/2026-12-24-h006-h009-results.md`, H006 artifacts under
  `backend/artifacts/finbert-full-run-20261224T021753Z/comparison/`, H009 run manifest under
  `backend/artifacts/risk-adjusted-ranker-20261224/`, and `experiments/HOLDOUT_LEDGER.md`.
- Caveats: FNSPID publication-time availability is still unverified. H006's 2023 look is spent;
  H009 did not access 2023. Neither result supports a profitability claim.
