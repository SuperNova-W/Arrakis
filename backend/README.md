# Arrakis market-data platform

This backend implements the market-data streaming path and the experimental news-research path:

```text
Finnhub WebSocket → market-ingestion → Kafka: market.raw.trades
→ bar-aggregator → PostgreSQL → market-api/market-ui

Approved news source → news-ingestion → Kafka: news.raw.articles
→ frozen FinBERT ONNX → point-in-time daily research features
→ per-sector XGBoost artifacts → market-api → frontend research insights
```

Kafka provides raw-trade buffering and replay. The frontend market path uses a dedicated consumer
group and builds bounded, duplicate-safe 1-minute and 5-minute bars in memory. Its commit frontier
holds offsets behind the active five-minute bars so those bars are rebuilt from Kafka after a
restart. The PostgreSQL bar-aggregator similarly holds offsets until finalized bars are persisted;
the feature engine commits aligned inputs only after the derived feature or error event is flushed.
Processing is at least once across these Kafka-to-output boundaries, with deterministic bar IDs and
idempotent PostgreSQL writes; it is not exactly once. PostgreSQL is used for durable bars, news
features, and ML inference data.

The API serves 11 versioned sector ETF XGBoost artifacts using the frozen pooled-output FinBERT
runtime and a fixed named feature schema. These predictions remain experimental and unpromoted; the
latest aligned XLK walk-forward report does not support a directional edge after costs. The API
fails closed when an artifact, checksum, model version, or feature schema does not match. The news
enricher's current local Compose command is still XLK-focused.

## Services

- `market-ingestion`: TLS Finnhub WebSocket client and protobuf Kafka producer.
- `bar-aggregator`: event-time 1-minute aggregation, 5-minute derivation, and PostgreSQL writer.
- `market-api`: Boost.Beast REST/WebSocket gateway with Kafka-backed in-memory market bars;
  PostgreSQL is used only by its ML/news routes.
- `news-ingestion`: approved-source/fixture JSONL normalizer and protobuf Kafka producer; the default Compose command polls Finnhub company news for XLK.
- `news-enricher`: point-in-time XLK filter, FinBERT ONNX inference, PostgreSQL writer, and daily aggregator.

`services/feature_engine/` is also enabled in the local Compose profile. It restores its bounded
rolling history from PostgreSQL, consumes the finalized five-minute bars, and publishes the
versioned streaming feature contract. Its feature-event contract is not consumed by prediction.
Instead, `news-enricher` builds the model's named daily market features from completed PostgreSQL
daily bars plus eligible five-minute bars for the current session, using only data visible by the
configured cutoff. The product replay now removes the fixture date's preloaded XLK and SPY daily
bars and checks that the model's 1-day return features match the current Kafka-derived bars. That
expanded Docker replay still needs to run. The inference service and experimental artifacts also
need a schema-compatible promotion gate.
See [`docs/stream-delivery-semantics.md`](docs/stream-delivery-semantics.md) for its actual delivery
semantics and remaining recovery gaps, and [`docs/local-operations-runbook.md`](docs/local-operations-runbook.md)
for local recovery procedures. The single-host AWS deployment path is in
[`deploy/aws`](deploy/aws/README.md); Terraform is validated and planned, but infrastructure has not
been provisioned.
The older `prediction-service` binary remains in source and tests but
is not part of the current Compose runtime.
- `market-ui`: React/Vite frontend in `../frontend`.

The FinBERT-plus-XGBoost recommendation path consumes those cutoff-scoped market features with
daily news features. The separate incremental feature-engine vector remains outside the model schema.

## Local development

Install native dependencies:

```bash
brew install cmake ninja boost openssl@3 protobuf librdkafka libpq onnxruntime xgboost googletest
```

Build and test:

```bash
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

On GCC or Linux Clang, configure either sanitizer mode and run the focused streaming tests:

```bash
cmake --preset sanitizers -DARRAKIS_SANITIZER=address-undefined
cmake --build --preset sanitizers --target arrakis_streaming_tests feature_engine_tests
ASAN_OPTIONS=halt_on_error=1 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ctest --test-dir build/sanitizers --output-on-failure \
    -R '^(arrakis_streaming_tests|feature_engine_tests)$'

cmake --preset sanitizers -DARRAKIS_SANITIZER=thread
cmake --build --preset sanitizers --target arrakis_streaming_tests feature_engine_tests
TSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir build/sanitizers --output-on-failure \
    -R '^(arrakis_streaming_tests|feature_engine_tests)$'
```

Run the frontend checks:

```bash
cd ../frontend
npm ci
npm run build
npm run lint
```

For deterministic local Kafka/integration tests, replay the checked-in Finnhub JSONL fixture
through the same normalization and protobuf producer path used by live mode:

```bash
KAFKA_BOOTSTRAP_SERVERS=localhost:9092 \
  ./build/debug/market-ingestion \
  --fixture tests/fixtures/finnhub_spy_trades.jsonl
```

Fixture mode does not require `FINNHUB_API_KEY`; live mode subscribes to the configured ETF
universe and does require it.

## Docker Compose

Copy the environment file and set credentials:

```bash
cp .env.example .env
# set FINNHUB_API_KEY for the live Finnhub stream
# replace the local-only POSTGRES_PASSWORD before using any shared environment
# fetch the exact FinBERT files before building; see models/finbert/README.md
docker compose up --build
```

All C++ services use the same backend image. Only `market-api` declares its build, so a full
`docker compose up --build` compiles and exports that image once; `market-ui` builds separately.
To build the two images without starting the stack, run `docker compose build market-api market-ui`.

`docker compose config` and the database/API fallback can start without a private credential file:
Compose uses the explicitly labeled local-development database password from `.env.example` as its
fallback. It is not suitable for a shared or deployed environment. A missing `FINNHUB_API_KEY`
causes only the live ingestion process to remain unavailable; the API can still serve persisted
bars. Set the key in the ignored `.env` file to receive current trades.

The API image includes the XGBoost inference runtime even though the model trainer is disabled in
the container build. The news recommendation routes remain unavailable, without stopping market
REST/WebSocket routes, until a verified `artifacts/xlk_news_xgboost.json` artifact is present and
`ARRAKIS_XLK_NEWS_MODEL_VALIDATED=true` explicitly enables a model that cleared the documented
walk-forward bar. The repository's older baseline artifacts are not substituted because they do not
satisfy the approved FinBERT-plus-XGBoost feature contract.

### Multi-sector portfolio evaluation

Build and run the C++ portfolio evaluator from the backend directory. Supply one held-out predictions
CSV for each ETF. The CSV must include `date`, `label`, and
`calibrated_probability_positive_label` (or use `--probability-source raw` with
`probability_positive_label`). The evaluator verifies each label against that ETF's next-session
open-to-close outcome before calculating any result.

```bash
cmake --build build/debug --target arrakis-research-portfolio-backtest
./build/debug/arrakis-research-portfolio-backtest \
  --predictions XLK=artifacts/xlk_finbert_pooled_open_to_close_36f_2021_2023.json.oos_predictions.csv \
  --predictions XLF=path/to/XLF.oos_predictions.csv \
  --prices-dir data/history \
  --universe config/etf_universe.json \
  --target-name forward_return_1d_open_to_close_up \
  --maximum-sector-positions 11 \
  --maximum-portfolio-exposure 1.0 \
  --maximum-sector-exposure 0.25 \
  --output artifacts/sector-portfolio-backtest.json
```

The evaluator chooses above-threshold signals in probability-descending, symbol-ascending order,
limits the number of positions, and equally weights the selected ETFs within both exposure caps.
The report and daily returns CSV record costs, selected names, exposures, monthly fold dates, and
input SHA-256 hashes. Results remain experimental; the CLI does not promote models or claim a
validated multi-sector strategy.

Local endpoints:

```text
UI:         http://localhost:3000
REST API:   http://localhost:8080
Kafka UI:   http://localhost:8081
Prometheus: http://localhost:9090
Grafana:    http://localhost:3001
PostgreSQL: localhost:5432
```

Set `MARKET_API_HOST_PORT`, `KAFKA_INTERNAL_HOST_PORT`, `KAFKA_EXTERNAL_HOST_PORT`,
`POSTGRES_HOST_PORT`, or `GRAFANA_HOST_PORT` if a default host port is already in use. Set
`GRAFANA_ADMIN_PASSWORD` before exposing Grafana beyond the local machine. If the browser UI origin changes, set
`CORS_ALLOWED_ORIGINS` to that exact origin (for example `http://127.0.0.1:5173`) before starting
the API.

The default news services are continuous: `news-ingestion` polls Finnhub every 15 minutes with a
three-day lookback, and `news-enricher` derives the current US trading date when the fixed replay
window variables are unset. Override `NEWS_POLL_INTERVAL_SECONDS` and
`NEWS_POLL_LOOKBACK_DAYS` in `.env` for another cadence.

The local migration container applies the SQL files in `migrations/` to PostgreSQL. In production,
point `SUPABASE_DB_URL` at the Supabase SSL connection string and apply the same migrations through
the Supabase migration workflow.

## API

```text
GET /health
GET /ready
GET /metrics
GET /api/v1/etfs
GET /api/v1/etfs/{symbol}/latest
GET /api/v1/etfs/{symbol}/bars?interval=1m|5m&from=...&to=...&limit=120
GET /api/v1/etfs/{symbol}/intraday?interval=1m|5m&date=YYYY-MM-DD
GET /api/v1/market/snapshot
WS  /ws/v1/market
GET /api/v1/system/status
GET /api/v1/etfs/XLK/prediction?date=YYYY-MM-DD
GET /api/v1/etfs/XLK/news?date=YYYY-MM-DD
GET /api/v1/etfs/XLK/insights?date=YYYY-MM-DD
GET /api/v1/etfs/XLK/insights?date=YYYY-MM-DD&latest=true
GET /api/v1/etfs/XLK/nlp-features?date=YYYY-MM-DD
```

The legacy `/api/v1/recommendation` endpoint is retired. Predictions use only articles published
by the America/New_York market-close cutoff for the requested trading date.
`latest=true` selects the newest stored document on or before the requested date and returns its
actual research date in the response.
News and insight responses include cited articles and `affected_holdings`. The API matches article
company symbols only against SEC N-PORT holdings filed before that date, reports the filed NAV
weight and supporting article IDs, and marks the mapping partial. Matches are omitted when the
holdings period is over 180 days old. The checked-in holdings history currently ends in 2023, so
present-day requests report stale membership until a newer validated history is installed. The
response also includes `supporting_themes` from the versioned `headline-body-keyword-themes-v1`
taxonomy, with matched terms, cited article IDs, and aggregate sentiment. These are transparent
keyword cues, not model-generated or validated topics.

For a local Kafka fixture run:

```bash
./build/local/news-ingestion --fixture tests/fixtures/xlk_news.jsonl
NEWS_TRADING_DATE=2026-07-28 \
NEWS_PREDICTION_CUTOFF_UNIX_MS=1785268800000 \
NEWS_PREDICTION_CUTOFF_ISO=2026-07-28T20:00:00Z \
ARRAKIS_FINBERT_ONNX_PATH="$PWD/models/finbert/model_with_pooled_embedding.onnx" \
ARRAKIS_FINBERT_VOCAB_PATH="$PWD/models/finbert/vocab.txt" \
./build/local/news-enricher
```

The news fixture requires Kafka and PostgreSQL migrations. It is deterministic synthetic test data,
must not be presented as sourced market news, and does not require live provider credentials.

The Docker-backed product replay exercises market ingestion, aggregation, feature processing, the
news enrichment and prediction path, PostgreSQL persistence, and API reads in a disposable stack
(it requires Docker and the locally downloaded FinBERT runtime files described in
[`models/finbert/README.md`](models/finbert/README.md)):

```bash
ctest --test-dir build/debug -R arrakis_market_news_product_integration --output-on-failure
```

The previous fixture run brought both branches to the C++ API. The current script now removes the
fixture-date XLK/SPY end-of-day rows, then checks that the daily model features use those symbols'
Kafka-derived five-minute bars; it also checks the frontend Vite `/api` proxy. These new assertions
have not been run because Docker Desktop storage is unhealthy. The test still uses a deterministic
Finnhub-format fixture and does not start the production Nginx frontend container or contact live
Finnhub.

## Configuration and semantics

- `config/etf_universe.json` is the authoritative 18-symbol universe.
- All event and database timestamps are UTC.
- The default allowed lateness is 5 seconds.
- The default deduplication window is 15 minutes.
- Missing trading intervals are not synthesized or forward-filled.
- Trades arriving after a bar is finalized are written to the shared dead-letter topic with the
  original bytes and Kafka source position.
- Finalized 1-minute and 5-minute bars are persisted to PostgreSQL and published to
  `market.bars.1m` and `market.bars.5m`, keyed by symbol. The feature engine consumes the 5-minute
  topic and publishes aligned features to `market.features`.
- Active in-memory bars and alignment buckets are reconstructed through Kafka replay after restart.
  Consumers commit only through work already represented by a durable bar or flushed output. A
  failed database or Kafka write stops the service so Compose can restart it from the held offset.
- The feature engine bounds pending alignment buckets. Reaching that bound stops consumption and
  leaves the input offset replayable instead of growing memory without limit.
- The raw Kafka topic retains recent market data for replay; PostgreSQL stores ML/news research data.
