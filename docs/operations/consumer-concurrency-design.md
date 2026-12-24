# Hybrid aggregator concurrency design

## Checkpoint 1 — design before implementation (2026-12-06)

The existing hybrid loop is the compatibility baseline. Concurrency is opt-in and the unset/default
configuration continues to run its existing single-threaded poll, aggregation, PostgreSQL checkpoint,
and Kafka transaction sequence.

The concurrent path uses one poll thread, a fixed number of partition-affine workers, and one Kafka
transaction committer. The poll thread remains the sole owner of the `KafkaConsumer`: it polls,
observes assignments, captures the consumer-group metadata associated with each dispatch, and pauses
or resumes assigned partitions. A deterministic `partition -> worker` function keeps each
partition's input records in FIFO order on one worker. Each worker owns its `HybridPartitionState`
objects and a PostgreSQL connection/pool configured for one connection. The worker performs parsing,
aggregation, and the PostgreSQL checkpoint transaction, then sends a bounded commit request to the
committer. The committer owns transactional Kafka producers (one stable producer identity per input
partition, as in the current code) and serializes each output-plus-offset Kafka transaction. It marks
the PostgreSQL outbox published only after the Kafka transaction commits.

This is option (b): one committer serializes Kafka transactions. It avoids sharing a transactional
producer between workers and retains the existing per-partition `transactional.id` fencing boundary.
Commit requests carry an immutable group-metadata snapshot captured on the poll thread; workers and
the committer never query or operate the consumer. Commits remain independent by input partition,
although the Kafka transaction stage is serialized. The PostgreSQL and Kafka durability domains
remain separate and are reconciled by the existing checkpoint/outbox recovery procedure.

The poll-to-worker transport starts as a mutex/condition-variable bounded FIFO. Queue capacity is
fixed at startup. If a worker queue is full, the poll thread pauses that Kafka partition and retains
the already-polled record in a bounded one-record-per-paused-partition dispatch slot. It continues
polling other partitions so group heartbeats and callbacks continue. Once it enqueues the retained
record, it resumes that partition. Thus the maximum retained input is bounded by worker queue
capacities plus at most one Kafka record per assigned partition. No lock-free queue is introduced
without contention evidence. A native queue microbenchmark will report operations/second and p50/p95/
p99 enqueue-to-dequeue latency so a later Docker comparison can be made.

On revoke, the poll callback stops dispatch to revoked partitions, workers finish already accepted
records and their PostgreSQL/Kafka commit handshakes, and any uncommitted batch tail is discarded for
replay before the callback returns. Assignment initializes worker-owned state through the existing
checkpoint recovery path. Shutdown uses the same quiesce-and-join discipline. A callback must not
wait for work that requires the poll thread to resume polling; the implementation therefore needs an
explicit captured-metadata commit handoff and a bounded quiesce protocol.

## Invariants to preserve

- Input order is FIFO within each partition; cross-partition execution order is unspecified.
- PostgreSQL checkpoint/outbox transitions remain atomic within PostgreSQL and retain owner-epoch
  and prior-offset fencing.
- The Kafka output append and consumed next-offset remain in one Kafka transaction.
- Per-partition producers keep stable, partition-scoped transactional IDs; a replacement producer
  fences the prior owner.
- A PostgreSQL checkpoint ahead of Kafka replays its pending outbox; Kafka ahead of PostgreSQL still
  fails closed.
- Exact PostgreSQL occurrence identity remains authoritative; Bloom results remain hints.
- Backpressure never drops a polled record, blocks the poll loop indefinitely, or permits a later
  offset from that partition to pass the retained record.
- On rebalance, revoked work is either fully checkpointed and Kafka-committed before callback return,
  or discarded from volatile state and replayed from the last committed offset.

## Planned measurement

The later Docker benchmark will compare workers `{1,2,3,6}` crossed with `per_record` and `batch 32`,
using `bench/latency_anatomy.sh`'s open-loop offered-rate steps and predeclared sustainability rule.
Each configuration also gets a SIGKILL/recovery check through the existing fault harness hooks. This
task prepares the script only; no Docker benchmark is run here. Results will be recorded only after
that run, with measured throughput and p50/p95/p99 latency, queue depth/pause time, and recovery
assertions. The initial bottleneck evidence is one serial aggregator thread at roughly 10% of one
core, with durable I/O waits and a sustainable rate around 270 trades/s (peak around 474/s) in batch
32; it motivates this experiment but is not evidence that concurrency improves throughput.

## Implementation checkpoint — native preparation (2026-12-06)

The native preparation adds a mutex/condition-variable bounded queue, deterministic partition
affinity dispatch, poll-thread pause/resume callbacks, and a partition quiescence helper. Kafka now
exposes a move-only consumer-group metadata snapshot and partition pause/resume calls. Focused tests
cover bounded capacity, retained-record behavior when dispatch capacity is exhausted, pause/resume,
per-partition FIFO ordering across three workers, randomized aggregation-output parity, and quiescence.
The TLA+ concurrent-worker model and ordering mutation also pass their expected checks.

The production opt-in runtime is not yet connected. `run_hybrid_aggregation` still executes its
existing single-threaded poll/aggregate/checkpoint/commit loop, does not read
`ARRAKIS_HYBRID_WORKERS`, and does not call the new pause/resume or metadata-snapshot APIs. Worker-
owned PostgreSQL pools, worker state ownership, commit handoff, and rebalance callback drain/replay
are therefore design targets, not implemented behavior. The prepared Docker sweep refuses a real
run unless the built aggregator contains worker-mode support. No throughput or recovery result is
claimed from this preparation.

## Implementation checkpoint — runtime audit (2026-12-06)

The current hybrid loop has direct consumer calls in partition initialization, the transactional
commit path, abort-and-rewind recovery, and the stale-record skip path. Record processing and batch
flush also close over the same partition-state map and PostgreSQL pool. A safe worker path must
therefore route offset-state queries and seeks back through the poll thread, move only immutable
consumer-group metadata into commit requests, and give each worker its own partition map and
single-connection pool. The normal one-worker branch is left unchanged while those seams are
introduced. The Kafka rebalance callback currently has no service hook; it only updates the shared
assignment epoch and performs initial-offset validation. Any concurrent implementation must add a
nonblocking revoke notification and let already durable PostgreSQL checkpoint/outbox state be
reconciled after replay, rather than waiting inside the C callback for poll-dependent work.

## Implementation checkpoint — native verification and remaining work (2026-12-06)

No production concurrency code was wired in this pass. `run_hybrid_aggregation` and its default
single-threaded behavior remain unchanged. `ARRAKIS_HYBRID_WORKERS` and a queue-capacity environment
variable are not read by the binary; there is no concurrent commit handoff, worker-owned
PostgreSQL pool/state, revoke drain/discard protocol, or concurrency metric series yet. The prepared
`bench/consumer_concurrency.sh` script already contains a real-run binary guard and its `--dry-run`
completed without creating artifacts; it still rejects this binary because the worker environment
variable is absent from the executable.

Native verification of the existing tree completed: `v2-verify` built and `ctest -E integration`
passed 30/30; `v2-asan-core` built and the same selection passed 30/30 with
`ASAN_OPTIONS=detect_container_overflow=0 PROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT=1`; and
`v2-tsan-core` built and the same selection passed 23/23 with
`PROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT=1`, with no TSan reports. These suites exercise the
prepared bounded dispatcher, ordering/parity checks, and quiescence helper, not a production worker
runtime. `formal/run_tlc.sh` passed the unchanged `HybridConcurrentWorkers` model (605 generated,
180 distinct states, depth 17) and observed its expected out-of-order mutation counterexample (21
generated, 14 distinct states, depth 4); this is not evidence that an unwired runtime conforms to
the model. No Docker command or real benchmark was run.

## Implementation checkpoint — Slice A poll-thread command boundary (2026-12-06)

`backend/services/bar_aggregator/src/main.cpp:425-434` now captures an immutable assignment epoch,
partition set, and move-only Kafka group-metadata snapshot on the poll thread. The record path at
`backend/services/bar_aggregator/src/main.cpp:925-1432` is invoked through
`process_hybrid_partition_record(record, snapshot, partition_state, processor)`. That unit performs
trade parsing, ledger admission, aggregation, PostgreSQL persistence, and returns explicit
`SeekTo`/`CommitRequest` commands; `execute_commands` applies them on the poll thread. Startup
recovery and offset-state queries remain poll-thread work. Transactional offsets now use the captured
metadata overload, and abort recovery emits a distinct `Rewind` command. Batch flush persists and
returns its commit request before the poll thread publishes it, preserving per-record and batch-32
ordering in the single-thread runtime.

The command types and dispatcher seam are in
`backend/services/bar_aggregator/include/arrakis/bar_aggregator/hybrid_commands.hpp:18-89`. Randomized
fake-based operation-order parity and stale-snapshot checks are in
`backend/services/bar_aggregator/tests/concurrent_dispatch_test.cpp:167-246` (2,000 generated record
cases). Verification: the focused concurrency executable passed 8/8; `v2-verify` with
`ctest -E integration` passed 30/30; the ASan core build passed 30/30 with the requested
`ASAN_OPTIONS` and protobuf setting; and the TSan core build passed 23/23 with the protobuf setting
and no race reports. No Docker or real benchmark command was run. This checkpoint only covers the
default single-thread command path; worker runtime, real pause/resume wiring, service-level worker
tests, metrics, TLC conformance, and the benchmark guard remain outstanding.

## Implementation checkpoint — Slice B opt-in worker runtime (2026-12-06)

`backend/services/bar_aggregator/src/main.cpp:418-425` reads `ARRAKIS_HYBRID_WORKERS`: unset or
`1` selects the existing single-thread path, while `2` through `6` enables the concurrent path;
other values fail startup with a configuration error. `ARRAKIS_HYBRID_WORKER_QUEUE_CAPACITY` is a
positive queue capacity with default `64` records per worker queue. The parser is in
`backend/services/bar_aggregator/include/arrakis/bar_aggregator/concurrent_dispatch.hpp:25-61`.

For concurrent mode, the poll thread remains the only `KafkaConsumer` owner. It caches group metadata
until the assignment epoch or partition set changes (`main.cpp:602-622`), creates one single-connection
PostgreSQL pool per worker (`main.cpp:489-500`), and routes consumer operations over a bounded poller
action queue. Partition-affine FIFO workers process the Slice A unit; a single serial committer owns
transactional producers and publishes outbox outputs with the record's captured group metadata
(`main.cpp:858-903`, `main.cpp:1159-1293`). Bounded dispatch pauses a full partition, retains one
record for that partition, continues polling others, and resumes after enqueue
(`concurrent_dispatch.hpp:158-222`, `main.cpp:1314-1376`). If the retained slot is exhausted, the
process fails closed so Kafka can replay.

Assignment-epoch changes stop admission to stale work, service accepted completions and poller actions,
and drain for at most 10 seconds before volatile state is discarded for replay
(`main.cpp:1378-1408`). Worker or non-abortable committer failures fail closed. Abortable Kafka
transaction failures keep the existing bounded abort-and-rewind/reconciliation flow and send offset
queries and seeks through the poller queue (`main.cpp:792-847`). The 30-second no-progress guard
remains at `main.cpp:1552-1568`; shutdown drains for at most 30 seconds and RAII joins every worker
and committer thread (`main.cpp:1453-1484`, `main.cpp:2118-2158`).

Native verification recorded for this runtime checkpoint passed: `v2-verify` 30/30,
`v2-asan-core` 30/30 with the requested ASan and protobuf settings, and `v2-tsan-core` 23/23 with
the protobuf setting and no TSan reports. Docker integration and real benchmark runs remained
deferred.

## Implementation checkpoint — Slice C tests, metrics, model, and benchmark guard (2026-12-06)

Concurrent metrics now expose `arrakis_hybrid_worker_queue_depth{worker="i"}`,
`arrakis_hybrid_paused_partition_count`, `arrakis_hybrid_partition_pause_seconds_total`, and
`arrakis_hybrid_committer_queue_depth` (`main.cpp:1147-1157`, `main.cpp:379-415`). Fake-based
GoogleTests cover worker configuration, queue bounds and pause/resume, retained-slot exhaustion,
worker/committer failures, poller rewind routing, assignment-metadata caching, in-flight revoke
quiescence, graceful join, per-partition order, and randomized output parity for worker counts 2, 3,
and 6 in `per_record` and batch-32 modes. The service-level synthetic aggregation parity case is at
`backend/services/bar_aggregator/tests/concurrent_dispatch_test.cpp:569-701`; the complete target has
15 GoogleTests.

`formal/HybridConcurrentWorkers.tla` now models the bounded queues, retained slot and pause/resume,
captured assignment epochs, serial committer, stale-commit discard, replay after rebalance, and the
out-of-order mutation. `formal/run_tlc.sh` passed on 2026-12-06; the concurrent model explored 78,989
generated and 17,494 distinct states at depth 31, and its deliberate out-of-order mutation produced
the expected `PerPartitionProcessingOrder` counterexample. The latest run and preserved counterexample
artifacts are documented in `formal/README.md:121-138`.

The real-run guard in `bench/consumer_concurrency.sh:133-140` now checks for both worker environment
variables and the committer-depth metric in the binary. `bash bench/consumer_concurrency.sh --dry-run`
passed and confirmed that no Docker commands or benchmark artifacts were created. No Docker
integration test or real throughput/latency benchmark was run.

Final native verification after the last code change: `v2-verify` passed `ctest -E integration`
30/30; `v2-asan-core` passed 30/30 with
`ASAN_OPTIONS=detect_container_overflow=0 PROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT=1`; and
`v2-tsan-core` passed 23/23 with `PROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT=1`. The 15-test
concurrency GoogleTest executable passed in all three builds, including under TSan with zero race
reports. Once the pinned Docker host is free, rerun the seven excluded CTest integration targets:
`arrakis_aggregation_checkpoint_api_integration`,
`arrakis_news_prediction_service_integration`,
`arrakis_kafka_commit_rebalance_integration`,
`arrakis_market_ingestion_ack_boundary_integration`, `arrakis_news_inference_integration`,
`arrakis_news_enricher_recovery_integration`, and
`arrakis_research_signal_persistence_integration`. Then run the Docker consumer-concurrency/fault
campaign before claiming runtime recovery or benchmark measurements.
