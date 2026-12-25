# Phase 1: workload and latency anatomy

This is the initial v2 measurement slice. It does not complete real capture/replay, the watermark
trade-off, exactly-once recovery, Beam differential testing, or a full source-to-signal benchmark.
The domain services retain their existing at-least-once boundaries.

## Reproduce

From the repository root, with CMake, a C++20 compiler, Boost.JSON and GoogleTest installed:

```sh
make bench-test
make bench
# Override workload; output is always labeled synthetic.
make bench BENCH_ARGS='--events 10000 --rate 10000 --stall-at 100 --stall-ms 50 --verify-stall'
```

The standalone build also requires OpenSSL Crypto for SHA-256 checksums. The local capture container
and schedule generator operate on explicit JSONL records and do not contact Finnhub or validate its
schema:

```sh
make bench-configure
mkdir -p captures
backend/build/v2-bench/arrakis-capture-replay pack bench/fixtures/capture_replay_smoke.jsonl captures/session.arrcap synthetic fixture-session
backend/build/v2-bench/arrakis-capture-replay replay captures/session.arrcap 4.0
```

Each input row contains `frame_index`, `receive_unix_ns`, `receive_monotonic_ns`, and `raw_frame`;
optional `annotations` can preserve parsed trade indices, event times and derived IDs without
asserting that this container validated their semantics. `raw_frame` is an opaque JSON string
supplied by the caller. Receive monotonic timestamps must be nondecreasing; annotated event times may
regress and records are never sorted by event time. A capture occurrence ID is
`session_id:record_index:frame_index`, distinct from content-derived IDs. Thus identical content/hash
is not treated as proof of a provider redelivery. Each received frame is emitted once; a frame with
multiple trade annotations is not repeated once per trade. A repeated arrival, even with identical
bytes, is retained as a separate frame record. The container includes
a format version, explicit source label, record count and SHA-256 over the header and records. The
writer creates an exclusive, uniquely named `.partial` sibling and links it to the destination only
if that path does not exist; it does not fsync the file/directory, so this is not a power-loss
durability guarantee. `/captures/` is ignored and real
captures or derived real-data artifacts must remain local unless redistribution is approved.

Replay emits frames in original receive order and uses absolute steady-clock deadlines relative to
the first frame's monotonic timestamp, divided by a finite positive speed factor. A blocked sink
does not move later deadlines or skip frames; it catches up after the stall. Each JSONL emission is
flushed and checked. Output labels synthetic capture replay as `synthetic` and other capture replay
as `real_captured_replay`, and retains original `capture_source`, `replay_factor`, scheduled offset,
emission-attempt offset (sampled before serialization/flush) and schedule delay. It writes JSONL to stdout and does not feed the production
parser/Kafka itself. The C++ slice preserves raw frame strings and opaque annotations only; it does
not validate event IDs, determine duplicate semantics, or claim to characterize provider trades.

The standalone build needs no broker, model runtime or database. Its loopback mode checks the
load generator against a bounded mutex queue and JSON codec. Do not call it market throughput.
HDR's unmodified C core is vendored with its license, release and hashes in `vendor/hdr/PROVENANCE.md`.
The benchmark, scheduler, reporting and tests are C++20. No new Python implementation is introduced.

For the real Kafka **transport** boundary (still **synthetic input**):

```sh
# This creates a separate, local single-broker test stack; no cloud resources.
docker compose -p arrakis-v2-bench -f backend/docker-compose.yml up -d kafka
make bench-kafka BENCH_ARGS='--brokers localhost:9094 --events 100000 --rate 100000 --warmup 5000'
# Archive a run, including exact command, source hashes and machine metadata:
bench/run.sh legacy bench/results/local-legacy
RATE=100000 bench/run.sh kafka bench/results/local-open-loop
bench/summarize.sh bench/results/local-{legacy,open-loop}/result.json
# Clean up this test stack when finished:
docker compose -p arrakis-v2-bench -f backend/docker-compose.yml down
```

Each Kafka benchmark makes a fresh topic and group; the wrapper enables idempotence, all-replica
acknowledgement and Zstandard compression. The workload uses symbol keys and six partitions by
default (`--partitions N` varies that topic setting), with one producer and consumer and no offset
commits. Optional process environment overrides `ARRAKIS_KAFKA_LINGER_MS`,
`ARRAKIS_KAFKA_BATCH_SIZE_BYTES`, and `ARRAKIS_KAFKA_COMPRESSION` are passed through librdkafka
validation; absent values preserve existing defaults. Results record overrides and invariant producer
settings. This remains one producer/consumer; no concurrency sweep is exposed. The JSON result records message size,
actual duration, offered and completed rates, machine/compiler details and every measured stage.
`bench/run.sh` records the local broker image digest when available. Linger/batch overrides can be
swept for comparison; a sweep does not choose a production operating point.
The included trials are short diagnostics on a shared developer machine, not sustained capacity
or an isolated operating-point experiment. Historical and v2 payload sizes also differ.

## Hybrid checkpoint durability matrix

`checkpoint_durability.sh` compares the hybrid aggregator's default per-record checkpoint mode
with bounded batches of 8, 32, and 128 records under `synchronous_commit=on|local`. It runs the
open-loop rate steps using `latency_anatomy.sh`, derives p50/p99/p99.9 checkpoint commit latency
from monotonic trace spans, and applies the existing 10-second bucket completion/non-growing-p99
rule when labeling sustainable offered trades/s. One SIGKILL/recovery trial runs for each batch
size and durability setting using the existing `experiment_hybrid_fault_trials.sh` hooks.

Start with `bench/checkpoint_durability.sh --dry-run` to print the complete matrix. A measured run
requires Linux, Docker, `backend/build/v2-verify` binaries, and a fresh image built from
`bench/latency.Dockerfile`; its runtime is intentionally substantial and no result is inferred from
the dry-run plan.

`run.sh` saves the exit status, command, stderr, source SHA-256 manifest and successful result
checksum. Per-event `samples.json` contains same-process monotonic timestamps; it is kept locally
and ignored by Git due to size. Summary HDR percentiles remain in `result.json`. A failed run with
no result is a failure artifact, never a zero-latency observation. The initial failed attempts
predate the status-file addition; their stderr is retained.

## Coordinated omission and percentile method

Arrival `i` is scheduled at `origin + floor(i * 1e9 / rate)` nanoseconds. The origin never moves
when the generator, Kafka, or consumer stalls. No intended arrivals are skipped. Main-thread
backpressure causes backlog and catch-up, both charged to **completion minus scheduled arrival**.
The report also shows actual-send latency and generator delay, so it exposes inability to sustain
the offered schedule. Throughput spans the scheduled origin through final unique completion;
it excludes warmup, setup and the duplicate-observation drain.

HDR records one observation per completed intended input, at microsecond resolution rounded up,
with three significant figures and a one-hour configured range. No additional
`hdr_record_corrected_value` expansion is used: doing that as well would double-correct the samples.
Negative or out-of-range intervals are counted, and make the benchmark fail. An empty histogram
has null percentiles. Short p99.9 results are diagnostic; the report does not imply a confidence
interval or statistically stable tail estimate.

The tests include seeded schedule properties, a deterministic hidden-stall example, an actual
publisher-stall regression, histogram bounds, concurrent trace writes and clean failure shutdown.
Missing/duplicate/foreign IDs and delivery failures make a completed Kafka run fail. Duplicates
are observed through final unique completion plus a bounded drain; that is not a crash invariant
or an unbounded future-delivery guarantee. No output of this benchmark proves exactly-once results.

## Stage boundaries

| Measurement | Meaning |
|---|---|
| scheduled_to_complete | Intended arrival through completed deserialization/handler |
| generator_schedule_delay | Intended arrival through actual generation |
| generation_and_serialization | Synthetic event construction and production Protobuf encoding (Kafka mode) |
| enqueue_call | Blocking publish call, including queue-full waits |
| enqueue_begin_to_consume | Combined client enqueue, producer batching/network, broker and consumer scheduling |
| consume_decode_and_handler | Poll return through decode and optional test handler |
| enqueue_begin_to_delivery_callback | Delivery-report **observation**, including delay before polling callbacks |

The enqueue call and callback intervals overlap the enqueue-to-consume interval. The consumer can
receive before the producer serves its delivery callback. These percentiles **must not be summed**;
they do not isolate broker-only time or identify CPU hotspots. The legacy millisecond observation
and historical p95 cannot be retrospectively decomposed using a new run.

## Service traces

Set a distinct writable path per process/run:

```sh
export ARRAKIS_STAGE_TRACE=/absolute/local/path/ingestion.jsonl
export ARRAKIS_STAGE_TRACE_LIMIT=100000
export ARRAKIS_TRACE_SOURCE=live # or synthetic, real_captured_replay
# Run the normal service; source account permissions still apply.
```

Tracing is disabled without a path. With a path it records bounded synchronous JSONL output and
can perturb the path. Compare tracing on/off before drawing performance conclusions. The log is
a diagnostic, not a capture format, checkpoint or WAL. Its orderly-shutdown footer reports
suppression at the bound; missing footers signal incomplete sessions. Trace source defaults to
`unspecified` if omitted; it must never be promoted into a real-data claim.

Ingestion stamps exchange event time, actual WebSocket read completion (before buffer conversion
and parsing), parse completion, producer enqueue begin/return and delivery callback. Fixture mode
stamps file-frame read completion instead of a WebSocket receive and must be labeled synthetic.
Bar aggregation stamps poll-return consume and watermark-call completion; the hybrid path also stamps
PostgreSQL checkpoint persistence through Kafka transaction commit. Explicit `lineage_edge` rows
encode raw receive occurrence to finalized bar and aligned trigger-bar group to incremental feature
relationships, including source first/last receive wall-time bounds. Feature edges identify the bars
that triggered the current aligned feature event; they do not expand every historical rolling bar
dependency. News inference stamps daily-feature consume through signal emission with the output
signal ID as child and the daily input ID as parent. The daily news path is separate from
`market.features`; no raw-tick-to-daily-signal edge or duration is implied.

```sh
# Synthetic fixture, through production ingestion/spool/Kafka code; no provider calls:
bench/trace_smoke.sh bench/results/local-ingestion-trace
backend/build/release/v2-bench/arrakis-trace-report /path/to/ingestion.jsonl /path/to/aggregator.jsonl
```

The reporter reads at most 64 KiB per JSONL line, 2 million records and 512 MiB across its inputs.
It joins same-event or uniquely parent-linked stages with an O(N) reverse index. Same-session
monotonic intervals and cross-process intervals with identical verified Linux boot/time-namespace
domains are measured. Missing stages, repeated IDs/stages, negative intervals, suppressed records
and missing shutdown summaries remain visible. Exchange-to-receive is explicitly an unbounded
source-clock offset and has no percentile. Identity edges are summarized separately with
missing-parent, fan-in/fan-out and receive-bound coverage. See
[`docs/operations/latency-anatomy.md`](../docs/operations/latency-anatomy.md) for stage semantics and
the compatible-clock end-to-end harness.

## Profiling and verification

```sh
cmake -S bench -B backend/build/v2-asan -DARRAKIS_SANITIZER=address-undefined
cmake --build backend/build/v2-asan --parallel 4
ctest --test-dir backend/build/v2-asan --output-on-failure
cmake -S bench -B backend/build/v2-tsan -DARRAKIS_SANITIZER=thread
cmake --build backend/build/v2-tsan --parallel 4
ctest --test-dir backend/build/v2-tsan --output-on-failure
# On a Linux perf worker, with a Linux-built benchmark binary and debug symbols:
bench/profile.sh /local/profile -- /path/to/arrakis-stream-benchmark --transport kafka --events 100000 --rate 100000
```

Optional `FLAMEGRAPH_DIR` points to a supplied FlameGraph checkout; the script records its revision.
macOS returns skip status rather than pretending to collect Linux perf evidence. A Linux profile,
flame graph, and the top three measured CPU/latency causes remain open. The new hosted sanitizer
workflow is configured but has not been run on GitHub in this session. Local sanitizer results
cover the harness; they do not imply all services and broker paths were sanitizer-instrumented.

The startup fix uncovered during reproduction initializes missing group offsets during eager
assignment, not with a seek after `auto.offset.reset=error` has stopped the partition. Retained
committed offsets are checked before assignment and on later offset reset. Revocation performs no
auto commit. Callback exceptions become poll diagnostics rather than escaping a C callback.
The existing broker-backed recovery suite verifies new groups, revoked-partition commit fencing,
expired offsets (including physical segment retention), queue pressure and durable spool replay:

```sh
bash backend/tests/kafka_commit_rebalance_integration.sh \
  "$PWD/backend/build/release/market-stream-fixture" "$PWD/backend/build/release/market-ingestion"
```

See `results/2026-12-03-checks/kafka-recovery.log` and the generated trial summary for this session's
evidence. These checks do not replace Phase 3's randomized crash trials or Beam oracle.

## Recorded synthetic trials

The [generated summary](results/2026-12-03-summary.md) comes from:

```sh
bench/summarize.sh bench/results/2026-12-03-legacy-trial-{1,2,3}/result.json \
  bench/results/2026-12-03-open-loop-trial-{1,2,3}/result.json
bench/stages.sh bench/results/2026-12-03-open-loop-trial-3/result.json
```

The [stage table](results/2026-12-03-stages-trial-3.md) shows the combined transport interval
accounting for most observed completion latency in that run. It is not a perf-derived CPU
attribution. These short trials reproduce the historical **scope**, not the historical machine
state, payload or latency percentiles. The scheduled-arrival workload is rate-limited; its
completed rate is not maximum throughput. No new resume capacity claim is made.
See the [startup incident note](../docs/kafka-offset-initialization-2026-12-03.md) for the failure
uncovered during reproduction.
