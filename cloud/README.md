# Optional Google Cloud adapters and cost gate

## Current status

The optional C++ utility in `pubsub/` publishes already serialized, length-prefixed records to a regional Pub/Sub topic. The current executable is deliberately loopback-emulator-only: it refuses to create the SDK client unless `PUBSUB_EMULATOR_HOST` names `127.0.0.1` or `localhost` with a numeric port. Managed publishing is disabled. It enables Pub/Sub message ordering in client options and uses the symbol as ordering key. Each input frame is bounded to 1 MiB, message count to 100,000, and runtime to 1,800 seconds. It is not wired to the Finnhub websocket, the repository's canonical trade parser, or its Protobuf serialization code; treat it as an adapter utility, not completed cloud ingestion. The pinned client source is `google-cloud-cpp` 3.14.2, commit `39804ce158aa11f84b375f8eabd84c6e8ce791e8` (see `dependency.lock`). The adapter build is opt-in and requires that exact native package version.

The Beam implementation in `beam_oracle/` is a local DirectRunner differential oracle using a finite file and TestStream. It is not a Dataflow pipeline source. `run-dataflow-guarded.sh` is only a cost guard for a separately built, bounded Dataflow-compatible template; it does not make the local oracle into such a pipeline. No cloud job, resource, credential, or API call has been made as part of this work.

## Build and local validation

Reproduce the build with the opt-in script. It downloads both pinned source archives, checks their SHA-256 values, and installs into a private `/tmp` prefix. It builds pinned OpenTelemetry with `WITH_STL=ON` and C++17 to match the google-cloud-cpp tracing API; the adapter itself remains C++20. It does not upgrade or modify global packages. Compatible system CMake, compiler, gRPC, Protobuf and OpenSSL packages must already be installed.

```sh
cloud/pubsub/build-local.sh
```

The pinned `google-cloud-cpp` 3.14.2 archive SHA-256 is `156895c3d3c11c78eac4881454715fef01837889bb2d19226b94d66545f53519`; its Git revision is in `dependency.lock`. The OpenTelemetry C++ 1.24.0 archive SHA-256 is `7b8e966affca1daf1906272f4d983631cad85fb6ea60fb6f55dcd1811a730604`. On this host the passing isolated prefix was `/tmp/arrakis-pubsub-sdk-v3.14.2`. Its ARM64 adapter binary SHA-256 is `6c2d0aeea1c48603d46be2c6f03bfa2168d943e487a5a1f720948370b525a861`. Build output and emulator evidence are in [`docs/operations/evidence/2026-12-04-pubsub-sdk-build.md`](../docs/operations/evidence/2026-12-04-pubsub-sdk-build.md). The initial build attempt exposed a mismatch when OpenTelemetry was built without its STL compatibility mode; the script now pins that mode and C++17.

Install the emulator with `gcloud components install pubsub-emulator`, then start it in a separate terminal. This uses no credentials and makes no Cloud API calls:

```sh
gcloud beta emulators pubsub start --project=arrakis-test-project --host-port=127.0.0.1:8085
```

A local Pub/Sub emulator test passed using that loopback emulator:

```sh
PUBSUB_EMULATOR_HOST=127.0.0.1:8085 \
  cloud/pubsub/test-emulator.sh /path/to/arrakis-pubsub-producer
```

It verifies ordered delivery for two XLK records, a separate XLF key, event ID attributes, a binary payload containing NUL and `0xff`, and an idle one-second duration cap. The test contacts only the loopback emulator and deletes its test topic/subscription. It does not establish managed-service behavior or production reliability.

The executable accepts `PROJECT_ID TOPIC_ID REGION MAX_MESSAGES MAX_DURATION_SECONDS` and binary stdin frames of `uint32_be length`, followed by `event_id NUL symbol NUL serialized_payload`. This framing preserves arbitrary payload bytes. The test creates an ordered subscription; an ordering key alone does not enable ordering. Production ordering requires publisher ordering enabled, a regional endpoint, and an ordered subscription. See Google's [C++ client reference](https://docs.cloud.google.com/cpp/docs/reference/pubsub/latest/index.html), [message ordering guide](https://docs.cloud.google.com/pubsub/docs/ordering), and [ordering option reference](https://docs.cloud.google.com/cpp/docs/reference/pubsub/latest/structgoogle::cloud::pubsub::MessageOrderingOption). A failed publish for an ordering key blocks later publishing for that key until the client resumes it; this CLI exits on the first publish failure instead of attempting implicit recovery.

The full build and loopback emulator check passed on 2026-12-04 on Apple Silicon with AppleClang 21.0.0.21000401, CMake 4.4.0, gRPC 1.84.0, Protobuf 36.2.0, OpenSSL 4.1.1, OpenTelemetry C++ 1.24.0, google-cloud-cpp 3.14.2, Google Cloud SDK 578.0.0, Pub/Sub emulator 0.8.34 and OpenJDK 21.0.11. This verifies the local ARM64 binary and emulator path, not Linux compatibility or managed Pub/Sub behavior.

## Cost-guarded Dataflow launch

The guard defaults to a local estimate only. It requires all resource, rate, project, region, duration, message, worker, disk and network/other-charge allowance inputs; no environment defaults count as approval. It applies hard caps and requires a separate approved budget, re-reviewed estimate SHA-256, and explicit launch confirmation. The supplied rates must be checked against current [Dataflow pricing](https://cloud.google.com/dataflow/pricing) and [Pub/Sub pricing](https://cloud.google.com/pubsub/pricing) before every run. Pub/Sub billing uses a 1 KiB minimum per message pass. The estimator adds user-supplied other charges and contingency; it is an estimate, not a quote, and does not apply free trial credits. Network, staging, logging, Streaming Engine, storage and minimum charges must be represented in the other-charge allowance where applicable.

A permitted template must itself stop at both `maxMessages` and `maxRuntimeSeconds`; the wrapper cannot enforce runtime by calling the cloud control plane after launch. Keep a named operator monitoring the run and the printed cancellation command available. Never run the launch path until the project owner has explicitly approved a budget and a concrete Dataflow template. Test only the offline path with:

```sh
cloud/test-cost-guard.sh
```

This test uses synthetic explicit prices and verifies that dry-run does not invoke `gcloud`; it is not cloud pricing validation or a deployment test.
