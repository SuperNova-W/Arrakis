FROM debian:bookworm-slim@sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e AS builder
ARG LIBRDKAFKA_VERSION=2.0.2-1
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config ca-certificates curl \
    libboost-json1.81-dev libssl-dev libprotobuf-dev protobuf-compiler \
    libabsl-dev libpq-dev zlib1g-dev libzstd-dev \
    librdkafka-dev=${LIBRDKAFKA_VERSION} librdkafka1=${LIBRDKAFKA_VERSION} \
    && rm -rf /var/lib/apt/lists/*
RUN mkdir -p /usr/local/share/doc/arrakis && \
    printf 'librdkafka_version=%s\nsource=Debian Bookworm package librdkafka1\n' \
        "$LIBRDKAFKA_VERSION" > /usr/local/share/doc/arrakis/librdkafka-build.txt
WORKDIR /src
COPY backend /src/backend
COPY bench /src/bench
RUN cmake -S /src/backend -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DARRAKIS_BUILD_XGBOOST_TRAINER=OFF \
    -DARRAKIS_BUILD_MARKET_API=OFF \
    -DARRAKIS_BUILD_ML_RUNTIME=OFF \
    -DARRAKIS_BUILD_PREDICTION_SERVICE=OFF \
    -DARRAKIS_BUILD_NEWS_PREDICTION_SERVICE=OFF \
    -DARRAKIS_BUILD_STREAM_BENCHMARKS=ON \
    -DBUILD_TESTING=OFF \
    && cmake --build /build --target market-ingestion bar-aggregator arrakis-trace-report --parallel 4

FROM debian:bookworm-slim@sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e
ARG LIBRDKAFKA_VERSION=2.0.2-1
RUN apt-get update && apt-get install -y --no-install-recommends \
    bash jq ca-certificates curl linux-perf perl libboost-json1.81.0 libssl3 libprotobuf32 libpq5 zlib1g libzstd1 \
    librdkafka1=${LIBRDKAFKA_VERSION} \
    && curl -fsSL https://raw.githubusercontent.com/brendangregg/FlameGraph/master/flamegraph.pl -o /usr/local/bin/flamegraph.pl \
    && curl -fsSL https://raw.githubusercontent.com/brendangregg/FlameGraph/master/stackcollapse-perf.pl -o /usr/local/bin/stackcollapse-perf.pl \
    && chmod 0755 /usr/local/bin/flamegraph.pl /usr/local/bin/stackcollapse-perf.pl \
    && rm -rf /var/lib/apt/lists/*
COPY --from=builder /build/market-ingestion /opt/arrakis/market-ingestion
COPY --from=builder /build/bar-aggregator /opt/arrakis/bar-aggregator
COPY --from=builder /build/v2-bench/arrakis-trace-report /opt/arrakis/v2-bench/arrakis-trace-report
COPY --from=builder /usr/local/share/doc/arrakis/librdkafka-build.txt /usr/local/share/doc/arrakis/librdkafka-build.txt
COPY --from=builder /src/backend/config /opt/arrakis/config
RUN ldconfig
WORKDIR /opt/arrakis
ENTRYPOINT ["/bin/bash"]
