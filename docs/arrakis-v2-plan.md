# Arrakis v2 implementation plan and evidence boundaries

The detailed whole-upgrade file/component audit and acceptance backlog is maintained in
[`arrakis-v2-scope.md`](arrakis-v2-scope.md).

## Repository audit

The checked-out tree already contains C++20 Boost.Beast ingestion with a local durable trade
spool, symbol-keyed Kafka transport, per-symbol event-time bar aggregation, exact retained-ID
caches, PostgreSQL transactional outbox/recovery, aligned market features, frozen FinBERT ONNX
features, XGBoost research inference, a REST/WebSocket gateway and React frontend. Existing
Docker Compose, Prometheus/Grafana assets and broker-backed recovery tests are substantive.
The older AGENTS.md status paragraph describing a notebook-only repository is stale.

The saved benchmark at `backend/benchmarks/results/kafka-local-2026-07-29.json` is **synthetic
Kafka transport**. Its throughput and latency exclude source WebSocket receive, PostgreSQL,
bar maturation, feature generation, FinBERT, inference and API delivery. It cannot establish
full-path latency, real market capacity, or crash correctness. The original harness also hides
load-generator stalls and can abort on a producer/warmup error with a joinable consumer thread.

`backend/docs/sector-portfolio-walk-forward-2026-11-07.md` and its linked artifacts explicitly
reject the aspirational positive Sharpe claim. Publication-time and sample-period limitations
remain. This project is a research/testbed platform, never an execution or profitability claim.
No Logistic Regression model work is part of v2.

## Eight phases

1. **Baseline and latency anatomy:** reproduce the legacy transport workload; retain its scope;
   add absolute scheduled arrivals, HDR distributions, causal timestamps and a Linux perf profile.
   Do not retrospectively allocate a historical percentile among newly measured stages.
2. **Real data and watermarks:** check provider terms and account entitlement, keep captures local,
   preserve receive timing/disorder on replay, characterize lateness/skew and sweep completeness
   against latency. Implement the selected heuristic direction and dedicated late side output.
   Compare selected Bloom/cuckoo memory/accuracy against an exact reference before choosing sizing.
3. **Failure correctness:** select recovery/state/fsync mechanisms, define input/output identities
   and retention boundaries, inject crashes/partitions/restarts, compare failure-free/recovered
   outputs and a Beam oracle. Application logic remains C++; select the separate oracle language.
4. **Performance and scale:** profile before changing threading, allocation or queues; benchmark
   batching/compression, skew mitigation and bounded backpressure; then test the homelab.
5. **SLOs and operations:** define measured freshness/correctness denominators, budgets and alerts;
   extend existing dashboards/runbook; write a postmortem from an actual verified failure.
6. **Optional Cloud comparison:** decide whether to run; estimate each run and request explicit
   spending approval. No cloud resource or paid run is created by Phase 1 work.
7. **Model honesty:** reproduce chronological, costed FinBERT/XGBoost experiments with point-in-time
   data and held-out predictions; retain negative/inconclusive results and use current evidence.
8. **Write-up and interview pack:** compile the report, figures, interview answers and resume
   statements from linked executable evidence; never fill gaps with aspirational metrics.

## Accepted directions and next gates

See `DECISIONS.md`: heuristic watermark; dedicated late-data output; **Bloom/cuckoo dedup**
(the latter is Yash's corrected choice). Specific heuristic, filter family, expiration, memory
budget and false-positive acceptance remain to be selected from experiments. A probabilistic
false positive can suppress a valid event, so lower memory is not automatically compatible
with the every-input-exactly-once invariant. That interaction must be resolved explicitly.
No later mechanism/operating-point decisions have been made on Yash's behalf.

## Source and data restrictions

Reviewed the current [Finnhub terms](https://finnhub.io/terms-of-service) on 2026-12-03:
they restrict sharing data **and derived results** without written approval and require deleting
subscription data when the subscription ends. They state an overall API call limit in addition
to plan limits; this is not a WebSocket subscription entitlement. The
[WebSocket](https://finnhub.io/docs/api/websocket-trades) and
[rate-limit](https://finnhub.io/docs/api/rate-limit) docs were reachable but their JavaScript
content was not extractable during this check. Account-specific symbol/connection limits remain
unverified; do not begin live capture until they are confirmed. Do not publish real raw captures
or derived real-data artifacts without checking permission. `/captures/` is ignored by Git.
Phase 1 runs use generated input and make no Finnhub requests.
