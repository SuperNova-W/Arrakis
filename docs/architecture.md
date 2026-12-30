# Architecture

How data moves through Arrakis, what each service guarantees, and how to configure it. Reasons for the
choices are in [DECISIONS.md](../DECISIONS.md); measurements are in [benchmarks.md](benchmarks.md).

## Services

| Service | Input → output | Notes |
|---|---|---|
| `market-ingestion` | Finnhub WebSocket or JSONL fixture → `market.raw.trades` | Writes to a bounded local spool before Kafka. Also has a capture-only mode. |
| `bar-aggregator` | `market.raw.trades` → PostgreSQL, `market.bars.1m`, `market.bars.5m`, `market.late.trades` | Event-time 1-minute bars, derived 5-minute bars |
| `feature-engine` | `market.bars.5m` → `market.features`, `market.feature.errors` | Incremental features. **No model consumes them.** |
| `news-ingestion` | Finnhub company news or JSONL → `news.raw.articles` | `--finnhub-poll SYMBOLS` runs all day; `--finnhub-once SYMBOLS` for the daily job |
| `news-enricher` | `news.raw.articles` + PostgreSQL bars → `news.enriched.features`, `news.daily.features` | FinBERT scoring and the daily feature vector. `NEWS_ENRICHER_REFRESH_SECONDS` > 0 also publishes during the session |
| `news-prediction-service` | `news.daily.features` → PostgreSQL `research_signals`, `research.signals` | One XGBoost model per sector ETF |
| `market-api` | PostgreSQL, Kafka trades → REST, WebSocket | Also runs the market-only models |
| `daily-bar-loader` | Daily history CSV → PostgreSQL | One-shot; exits after loading |
| `market-ui` | `market-api` → browser | nginx + React |

PostgreSQL migrations run from `backend/migrations/` (V001–V018) in a one-shot container.
`kafka-ui`, `prometheus` and `grafana` are optional.

## Topics

Six partitions, replication factor one, keyed by symbol. A symbol is ordered within its partition.

`market.raw.trades` (72-hour retention), `market.bars.1m`, `market.bars.5m`, `market.late.trades`,
`market.features`, `market.feature.errors`, `news.raw.articles`, `news.enriched.features`,
`news.daily.features`, `research.signals`, `dead-letter.events`.

Schemas are Protobuf package `market.events.v1` in `backend/proto/`. There is no Schema Registry;
wire-level compatibility is covered by `backend/tests/proto_compatibility_test.cpp`.

## Delivery guarantee

**At least once. Never describe it as exactly once.** PostgreSQL and Kafka cannot commit atomically
together in either mode.

### Legacy mode (default)

1. Offsets stay uncommitted while a trade contributes to an unfinished bar.
2. At the watermark, bars, constituent trade IDs and serialized output rows (the outbox) are written in
   one PostgreSQL transaction.
3. The outbox is published to Kafka and flushed, then marked published.
4. Source offsets are committed synchronously.

A crash between steps can publish an output twice but does not lose it. Pending outbox rows are
published before new input is read after a restart.

### Hybrid mode (`ARRAKIS_BAR_AGGREGATION_MODE=hybrid`)

1. A PostgreSQL transaction checkpoints event IDs and digests, active bar state and output intent.
2. A Kafka transaction publishes the outputs and commits the source offsets.

`read_committed` consumers see each Kafka transaction once. After a crash between 1 and 2, the
checkpoint is reconciled by record identity.

| Setting | Values | Default / recommendation |
|---|---|---|
| `ARRAKIS_HYBRID_CHECKPOINT_MODE` | `per_record`, `batch` | Code default `per_record`; use `batch` |
| `ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS`, `_MAX_DELAY_MS` | batch bounds | 32 records recommended |
| `ARRAKIS_HYBRID_WORKERS` | 1–6 | 1 |
| `ARRAKIS_HYBRID_WORKER_QUEUE_CAPACITY` | per-worker queue bound | 64 |
| `ARRAKIS_HYBRID_DEDUP_MODE` | `exact_ram`, `bloom_exact` | Default `exact_ram`. PostgreSQL's exact ledger always decides |
| `ARRAKIS_PG_SYNCHRONOUS_COMMIT` | `on`, `local`, … | `on`; `off` is rejected because Kafka could get ahead of a lost checkpoint |

The Bloom filter is a memory hint only; it can never drop an event by itself.

## Failure behavior

- **Late trades.** Default allowed lateness is 5 seconds and the dedup window is 15 minutes. A trade
  behind a finalized bar goes to `market.late.trades` with its
  original bytes and coordinates. Finalized bars are never rewritten.
- **Malformed input** goes to `dead-letter.events` or `market.feature.errors` with the raw payload.
  Its offset is committed only after the error event is flushed.
- **Bounded state.** Trade-ID caches (1,000,000), feature IDs (200,000 stored, 100,000 in flight) and
  producer queues have caps. Reaching one stops the service before it commits the input.
- **Producer.** `acks=all`, idempotent, Zstandard. On a full queue it retries for 30 seconds, then fails.
- **Database.** Bounded retries, 10-second operation deadline, then the service stops with offsets uncommitted.
- **Expired offsets.** `auto.offset.reset=error`. If retention removed a committed offset, the consumer
  stops instead of skipping data. See [operations.md](operations.md#expired-kafka-offsets).
- **Provider gaps.** The spool protects frames already received. Finnhub offers no replayable offset, so a
  WebSocket outage can lose trades.
- **Fail-closed inference.** A model with a wrong checksum, schema hash, or FinBERT/tokenizer version is not served.

Single broker, replication factor one: losing the Kafka volume loses the data in it.

## News and model path

1. Normalize the article, hash it, store it with publication and retrieval times.
2. Score `title + summary` with frozen FinBERT (ONNX Runtime): three sentiment probabilities and a
   pooled embedding.
3. At the New York 16:00 cutoff, or on each intraday refresh, aggregate the day's visible articles with market features from
   stored daily and current-session bars into a named, versioned 36-column vector.
4. Run the sector's XGBoost model and store a cited document in `research_signals`.

Holdings membership for live articles is limited because the SEC data in the repo ends 2023-09-30. See
[research.md](research.md#data).

## API

| Route | Returns |
|---|---|
| `GET /health`, `/ready`, `/metrics` | Liveness, readiness, Prometheus metrics |
| `GET /api/v1/system/status` | Service and data status |
| `GET /api/v1/etfs` | Configured ETFs |
| `GET /api/v1/market/snapshot` | Latest market values |
| `GET /api/v1/etfs/{symbol}/latest` | Latest bar |
| `GET /api/v1/etfs/{symbol}/bars` or `/intraday` | Bars; query `interval`, `from`, `to`, `date`, `limit` |
| `GET /api/v1/etfs/{symbol}/prediction?date=YYYY-MM-DD` | Prediction; `latest=true` for the most recent on or before the date, `model=market` for the market-only model |
| `GET /api/v1/etfs/{symbol}/{insights,news,nlp-features}?date=YYYY-MM-DD` | Research document, cited articles, feature values |
| `WS /ws/v1/market` | Live bar updates |

`/api/v1/recommendation` is retired and returns 410.

## Configuration

- Files: `backend/config/{ingestion,bar_aggregator,feature_engine,etf_universe}.json`.
- Environment: [`backend/.env.example`](../backend/.env.example) and the Compose files are the source for
  defaults. `DATABASE_URL` is the only database setting.
- Diagnostic stage tracing is off unless `ARRAKIS_STAGE_TRACE` names a new file. It slows the service.
- `ARRAKIS_TEST_*` failpoints exist only in builds with `BUILD_TESTING=ON`.

## Verification

- [`formal/`](../formal/README.md): TLA+ models of the recovery protocol.
- [`beam_oracle/`](../beam_oracle/README.md): Apache Beam as an independent check of bar output.
- [`bench/experiment_hybrid_fault_matrix.md`](../bench/experiment_hybrid_fault_matrix.md): fault injection.
- `backend/tests/*_integration.sh`: Kafka and PostgreSQL crash, outage, rebalance and replay tests.
