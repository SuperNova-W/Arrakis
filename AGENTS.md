# Arrakis agent guide

C++20 research platform that turns market data and news into sector-ETF research signals
(Bullish / Neutral / Bearish). Educational and portfolio project. **It never places trades.**

This file is authoritative. Read it first, then open only the doc you need.

| Need | Read |
|---|---|
| Where work stopped, open items, prediction-market findings | [docs/handoff.md](docs/handoff.md) |
| Current direction: options on any day, rules and results | [experiments/earnings-straddle/anytime/README.md](experiments/earnings-straddle/anytime/README.md) |
| Earnings straddle bots on 25 stocks, results and how to run | [docs/earnings-straddle-plan.md](docs/earnings-straddle-plan.md) |
| Services, topics, delivery guarantees, configuration | [docs/architecture.md](docs/architecture.md) |
| Deploy, daily job, recovery, backups | [docs/operations.md](docs/operations.md) |
| Data, models, results, closed experiments | [docs/research.md](docs/research.md) |
| Measured performance and fault evidence | [docs/benchmarks.md](docs/benchmarks.md) |
| Why something is the way it is | [DECISIONS.md](DECISIONS.md) |
| Holdout rules and candidate results | [experiments/HOLDOUT_LEDGER.md](experiments/HOLDOUT_LEDGER.md), [experiments/LEADERBOARD.md](experiments/LEADERBOARD.md) |

## Current state (2026-12-29)

- **ETF work is paused.** The current direction is one pretend-money model that picks option, strike, expiry and size on any day. It is research only,
  and nothing beat the market's own prices so far, also not on complete option prices. The 25 earnings straddle bots (`backend/services/straddle_bot`) are built, corrected
  and rehearsed but not scheduled. No model beat trading costs.
- A homelab cron job saves company news every night (private data) for a later sentiment test.
- The backend runs on the homelab with Docker Compose. The public UI is on Vercel and reaches the API through
  Tailscale Funnel, at a permanent address. GitHub Actions and Supabase are no longer used.
- 18 ETFs get predictions: 11 sectors (FinBERT + XGBoost) and 7 context ETFs (market-only XGBoost). They
  refresh about every 5 minutes while the market is open (`run_kind: intraday`, provisional); a weekday
  cron job at 22:30 UTC publishes the final after-close set.
- Every model is experimental. **No tested model has shown a reproducible edge**; AUCs are about 0.5.
- The Finnhub live trade feed (`market-ingestion`) runs on the homelab since 2026-12-25, approved by the
  user. Raw-frame capture to disk (`bench/capture_live.sh`) is still off and needs approval.
- Two factor-study rounds across all 18 ETFs finished on 2026-12-27: no feature group passed. An ex-dividend correction
  helps but is not deployed. Results are in
  [docs/research.md](docs/research.md); rules in
  [experiments/factor-research/PROTOCOL.md](experiments/factor-research/PROTOCOL.md). The earlier prediction-market work is in
  [docs/handoff.md](docs/handoff.md).

## Hard rules

1. No brokerage execution and no real trades.
2. C++20 for application code, including live bots. Shell and SQL for glue. Python is allowed for research in
   `experiments/earnings-straddle/` only (user, 2026-12-27).
   The Java Beam code in `beam_oracle/` is a test oracle only.
3. The ETF news model is frozen FinBERT ONNX plus one XGBoost classifier per sector. The straddle study may compare
   several sentiment and numbers models (user, 2026-12-27). Do not design, train, evaluate or keep Logistic Regression models.
4. Never claim profitability, predictive edge, exactly-once delivery, or a performance number without
   a stored, reproducible artifact. Report negative results.
5. Do not open a sealed holdout without registering the candidate in `experiments/HOLDOUT_LEDGER.md`.
   2023 is already spent for many candidates.
6. Never commit secrets, `.env`, `homelab.env`, FinBERT weights, raw news, or provider captures.
   Finnhub terms prohibit sharing its data or derived results without written approval. This repo is public: put news-based
   findings, even in words, in the git-ignored `docs/handoff.private.md`.
7. No spending on cloud resources without explicit approval.
8. Keep model status honest in data (`model_validated: false`, `prediction_status: experimental`).
   The user does not want warning banners in the UI; use plain language there and hide internal IDs.

## Repository map

| Path | Contents |
|---|---|
| `backend/src/` | Ingestion, news enricher, news prediction service, Kafka wrapper, loaders |
| `backend/services/bar_aggregator/` | Event-time bars, dedup, checkpoints, outbox |
| `backend/services/feature_engine/` | Incremental market features (not consumed by the models) |
| `backend/services/market_api/` | REST/WebSocket API and model inference |
| `backend/services/news_nlp/` | FinBERT, daily aggregation, holdings membership, model runtime |
| `backend/services/straddle_bot/` | Straddle model runtime, decision rule and pretend accounts |
| `backend/services/ml_model/` | Dataset builders, trainers, walk-forward, backtests |
| `backend/libs/`, `backend/include/` | Shared database, serialization, market, capture and streaming code |
| `backend/proto/`, `backend/migrations/`, `backend/config/` | Schemas, SQL migrations, runtime config |
| `backend/deploy/{news_models,market_models,straddle_models}/` | Deployed model artifacts and manifests |
| `backend/deploy/aws/` | Terraform for a single AWS host; validated, never provisioned |
| `backend/scripts/` | Daily job, asset bootstrap, training runners |
| `backend/tests/` | Unit tests, Docker integration tests, fixtures |
| `frontend/` | React/Vite UI, served by nginx |
| `bench/`, `experiments/`, `formal/`, `beam_oracle/` | Benchmarks, research diagnostics, TLA+ models, Beam oracle |
| `cloud/` | Optional Pub/Sub adapter, tested on the local emulator only |

`config/etf_universe.json` is the only source of the 18-symbol universe.

## Build and test

```sh
cd backend
cmake --preset debug && cmake --build --preset debug
ctest --preset debug --output-on-failure      # Docker tests skip when Docker is not running
cd ../frontend && npm ci && npm run lint && npm run build
```

Use a Debug build for tests: some rely on `assert()`, which Release strips. FinBERT tests need the
local weights; see [backend/models/finbert/README.md](backend/models/finbert/README.md).

## Engineering standards

- Small, testable slices. Domain logic stays independent of Kafka, database and network code.
- RAII, clear ownership, bounded queues and memory, explicit errors. Fail closed rather than skip data.
- Warnings are errors on Clang and GCC. Run ASan/UBSan and TSan for streaming changes.
- Commit Kafka offsets only after the matching output is durable. Consumers must tolerate duplicates.
- Protobuf changes must be additive and covered by `proto_compatibility_test.cpp`.
- Migrations are append-only: add a new `V0NN__*.sql`; never edit an applied one.
- Profile before optimizing and keep the benchmark artifact.

## Research standards

- Features use only information available at prediction time. Respect publication cutoffs and the
  `available_from` date of SEC holdings.
- Fit scaling, calibration, selection and thresholds on the training window only.
- Chronological expanding or rolling walk-forward only; never random splits. Purge label overlap.
- Report ML metrics (AUC, balanced accuracy, log loss, calibration) separately from strategy metrics
  (Sharpe, Sortino, CAGR, drawdown, turnover, hit rate, profit factor), after fee, spread and slippage.
- Compare with buy-and-hold, momentum, moving average and equal weight.
- A model artifact records dataset checksum, windows, target, threshold, feature order and hash,
  FinBERT/tokenizer/aggregation versions, and held-out predictions.

## Goal and targets

Finish a reproducible, leakage-safe, fault-tolerant, observable platform that ingests streaming data,
builds point-in-time features, runs FinBERT + XGBoost, and serves cited sector recommendations.

These are **targets, not results**: 1.30 net Sharpe over 28+ out-of-sample periods, 340K+ market
updates/s, 42 ms end-to-end latency, AWS deployment. See
[docs/benchmarks.md](docs/benchmarks.md) and [docs/research.md](docs/research.md) for what is measured.

## Keeping docs useful

One topic, one file. Update the existing doc instead of adding a dated copy. Dated notes belong only
in `docs/operations/evidence/`. Everything removed in the December 2026 cleanup is at the git tag
`pre-cleanup-2026-12-25`.
