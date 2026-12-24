# Local product fixture evidence — 2026-12-03

## Result

`backend/tests/market_news_product_integration.sh` completed with its explicit PASS line. The fixture streamed synthetic Finnhub-format trades through market ingestion, Kafka, five-minute aggregation, aligned incremental features and PostgreSQL. It then enriched a synthetic news article with frozen FinBERT ONNX, created the XLK XGBoost research signal, persisted it, and checked the market API plus the Vite frontend proxy. The script verified that the daily model features reflected the XLK and SPY closes produced by the same Kafka fixture, and that the returned research signal retained its source article citation.

The run used Kafka and PostgreSQL in an isolated Docker Compose project. C++ service processes and the Vite dev server ran on the host. This was not a complete application-image build, a production deployment, a real Finnhub capture, or a performance measurement. The signal was explicitly marked experimental and confidence uncalibrated.

## Reproduction

From the repository root, build the required host targets with ML runtime/API enabled:

```sh
cmake -S backend -B backend/build/v2-late \
  -DARRAKIS_BUILD_MARKET_API=ON \
  -DARRAKIS_BUILD_ML_RUNTIME=ON \
  -DARRAKIS_BUILD_PREDICTION_SERVICE=ON \
  -DARRAKIS_BUILD_NEWS_PREDICTION_SERVICE=ON \
  -DBUILD_TESTING=ON
cmake --build backend/build/v2-late --target \
  market-ingestion bar-aggregator feature-engine daily-bar-loader \
  news-ingestion news-enricher news-prediction-service market-api --parallel 2
ARRAKIS_KEEP_PRODUCT_E2E_LOGS=1 bash backend/tests/market_news_product_integration.sh \
  "$PWD/backend/build/v2-late/market-ingestion" \
  "$PWD/backend/build/v2-late/bar-aggregator" \
  "$PWD/backend/build/v2-late/feature-engine" \
  "$PWD/backend/build/v2-late/daily-bar-loader" \
  "$PWD/backend/build/v2-late/news-ingestion" \
  "$PWD/backend/build/v2-late/news-enricher" \
  "$PWD/backend/build/v2-late/news-prediction-service" \
  "$PWD/backend/build/v2-late/market-api"
```

Recorded host tooling: Docker Engine 29.10.1, jq 1.8.1, npm 11.17.0. The first invocation with relative binary paths failed because the script changes to `backend/`; rerunning with absolute paths passed. The test generated a unique Docker Compose project and removed its own containers, network and volume on exit. It did not prune or stop unrelated containers.

Selected synthetic service logs and API responses are stored in the ignored directory
`bench/results/2026-12-03-product-fixture/`; `SHA256SUMS` contains their SHA-256 values. The tracked
evidence describes how to regenerate them without committing per-run service output.

## Evidence boundary

Inputs are the checked-in synthetic fixtures `backend/tests/fixtures/finnhub_market_e2e.jsonl` and `backend/tests/fixtures/xlk_news_e2e.jsonl`. Model files were the locally pinned/verified FinBERT graph and the existing deployed XLK XGBoost artifact. No provider API, credentials, cloud resources or spend were used. The run confirms one executable vertical slice; it does not establish live-feed completeness, production availability, calibration, profitable strategy returns, or end-to-end latency.
