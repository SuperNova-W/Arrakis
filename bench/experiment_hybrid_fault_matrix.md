# Hybrid recovery fault matrix

`experiment_hybrid_fault_matrix.sh` runs actual local service processes against one isolated Docker Compose Kafka/PostgreSQL stack. Each trial gets a unique stream incarnation and event-time range while reusing a single one-partition input topic. The source-topic log-end offset is used only as the next seek boundary; committed output counts come from `read_committed` protobuf consumers.

The trial seed selects an output-bearing SIGKILL point: before PostgreSQL checkpoint commit, after PostgreSQL checkpoint commit but before the Kafka transaction, or after the Kafka transaction commits but before PostgreSQL marks the outbox rows. Each fixture also includes identical source-occurrence redeliveries, a process restart, a source monotonic clock-domain transition, a feed-idleness promotion, and a late trade. The C++ production `BarAggregator` generates the canonical bar expectation. The final Kafka audits check unique bar event IDs and exact original protobuf bytes in late-trade outputs.

Set `BROKER_RESTART_EVERY` to a positive value to restart the isolated broker during the active consumer's first process. The harness waits for Kafka health, republishes an identical source occurrence, and requires the consumer checkpoint to advance before continuing to the selected SIGKILL point. This exercises broker reconnect and duplicate handling while keeping the database and source topic intact. It is a broker restart test, not a network partition test.

Run a small matrix first, then increase the bound as resources allow:

```sh
./bench/experiment_hybrid_fault_matrix.sh \
  experiments/results/2026-12-04-hybrid-fault-matrix-smoke 3 2026120400

# Repeat with one broker restart in every trial:
./bench/experiment_hybrid_fault_matrix.sh \
  experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart 3 2026120500 1
```

The maximum accepted trial count is 1,000. The manifest reports the observed elapsed time for the selected count. This matrix measures recovery correctness and process-fault cost; it is not a throughput or steady-state capacity benchmark. It uses one shared-host local broker and PostgreSQL container, not physical homelab nodes.

`arrakis-kafka-late-batch-audit` is built by the standalone `bench/kafka_audit` CMake project. It consumes late outputs using `read_committed` isolation and checks each source occurrence, deterministic output ID, source offset, reason, finalization window, watermark, and byte-for-byte original normalized-trade payload.

## Bounded chaos extension (implemented, not executed)

The runner accepts `--dry-run` before the new artifact path. Dry-run prints the planned Compose scope,
cleanup and audits without creating the artifact directory or contacting Docker. Optional bounded
chaos controls are:

- `CHAOS_NETWORK_CYCLES=1..5`: during trial 1, disconnect and reconnect only that run's Kafka
  container from the network discovered on that container. Both container and network Compose
  project labels must match the runner's unique project before the fault is allowed. Each cycle is
  followed by a broker API health check. The EXIT/INT/TERM trap reconnects the container if needed.
- `CHAOS_OUTAGE_MS=1..5000`: duration of each network disconnect (default 500ms).
- `CHAOS_DUPLICATE_COUNT=1..1000`: number of seeded identical source-occurrence redeliveries in
  each trial (default 0 preserves the existing seeded 1..20 count).
- `CHAOS_CLOCK_SKEW_MS=1..4000`: subtracts the configured offset from `source_receive_monotonic_ns`
  for the generated `source-clock-two` records, preserving monotonic order within that domain while
  widening the clock-domain rebase. It does not change the event timestamps or consumer wall clock.

The existing three output-bearing SIGKILL boundaries remain selected exactly as before; this
extension does not add trials to the saved 14-trial evidence. All PostgreSQL, C++ expected-bar,
`read_committed` bar, and exact late-payload audits still run. Cleanup uses only the unique Compose
project and its volumes/network; the partition affects only its labeled Kafka container. These
faults are implemented but not yet executed because Docker was unavailable at this checkpoint.

After Docker is available, the recommended first commands are:

```sh
./bench/experiment_hybrid_fault_matrix.sh --dry-run experiments/results/NEW_FAULT_DRY_RUN 3 2026120400 0
CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 \
  ./bench/experiment_hybrid_fault_matrix.sh experiments/results/NEW_FAULT_CHAOS_RUN 3 2026120400 0
```

The chaos run is 3 SIGKILL trials, with 3 short network partitions during the first trial, 128
duplicate deliveries per trial, and a 4-second source-clock rebase. Based on saved 3-trial (109s)
and 10-trial (265s) runs, allow roughly 2–4 minutes plus Docker image/startup time; it needs one local
Kafka and one PostgreSQL container and the existing build/audit binaries. This is a planning estimate,
not a new measurement. Do not run a larger matrix without an explicit bounded batch plan.

## Recorded process-fault runs

| Artifact | Trials | SIGKILL boundaries | Read-committed bar audit | Read-committed late audit | Elapsed |
| --- | ---: | --- | --- | --- | ---: |
| `experiments/results/2026-12-04-hybrid-fault-matrix-smoke-v1` | 3 | 1 each at the three listed boundaries | 3 unique, 0 duplicate IDs | 3 exact payloads | 109 s |
| `experiments/results/2026-12-04-hybrid-fault-matrix-10-v1` | 10 | 3 before PG commit, 4 after PG/before Kafka, 3 after Kafka/before PG mark | 10 unique, 0 duplicate IDs | 10 exact payloads | 265 s |
| `experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5` | 1 | Before PG commit, plus active-consumer Kafka restart and duplicate replay | 1 unique, 0 duplicate IDs | 1 exact payload | 76 s |

All 14 SIGKILL trials exited with status 137 and passed their PostgreSQL, C++ `BarAggregator`, checkpoint, and recovery comparisons. The broker-restart trial also verified that the active consumer recovered and checkpointed an identical replay; Bloom positive/miss counters were recorded as telemetry, while the PostgreSQL exact identity ledger confirmed duplicates. The workload and one-broker/one-PostgreSQL topology are synthetic and local. Packet-level network partitions remain untested. At the 10-trial batch's observed 26.5 seconds per trial, 1,000 sequential trials would take about 7.4 hours before setup. That larger count was not run.
