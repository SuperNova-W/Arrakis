.PHONY: bench bench-configure bench-kafka bench-test capture-help \
	v2-configure v2-build v2-verify v2-integration
BENCH_BUILD ?= backend/build/v2-bench
BACKEND_BUILD ?= backend/build/release
BENCH_ARGS ?= --events 10000 --rate 10000
V2_BUILD ?= backend/build/v2-verify
V2_PARALLEL ?= 4
V2_EVIDENCE ?= $(V2_BUILD)/evidence/$(shell date -u +%Y%m%dT%H%M%SZ)
V2_JAVA_HOME ?= $(shell test ! -x /opt/homebrew/opt/openjdk@21/bin/java || echo /opt/homebrew/opt/openjdk@21)
V2_LOCAL_TESTS = ^(arrakis_streaming_tests|arrakis_market_core_tests|arrakis_finnhub_occurrence_tests|arrakis_capture_recorder_tests|arrakis_capture_recorder_cli_tests|arrakis_stage_trace_tests|arrakis_completeness_auditor_tests|arrakis_trade_spool_tests|arrakis_proto_compatibility_tests|arrakis_news_nlp_tests|arrakis_market_feature_tests)$$

bench-configure:
	cmake -S bench -B $(BENCH_BUILD) -DCMAKE_BUILD_TYPE=Release
	cmake --build $(BENCH_BUILD) --parallel 4

# Default is synthetic loopback, a harness check rather than a Kafka capacity claim.
bench: bench-configure
	$(BENCH_BUILD)/arrakis-stream-benchmark $(BENCH_ARGS)

bench-test: bench-configure
	ctest --test-dir $(BENCH_BUILD) --output-on-failure

# Local capture container tooling. Pack/replay labels remain explicit; live provider calls are not made here.
capture-help: bench-configure
	$(BENCH_BUILD)/arrakis-capture-replay --help

bench-kafka:
	cmake -S backend -B $(BACKEND_BUILD) -DCMAKE_BUILD_TYPE=Release -DARRAKIS_BUILD_STREAM_BENCHMARKS=ON
	cmake --build $(BACKEND_BUILD) --target arrakis-stream-benchmark --parallel 4
	$(BACKEND_BUILD)/v2-bench/arrakis-stream-benchmark --transport kafka $(BENCH_ARGS)

# Synthetic local C++/protobuf/capture checks plus the pinned Java Beam differential.
# This does not start Docker, call a market-data provider, or use credentials.
v2-configure:
	cmake -S backend -B $(V2_BUILD) -DCMAKE_BUILD_TYPE=Debug \
		-DARRAKIS_BUILD_XGBOOST_TRAINER=OFF \
		-DARRAKIS_BUILD_MARKET_STREAM=ON \
		-DARRAKIS_BUILD_MARKET_API=OFF \
		-DARRAKIS_BUILD_ML_RUNTIME=OFF \
		-DARRAKIS_BUILD_PREDICTION_SERVICE=OFF \
		-DARRAKIS_BUILD_NEWS_PREDICTION_SERVICE=OFF \
		-DBUILD_TESTING=ON

v2-build: v2-configure
	cmake --build $(V2_BUILD) --parallel $(V2_PARALLEL) --target \
		market-ingestion market-stream-fixture bar-aggregator news-enricher \
		arrakis_aggregation_checkpoint_api_test \
		arrakis_streaming_tests arrakis_market_core_tests arrakis_finnhub_occurrence_tests \
		arrakis_capture_recorder_tests arrakis_capture_recorder_cli_tests \
		arrakis_stage_trace_tests arrakis_trade_spool_tests arrakis_proto_compatibility_tests \
		arrakis_news_nlp_tests arrakis_news_enricher_recovery_test arrakis_market_feature_tests

v2-verify: v2-build
	ctest --test-dir $(V2_BUILD) --output-on-failure --no-tests=error -R '$(V2_LOCAL_TESTS)'
	JAVA_HOME='$(V2_JAVA_HOME)' beam_oracle/run_differential.sh \
		backend/build/v2-experiments '$(V2_EVIDENCE)/beam'

# Explicit opt-in for isolated Docker-backed database/Kafka recovery fixtures.
v2-integration: v2-build
	ctest --test-dir $(V2_BUILD) --output-on-failure --no-tests=error \
		-R '^(arrakis_aggregation_checkpoint_api_integration|arrakis_news_enricher_recovery_integration|arrakis_market_ingestion_ack_boundary_integration)$$'
