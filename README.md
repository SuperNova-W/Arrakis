# Arrakis

A C++20 platform that streams market data and news through Kafka and publishes daily research signals
for 11 sector ETFs, plus 7 context ETFs. Educational project: it never places trades, and no model here
has shown a predictive edge.

```mermaid
flowchart LR
    F[Finnhub trades or fixture] --> I[market-ingestion] --> K[(Kafka)]
    K --> B[bar-aggregator] --> P[(PostgreSQL)]
    B --> K
    K --> FE[feature-engine]
    N[Finnhub news] --> NI[news-ingestion] --> K
    K --> EN[news-enricher: FinBERT + daily features] --> K
    P --> EN
    K --> PR[news-prediction-service: XGBoost] --> P
    P --> A[market-api] --> U[nginx + React UI]
```

## What works

- Event-time bars with deduplication, a transactional outbox, dead-letter and late-trade topics, and
  replay after crashes. Delivery is at least once; an opt-in hybrid mode adds Kafka transactions.
- Point-in-time news features from frozen FinBERT, joined with market features, and one XGBoost model
  per sector.
- A daily job on a homelab that publishes 18 research documents, served by a C++ API and a React UI.
- A fault-injection harness, TLA+ models and an Apache Beam oracle for the aggregation path.

## What the measurements say

| Question | Result |
|---|---|
| Does any model beat chance? | No. Deployed sector models average test AUC ≈ 0.50. |
| Does the strategy make money? | No. The 11-sector portfolio returned −47.8% net over 2021–2023 (Sharpe −1.55). |
| Kafka transport alone | 341–441K events/s in one synthetic July 2026 benchmark |
| Full trade-to-bar path | p50 243 ms, p99 655 ms at 180 trades/s; the 42 ms target is not met |
| Crash recovery | 998 of 1,000 randomized fault trials passed; both failures became bug fixes |

Details: [research](docs/research.md) and [benchmarks](docs/benchmarks.md).

## Run it

```sh
backend/scripts/bootstrap_finbert_assets.sh     # needs the FinBERT files; see backend/models/finbert
cd backend && cp .env.example .env              # set FINNHUB_API_KEY for live news
docker compose up --build                       # UI on http://localhost:3000
```

This base stack starts live ingestion when a key is set. The homelab overlay keeps it off; see
[operations](docs/operations.md).

## Documentation

- [AGENTS.md](AGENTS.md): rules, repository map, build and test commands
- [docs/architecture.md](docs/architecture.md): services, topics, API, guarantees
- [docs/operations.md](docs/operations.md): deployment, daily job, recovery
- [docs/research.md](docs/research.md): data, models, results
- [docs/benchmarks.md](docs/benchmarks.md): performance and fault evidence
- [DECISIONS.md](DECISIONS.md): design choices and reasons
- [INTERVIEW.md](INTERVIEW.md) and the [technical report](docs/report/arrakis-streaming-technical-report.md)
  (snapshot from 2026-12-04)

## Licensing

No repository license has been added yet. FinBERT weights are CC-BY-NC-SA-4.0, FNSPID terms are
unclear, and Finnhub data and derived results may not be shared without written approval. Do not
publish data, weights or captures from this project.
