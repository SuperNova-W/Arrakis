# Arrakis

Arrakis is a C++20 research platform for market streams and sector ETF signals. It is an educational
project, not an automated trading system. It never sends brokerage orders, and none of its current
results support a claim of predictive edge.

The working tree contains a synthetic end-to-end market/news integration fixture, an event-time
Kafka path, a separate FinBERT-plus-XGBoost daily research path, operational telemetry, and local
reproducibility artifacts. Some recovery work and deployment checks remain open; this README
summarizes verified capabilities and their limits rather than the aspirational completion target.

## Architecture

```mermaid
flowchart LR
    F[Finnhub WebSocket or synthetic fixture] --> I[C++ ingestion and bounded spool]
    I --> K[Kafka raw trades by symbol]
    K --> B[C++ event-time bar aggregation]
    B --> P[(PostgreSQL bars and outbox)]
    P --> KB[Kafka bar events]
    KB --> FE[C++ incremental feature engine]
    FE --> MF[Versioned market.features]

    N[Approved news source or synthetic fixture] --> NK[Kafka raw articles]
    NK --> EN[Point-in-time filter and frozen FinBERT ONNX]
    EN --> DF[Daily news features]
    DB[(PostgreSQL daily market bars and holdings)] --> DJ[Daily market/news join]
    DF --> DJ
    DJ --> X[XGBoost research signal]
    X --> S[(PostgreSQL signal and Kafka output)]
    S --> A[Market API and frontend]
```

The incremental `market.features` stream is a separate product from the daily model's PostgreSQL
market/news join; the model does not consume that incremental feature topic today. The market and
news paths meet in the daily research join. Their many-to-one event lineage is still incomplete.

Kafka uses symbol-keyed events and independent service consumer groups. Legacy boundaries retain
at-least-once behavior. The opt-in hybrid path combines Kafka transactions with PostgreSQL
checkpointed IDs, but PostgreSQL and Kafka are not one atomic transaction and the evidence does not
establish global exactly-once behavior. The current saved hybrid matrix contains 14 process-fault
trials and passed its stated PostgreSQL, C++ bar/checkpoint, read-committed output and exact late-payload
audits; this is bounded evidence, not thousands of trials or a packet-level network-partition test.
See the [hybrid fault matrix](experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1/),
[delivery semantics](backend/docs/stream-delivery-semantics.md), and [Phase 3 postmortem](docs/operations/postmortem-phase3-late-reclassification-recovery.md).

## Verified evidence (2026-12-04)

- The initial synthetic product fixture ran the application binaries on the host with Kafka and
  PostgreSQL in Docker. A second smoke built the pinned backend/frontend images and ran an ARM64
  subset in Docker: synthetic market ingestion, hybrid bar aggregation, feature checkpoints,
  FinBERT news enrichment, XGBoost inference, PostgreSQL persistence, API, and frontend proxy.
  Eighteen aligned five-minute bars and eighteen feature checkpoints persisted; the returned signal
  is experimental and uncalibrated. This is not a full-stack availability or production deployment
  claim. See [initial fixture evidence](docs/operations/evidence/2026-12-03-product-fixture.md),
  [container smoke evidence](docs/operations/evidence/2026-12-04-container-image-smoke.md), and
  [saved container outputs](bench/results/2026-12-04-container-image-smoke/).
- The native C++ XLK experiment used the final `close[t+1] > close[t]` classification target over 36
  monthly test periods and 752 held-out rows. Raw accuracy was 0.5053, ROC AUC 0.4840, log loss
  0.7021. Bounded fold calibration worsened accuracy and log loss. The distinct costed next-open to
  same-close strategy returned -22.28% total with Sharpe -0.504. This negative result does not
  support the aspirational 1.30 Sharpe. See the [run artifacts](backend/artifacts/v2-xlk-next-close/2026-12-03-v3/)
  and [technical report](docs/report/arrakis-streaming-technical-report.md).
- Three scheduled-arrival synthetic Kafka transport runs completed at 99.3–99.8 thousand events/s;
  p99 ranged 8.9–24.2 ms. They do not measure the full market-to-signal path and do not reproduce the
  aspirational 340K updates/s or 42 ms result. Reproduce the [benchmark summary](bench/results/2026-12-03-summary.md).
- The bounded capture-only CLI passed a local trusted TLS WebSocket test with valid and malformed
  frames, output checksum/readback, and a record cap while Kafka was unavailable. Capture is off by
  default, no Finnhub request has been made, and no real capture is stored in this repository. See
  `docs/operations/evidence/2026-12-04-container-image-smoke.md` and handoff Verified evidence item 6.
- The Phase 1 Kafka new-group offset bug was reproduced and fixed; the incident artifact is `docs/kafka-offset-initialization-2026-12-03.md`. The Phase 3 postmortem records its own bounded 10-trial result; the newer hybrid matrix has 14 process-fault trials. These are distinct denominators and are not summed. See the [postmortem](docs/operations/postmortem-phase3-late-reclassification-recovery.md) and [hybrid matrix evidence](experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1/).

The container trace uses separate Linux time namespaces for each service, so cross-container spans
are excluded; no end-to-end latency is claimed. No numeric freshness or correctness SLO has been
selected. The Prometheus rule machinery is configurable; tests use test-only thresholds. No public
CI-green, AWS deployment, or full-stack production result is claimed here.

## Local development

For the native C++ build, dependencies and service details, see the [backend guide](backend/README.md).
For the React application, see [frontend/README.md](frontend/README.md). `make bench` runs an
in-process synthetic harness check; `make bench-kafka` requires a local Kafka broker and runs a
synthetic transport benchmark. Both are distinct from the end-to-end product fixture.

The C++ build and service fixture use local data and synthetic checked-in messages. The live market
capture CLI requires explicit record, byte, total-duration and idle limits, plus locally configured
Finnhub credentials and account permission. Never commit credentials or raw or Finnhub-derived
payloads. The capture path preserves raw malformed frames, writes a checksum, and refuses to
overwrite completed captures. See the [operations runbook](docs/operations/runbook.md).

## Current research result

The approved research model uses frozen FinBERT ONNX article features and per-ETF XGBoost with a
fixed named feature schema. The current XLK next-close run is explicitly experimental and negative.
News publication timestamps still need independent verification; the current news dataset ends in
2023, and verified historical SEC holdings begin in 2019. The UI's experimental score is not claimed
as calibrated confidence or a profitable recommendation.

No Logistic Regression model or artifact is part of the approved news prediction path. The
[technical report](docs/report/arrakis-streaming-technical-report.md) includes target conventions,
per-fold artifact checks, transaction-cost assumptions, operational findings and limitations. The
[interview pack](INTERVIEW.md) contains a concise walkthrough and evidence-backed answers.

## Design and operations references

- [V2 scope and evidence boundaries](docs/arrakis-v2-scope.md)
- [Implementation plan](docs/arrakis-v2-plan.md)
- [Recorded choices](DECISIONS.md)
- [Kafka/SQL delivery semantics](backend/docs/stream-delivery-semantics.md)
- [Operations and recovery runbook](docs/operations/runbook.md)
- [SLO operations and validation](docs/operations/runbook.md), [observability audit](docs/operations/observability-audit-2026-12-04.md), and
  [Grafana dashboard](backend/grafana/dashboards/market-stream.json)
- [Optional Pub/Sub adapter and local emulator](cloud/README.md)
- [Benchmark methodology](bench/README.md)

Publication and history review remain open; see [publication readiness](docs/operations/publication-readiness-2026-12-04.md) and [decision gates](docs/operations/decision-gates.md). The repository does not yet grant a new top-level license. The vendored HDR Histogram license is
included at `bench/vendor/hdr/COPYING.txt`. The frozen FinBERT weights are separately derived from
[ProsusAI/finbert](https://huggingface.co/ProsusAI/finbert), whose model card states CC-BY-NC-SA-4.0
terms; no commercial-use permission or right to redistribute those model artifacts is asserted.
See [FinBERT artifact provenance](backend/models/finbert/README.md).
