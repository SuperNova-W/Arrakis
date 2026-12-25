FROM ubuntu:24.04@sha256:33ceb71981b602c1a7443a53469e4dba065f7503eab3078a2d7a57a2ab987517
ARG DEBIAN_FRONTEND=noninteractive
ARG FLAMEGRAPH_COMMIT=41fee1f99f9276008b7cd112fca19dc3ea84ac32
RUN apt-get update && apt-get install -y --no-install-recommends \
    cmake=3.28.3-1build7 g++=4:13.2.0-7ubuntu1 \
    libboost-json1.83-dev=1.83.0-2.1ubuntu3.3 libssl-dev=3.0.13-0ubuntu3.18 \
    linux-tools-generic=6.8.0-151.151 linux-tools-6.8.0-151-generic=6.8.0-151.151 \
    git=1:2.43.0-1ubuntu7.5 perl=5.38.2-3.2ubuntu0.7 ca-certificates=20261130ubuntu0.24.04.1 make=4.3-4.1build2 build-essential=12.10ubuntu1 librdkafka-dev=2.3.0-1build2 pkg-config=1.8.1-2build1 \
    && rm -rf /var/lib/apt/lists/*
RUN git clone https://github.com/brendangregg/FlameGraph.git /opt/FlameGraph \
    && git -C /opt/FlameGraph checkout --detach "${FLAMEGRAPH_COMMIT}" \
    && test "$(git -C /opt/FlameGraph rev-parse HEAD)" = "${FLAMEGRAPH_COMMIT}"
WORKDIR /src
COPY experiments /src/experiments
COPY bench/kafka_scale /src/bench/kafka_scale
COPY backend/include/arrakis/capture/capture_replay.hpp /src/backend/include/arrakis/capture/capture_replay.hpp
COPY backend/libs/capture/src/capture_replay.cpp /src/backend/libs/capture/src/capture_replay.cpp
COPY backend/libs/market/include/arrakis/market /src/backend/libs/market/include/arrakis/market
COPY backend/libs/market/src/finnhub_message.cpp backend/libs/market/src/normalization.cpp /src/backend/libs/market/src/
COPY backend/services/bar_aggregator/include/arrakis/bar_aggregator /src/backend/services/bar_aggregator/include/arrakis/bar_aggregator
COPY backend/services/bar_aggregator/src/aggregation.cpp /src/backend/services/bar_aggregator/src/
RUN g++ --version && make --version && cmake -S /src/experiments -B /opt/arrakis-build -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    && cmake --build /opt/arrakis-build --parallel 4
RUN cmake -S /src/bench/kafka_scale -B /opt/kafka-scale-build -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    && cmake --build /opt/kafka-scale-build --parallel 4
