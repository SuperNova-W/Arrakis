FROM debian:bookworm-slim@sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e AS builder
ARG LIBRDKAFKA_VERSION=2.0.2-1

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build pkg-config curl ca-certificates unzip \
    libboost-json1.81-dev libssl-dev libprotobuf-dev protobuf-compiler \
    libabsl-dev libpq-dev libxgboost-dev xgboost zlib1g-dev libzstd-dev \
    librdkafka-dev=${LIBRDKAFKA_VERSION} librdkafka1=${LIBRDKAFKA_VERSION} \
    && rm -rf /var/lib/apt/lists/*
RUN mkdir -p /usr/local/share/doc/arrakis && \
    printf 'librdkafka_version=%s\nsource=Debian Bookworm package librdkafka1\n' \
        "$LIBRDKAFKA_VERSION" > /usr/local/share/doc/arrakis/librdkafka-build.txt

# ONNX Runtime has no Debian package. Without it, news_nlp/CMakeLists.txt silently
# builds without FinBERT support and FinbertSession's constructor throws at startup,
# leaving news-enricher dead and every market-api prediction returning 503.
# Use Microsoft's native NuGet package, not its managed/.NET dependency. The exact
# package hash below is verified against NuGet's official SHA512 registration metadata
# and local SHA256. Both supported Linux architectures are included in this package.
ARG ONNXRUNTIME_VERSION=1.31.1
ARG ARRAKIS_BUILD_JOBS=4
RUN set -eux; \
    case "$(dpkg --print-architecture)" in \
        amd64) ort_arch=x64 ;; \
        arm64) ort_arch=arm64 ;; \
        *) echo "unsupported architecture: $(dpkg --print-architecture)" >&2; exit 1 ;; \
    esac; \
    ort_package="microsoft.ml.onnxruntime.${ONNXRUNTIME_VERSION}.nupkg"; \
    curl -fsSL -o "/tmp/${ort_package}" \
        "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${ONNXRUNTIME_VERSION}/${ort_package}"; \
    echo "6871ccbc97f3d5bdb4095a1dcec33aa78d56f6ed8de5980ef5fa1d9f2e7c679a  /tmp/${ort_package}" | sha256sum -c -; \
    unzip -q "/tmp/${ort_package}" 'build/native/include/*' "runtimes/linux-${ort_arch}/native/*" LICENSE -d /tmp/onnxruntime-package; \
    cp -a /tmp/onnxruntime-package/build/native/include/. /usr/local/include/; \
    cp -a "/tmp/onnxruntime-package/runtimes/linux-${ort_arch}/native/." /usr/local/lib/; \
    mkdir -p /usr/local/lib64 /usr/share/licenses/onnxruntime; \
    ln -s /usr/local/lib/libonnxruntime.so /usr/local/lib64/libonnxruntime.so; \
    cp /tmp/onnxruntime-package/LICENSE /usr/share/licenses/onnxruntime/LICENSE; \
    ldconfig; \
    rm -rf "/tmp/${ort_package}" /tmp/onnxruntime-package

WORKDIR /src
COPY . .
RUN cmake -S . -B build/container -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DARRAKIS_BUILD_XGBOOST_TRAINER=OFF \
    -DARRAKIS_BUILD_MARKET_API=ON \
    -DARRAKIS_BUILD_ML_RUNTIME=ON \
    -DARRAKIS_BUILD_PREDICTION_SERVICE=OFF \
    -DBUILD_TESTING=OFF \
    -DPostgreSQL_ROOT=/usr \
    && cmake --build build/container --parallel "${ARRAKIS_BUILD_JOBS}" --target \
        market-ingestion news-ingestion news-enricher news-prediction-service \
        bar-aggregator feature-engine market-api daily-bar-loader fetch-historical-data

FROM debian:bookworm-slim@sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e AS runtime
ARG LIBRDKAFKA_VERSION=2.0.2-1
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates curl libboost-json1.81.0 libssl3 libprotobuf32 libpq5 libxgboost0 zlib1g libzstd1 \
    librdkafka1=${LIBRDKAFKA_VERSION} \
    && rm -rf /var/lib/apt/lists/*

# The FinBERT ONNX session links against libonnxruntime, which is not packaged for Debian.
COPY --from=builder /usr/local/lib/libonnxruntime.so /usr/local/lib/libonnxruntime.so
COPY --from=builder /usr/local/lib/libonnxruntime_providers_shared.so /usr/local/lib/libonnxruntime_providers_shared.so
COPY --from=builder /usr/share/licenses/onnxruntime /usr/share/licenses/onnxruntime
COPY --from=builder /usr/local/share/doc/arrakis/librdkafka-build.txt /usr/local/share/doc/arrakis/librdkafka-build.txt
RUN ldconfig

COPY --from=builder /src/build/container/market-ingestion /opt/arrakis/market-ingestion
COPY --from=builder /src/build/container/news-ingestion /opt/arrakis/news-ingestion
COPY --from=builder /src/build/container/news-enricher /opt/arrakis/news-enricher
COPY --from=builder /src/build/container/news-prediction-service /opt/arrakis/news-prediction-service
COPY --from=builder /src/build/container/bar-aggregator /opt/arrakis/bar-aggregator
COPY --from=builder /src/build/container/feature-engine /opt/arrakis/feature-engine
COPY --from=builder /src/build/container/market-api /opt/arrakis/market-api
COPY --from=builder /src/build/container/daily-bar-loader /opt/arrakis/daily-bar-loader
COPY --from=builder /src/build/container/fetch-historical-data /opt/arrakis/fetch-historical-data
COPY config /opt/arrakis/config
COPY data/metadata/sector_holdings_history.csv /opt/arrakis/data/metadata/sector_holdings_history.csv
COPY deploy/market_models /opt/arrakis/deploy/market_models
COPY deploy/news_models /opt/arrakis/deploy/news_models
COPY models/finbert/README.md models/finbert/manifest.json /opt/arrakis/models/finbert/
COPY models/finbert/model_with_pooled_embedding.onnx models/finbert/vocab.txt /opt/arrakis/models/finbert/
WORKDIR /opt/arrakis
EXPOSE 8080
HEALTHCHECK NONE
CMD ["/opt/arrakis/market-api"]
