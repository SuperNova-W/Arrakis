# Container image and synthetic product smoke (2026-12-04)

This is a bounded local ARM64 Docker smoke using synthetic checked-in fixtures. It does not exercise Finnhub, cloud, paid APIs, or live trading.

## Images and runtime

- `arrakis-backend:local`: image ID `sha256:e59e8238c5663bca812f9cccab6d04022e37dbb8b8224b483725dfbf237bc044`, Linux ARM64, 1,073,622,182 bytes. Its runtime resolved the pinned ONNX Runtime shared library and loaded the shipped FinBERT/XGBoost artifacts.
- `arrakis-frontend:local`: image ID `sha256:607a474683c1c42aa3886033f911c58183ee6ca6b6531d320b0d8f865c8159de`, Linux ARM64, 76,564,988 bytes.
- The Compose API, UI, and news prediction service reported healthy. Container health, image identity, the HTTP responses, database checks, and hashes are in [`bench/results/2026-12-04-container-image-smoke/`](../../../bench/results/2026-12-04-container-image-smoke/).

The API and frontend proxy returned the persisted XLK signal for 2023-12-28. It was labeled experimental and uncalibrated. The synthetic market fixture produced 18 five-minute bars and 18 aligned feature checkpoints. The synthetic article ran through containerized news ingestion, FinBERT enrichment, Kafka, and the containerized XGBoost prediction service. The database retained the signal and the API returned its citation. The feature/API data for this smoke is synthetic and is not a model-performance result.

## Trace evidence and limits

Trace files use real `CLOCK_MONOTONIC` and include the verified Linux boot ID and time-namespace inode. The ingestion, bar, and feature services ran in separate Docker containers with different time-namespace IDs. The reporter therefore excludes spans between those containers; it does not combine their timestamps into an end-to-end latency. Per-process fixture histograms are diagnostics only and are not a representative throughput or latency benchmark. The trace report and raw traces are preserved beside the smoke outputs.

This proves the local ARM64 image build, service startup/health, synthetic model inference, persistence, and HTTP/API proxy path. It does not prove x86 runtime compatibility, live-source operation, production availability, a chosen SLO, or cloud deployment. Managed Dataflow execution was not part of this smoke.

## Reproduction outline

Build the two images from the pinned Dockerfile bases, then run the repository Compose stack with a unique project name, local test-only PostgreSQL credentials, and nondefault host ports. Start `market-ingestion --fixture backend/tests/fixtures/finnhub_market_e2e.jsonl` with a test-only spool path. Start the backend image's `bar-aggregator` with `ARRAKIS_BAR_AGGREGATION_MODE=hybrid`, an explicit fresh incarnation and initial offset `0`, `ARRAKIS_HYBRID_DEDUP_MODE=bloom_exact`, and the recorded small test-only Bloom settings. Start `feature-engine`. Run the backend image's `news-ingestion --fixture backend/tests/fixtures/xlk_news_e2e.jsonl`, followed by `news-enricher` with the fixed 2023-12-28 cutoff, then query the API and frontend proxy. Exact container IDs, response bodies, service logs, trace report, and SHA-256 values are retained in the evidence directory. Use the test-only password and ports recorded in the command transcript; never reuse them for a non-test deployment.
