# Backend

C++20 services, libraries, models and tests. Design is in [docs/architecture.md](../docs/architecture.md);
running and deploying is in [docs/operations.md](../docs/operations.md).

## Build and test

```sh
brew install cmake ninja boost openssl@3 protobuf librdkafka libpq onnxruntime xgboost googletest jq
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

- Docker-based tests skip when Docker is not running. FinBERT tests need the local weights:
  [models/finbert/README.md](models/finbert/README.md).
- Use Debug for tests; Release strips `assert()`.

Sanitizers (`address-undefined` or `thread`) for streaming changes:

```sh
cmake --preset sanitizers -DARRAKIS_SANITIZER=thread
cmake --build --preset sanitizers --target arrakis_streaming_tests feature_engine_tests
ctest --test-dir build/sanitizers --output-on-failure -R '^(arrakis_streaming_tests|feature_engine_tests)$'
```

## Run without a provider key

Fixture mode uses the same parser and Kafka producer as live mode:

```sh
KAFKA_BOOTSTRAP_SERVERS=localhost:9094 ./build/debug/market-ingestion \
  --fixture tests/fixtures/finnhub_spy_trades.jsonl
```

## Docker

`docker compose build market-api market-ui` builds both images. All C++ services share the `market-api` image.
Defaults are in [.env.example](.env.example) and [docker-compose.yml](docker-compose.yml).

## Related

- [data/fnspid/README.md](data/fnspid/README.md), [data/metadata/sec_nport/README.md](data/metadata/sec_nport/README.md): research data
- [deploy/market_models/README.md](deploy/market_models/README.md): market-only model bundle
- [observability/README.md](observability/README.md): metrics, alerts, dashboards
- [docs/research.md](../docs/research.md): training entry points and results
