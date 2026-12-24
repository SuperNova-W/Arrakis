# Pub/Sub adapter local build evidence

Date: 2026-12-04. This verification used no Google Cloud resources, credentials, managed APIs or spend. The emulator ran on loopback and was stopped after the test.

## Build

Command:

```sh
ARRAKIS_PUBSUB_BUILD_ROOT=/tmp/arrakis-pubsub-sdk-v3.14.2 \
ARRAKIS_BUILD_JOBS=2 cloud/pubsub/build-local.sh
```

The build script downloaded and checked pinned source archives from [`cloud/pubsub/dependency.lock`](../../../cloud/pubsub/dependency.lock), built OpenTelemetry 1.24.0 with STL compatibility enabled and C++17, built google-cloud-cpp 3.14.2 and compiled the opt-in C++20 producer adapter. The complete successful console output is [pubsub-sdk-build.log](2026-12-04-pubsub-sdk-build.log). An initial attempt with OpenTelemetry's default non-STL mode failed at the google-cloud-cpp tracing bridge; a second attempt also exposed the missing C++17 requirement. The final command with both settings passed.

Host tool versions:

- macOS ARM64; AppleClang 21.0.0.21000401; CMake 4.4.0.
- gRPC 1.84.0; Protobuf 36.2.0; OpenSSL 4.1.1.
- Google Cloud SDK 578.0.0; OpenJDK 21.0.11; Pub/Sub emulator 0.8.34.
- google-cloud-cpp 3.14.2; OpenTelemetry C++ 1.24.0.

The checked source archives include Apache License 2.0 notices for google-cloud-cpp,
OpenTelemetry C++, and the fetched Google APIs source. This is a dependency inventory, not a new
top-level Arrakis license grant.

The resulting binary `/tmp/arrakis-pubsub-sdk-v3.14.2/adapter-build/arrakis-pubsub-producer` is an ARM64 Mach-O executable, 3.5 MiB, with SHA-256 `6c2d0aeea1c48603d46be2c6f03bfa2168d943e487a5a1f720948370b525a861`. This does not verify a Linux build.

## Loopback emulator test

The local Pub/Sub emulator was started with:

```sh
JAVA_HOME=/opt/homebrew/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home \
PATH=/opt/homebrew/opt/openjdk@21/bin:$PATH \
gcloud beta emulators pubsub start \
  --project=arrakis-test-project --host-port=127.0.0.1:8085
```

In another terminal, the test command was:

```sh
PUBSUB_EMULATOR_HOST=127.0.0.1:8085 \
cloud/pubsub/test-emulator.sh \
  /tmp/arrakis-pubsub-sdk-v3.14.2/adapter-build/arrakis-pubsub-producer
```

Result: `Pub/Sub emulator test passed: ordered per-symbol delivery, exact frame payload, and idle-duration cap.` The test also checked that missing or non-loopback emulator configuration is refused before publishing; numeric argument validation; truncated/oversized frame rejection; XLK ordering, a separate XLF ordering key, and binary payload round trip including NUL and `0xff`. It creates and deletes only its loopback test topic and subscription. Emulator shutdown was confirmed by Ctrl-C after the test.

Checksums for this evidence, both failed diagnostic build attempts, the successful build log,
dependency lock, build script and final report PDF are in
[`2026-12-04-pubsub-sdk-build.sha256`](2026-12-04-pubsub-sdk-build.sha256).

## Limits

The adapter accepts bounded, length-prefixed already serialized records. It is not connected to the Finnhub WebSocket or the repository's canonical parser/Protobuf serializer. The Beam implementation remains a DirectRunner oracle rather than a Dataflow-compatible source. Managed Cloud Pub/Sub and Dataflow execution remain untested and were not run.
