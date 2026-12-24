#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
build_root="${ARRAKIS_PUBSUB_BUILD_ROOT:-/tmp/arrakis-pubsub-sdk-v3.14.2}"
jobs="${ARRAKIS_BUILD_JOBS:-2}"
mkdir -p "$build_root/downloads" "$build_root/src"

fetch_pinned() {
  local url="$1" expected="$2" file="$3"
  if [[ ! -f "$file" ]]; then curl --fail --location --retry 3 "$url" -o "$file"; fi
  local actual
  actual="$(shasum -a 256 "$file" | awk '{print $1}')"
  [[ "$actual" == "$expected" ]] || {
    echo "SHA-256 mismatch for $file: expected $expected, got $actual" >&2
    exit 1
  }
}

otel_tar="$build_root/downloads/opentelemetry-cpp-1.24.0.tar.gz"
cloud_tar="$build_root/downloads/google-cloud-cpp-3.14.2.tar.gz"
fetch_pinned \
  "https://github.com/open-telemetry/opentelemetry-cpp/archive/refs/tags/v1.24.0.tar.gz" \
  "7b8e966affca1daf1906272f4d983631cad85fb6ea60fb6f55dcd1811a730604" "$otel_tar"
fetch_pinned \
  "https://github.com/googleapis/google-cloud-cpp/archive/refs/tags/v3.14.2.tar.gz" \
  "156895c3d3c11c78eac4881454715fef01837889bb2d19226b94d66545f53519" "$cloud_tar"

otel_src="$build_root/src/opentelemetry-cpp-1.24.0"
cloud_src="$build_root/src/google-cloud-cpp-3.14.2"
mkdir -p "$otel_src" "$cloud_src"
tar -xzf "$otel_tar" --strip-components=1 -C "$otel_src"
tar -xzf "$cloud_tar" --strip-components=1 -C "$cloud_src"

cmake -S "$otel_src" -B "$build_root/otel-build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=17 \
  -DCMAKE_INSTALL_PREFIX="$build_root/otel-install" \
  -DBUILD_TESTING=OFF \
  -DWITH_EXAMPLES=OFF \
  -DWITH_BENCHMARK=OFF \
  -DWITH_FUNC_TESTS=OFF \
  -DOPENTELEMETRY_INSTALL=ON \
  -DOPENTELEMETRY_VERSION=1.24.0 \
  -DWITH_STL=ON \
  -DWITH_OTLP_FILE=OFF \
  -DWITH_OTLP_GRPC=OFF \
  -DWITH_OTLP_GRPC_CREDENTIAL_PREVIEW=OFF \
  -DWITH_OTLP_GRPC_SSL_MTLS_PREVIEW=OFF \
  -DWITH_OTLP_HTTP=OFF \
  -DWITH_OTLP_HTTP_COMPRESSION=OFF \
  -DWITH_OTLP_RETRY_PREVIEW=OFF
cmake --build "$build_root/otel-build" --parallel "$jobs" --target install

cmake -S "$cloud_src" -B "$build_root/cloud-build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$build_root/cloud-install" \
  -DCMAKE_PREFIX_PATH="$build_root/otel-install" \
  -DBUILD_TESTING=OFF \
  -DGOOGLE_CLOUD_CPP_ENABLE=pubsub \
  -DGOOGLE_CLOUD_CPP_DEPENDENCY_PROVIDER=unused \
  -DGOOGLE_CLOUD_CPP_ENABLE_WERROR=OFF \
  -DGOOGLE_CLOUD_CPP_INTERNAL_DOCFX=OFF
cmake --build "$build_root/cloud-build" --parallel "$jobs" --target install

cmake -S "$repo_root/cloud/pubsub" -B "$build_root/adapter-build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$build_root/adapter-install" \
  -DCMAKE_PREFIX_PATH="$build_root/cloud-install;$build_root/otel-install" \
  -DARRAKIS_ENABLE_CLOUD_PUBSUB=ON
cmake --build "$build_root/adapter-build" --parallel "$jobs"

echo "SDK build passed; adapter: $build_root/adapter-build/arrakis-pubsub-producer"
echo "For loopback-only emulator checks, run: PUBSUB_EMULATOR_HOST=127.0.0.1:8085 $repo_root/cloud/pubsub/test-emulator.sh $build_root/adapter-build/arrakis-pubsub-producer"
