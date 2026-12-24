# Hybrid checkpoint, replay, and dedup model

This is a bounded TLA+ model of the opt-in `ARRAKIS_BAR_AGGREGATION_MODE=hybrid` path. It checks a protocol abstraction; it does not prove PostgreSQL, librdkafka, Kafka, or C++ implementations correct.

## Run it

The runner uses the pinned TLC v1.8.0 release jar and Java 21, with fixed `-workers 2` and `-seed 1`. It runs every top-level `.cfg`, writes a separate log per config, and directs TLC state files under that run's `formal/results/<run-id>/` directory.

```sh
formal/run_tlc.sh
```

The jar at `formal/tools/tla2tools.jar` has SHA-256 `05d7411488abe0abaa2a9f6c8cbb2a1cfa5003e25775b3b8e4c80999bb32f63e` and is intentionally not tracked. The root `.gitignore` ignores the pinned jar and legacy TLC output under `formal/states/`.

## Precisely scoped exactly-once-style invariant

The model does not claim end-to-end or global exactly-once delivery. Its finite hybrid-path safety claim is the following conjunction, checked at every reachable state and at completed/reconciled states:

```tla
ReadCommittedOutputsAtMostOnce ==
  \A e \in {kafkaOutputs[i] : i \in 1..Len(kafkaOutputs)} :
    Cardinality({i \in 1..Len(kafkaOutputs) : kafkaOutputs[i] = e}) <= 1

Completed ==
  owner \in Actors /\ owner \in alive /\ phase[owner] = "ready" /\
  pgNext = Len(InputLog) /\ kafkaNext = pgNext /\ published = outbox

ExactlyOnceStyleAtQuiescence ==
  Completed =>
    /\ \A e \in OutputIdUniverse :
         OutputCount(e) = IF e \in FailureFreeOutputs THEN 1 ELSE 0
    /\ \A o \in Offsets :
         (o < pgNext) = (disposition[o] \in DispositionNames)
    /\ \A id \in EventIdSet : pgBars[id] <= 1
```

In words: each primary-bar contribution keyed by captured occurrence ID is counted at most once in the PostgreSQL state; every PostgreSQL-checkpointed input offset has one disposition; and once PostgreSQL, Kafka's committed group offset, and the PostgreSQL outbox mark are reconciled, the physical `read_committed` output records have exactly the same per-ID multiplicities as a failure-free fold of the selected input fixture. At all intermediate states, the output sequence is checked for duplicate physical committed output IDs. `FailureFreeOutputs` is calculated by the pure recursive `RefRun` fold in the spec; it is not a hard-coded expected set.

This guarantee is limited to deterministic output IDs and the chosen bounded fixtures. It does not establish byte equality, ordering across partitions, all-log behavior, nor end-to-end exactly-once delivery to arbitrary downstream consumers.

### PostgreSQL and Kafka boundary

They are **not one atomic transaction**. A PostgreSQL transaction writes the checkpointed next offset, exact occurrence/digest ledger, one admission disposition, aggregation state, and durable outbox intent together. A separate Kafka transaction writes pending output records and the consumed next offset together. There can therefore be a recovery interval where PostgreSQL is ahead of Kafka or where Kafka committed but PostgreSQL has not yet marked the outbox rows.

In per-record mode, the unique identity insert in the PostgreSQL checkpoint transaction decides admission. If that insert finds an existing occurrence, the transaction rolls back; the aggregator restores its speculative in-memory projection from the last committed checkpoint before recording the duplicate disposition and advancing the source offset. In batch mode, the exact ledger is checked before the projection changes, and an exact in-batch identity index resolves repeats in the uncommitted buffer. Bloom results remain hints and never suppress an occurrence without an exact ledger decision.

The modeled reconciliation closes that interval by comparing the durable frontiers. If PostgreSQL is ahead (`kafkaNext < pgNext`), the current owner replays the unmarked output intent and commits it with the Kafka group offset in one Kafka transaction. If Kafka has already committed the matching next offset, recovery marks the outbox intent in PostgreSQL without resending it. This relies on the real path's stable per-partition `transactional.id` fencing old producers, `read_committed` consumers, and PostgreSQL owner-epoch plus prior-offset compare-and-swap checks.

Code mapping: the hybrid publish/send-offset/commit sequence and stable transactional ID are in [`main.cpp`](../backend/services/bar_aggregator/src/main.cpp#L395); Kafka transactional ID setup and `read_committed` configuration are in [`kafka.cpp`](../backend/src/kafka.cpp#L154); exact occurrence lookup and checkpoint fencing/CAS are in [`postgres.cpp`](../backend/libs/database/src/postgres.cpp#L791) and [`postgres.cpp`](../backend/libs/database/src/postgres.cpp#L909); the occurrence ledger, active trade state, output links, and checkpoint tables are introduced in [V015](../backend/migrations/V015__create_market_aggregation_checkpoints.sql), with recovery provenance in [V016](../backend/migrations/V016__persist_bar_recovery_provenance.sql), watermark candidates in [V017](../backend/migrations/V017__persist_watermark_candidate_state.sql), and per-offset dispositions in [V018](../backend/migrations/V018__persist_aggregation_admission_dispositions.sql).

The existing [`stream-delivery-semantics.md`](../backend/docs/stream-delivery-semantics.md) says neither the legacy nor hybrid path has a global exactly-once guarantee and describes PostgreSQL/Kafka as separate durability domains. That is consistent with the scoped invariant above. Its earlier generic “implemented boundary is at least once” paragraph and “crash after Kafka flush ... can still duplicate” statement are historically framed as the v1 path; if read as applying to the current hybrid transaction-and-offset path, they are broader than the current hybrid recovery description and should be clarified by the document owner. This model does not edit that delivery-semantics document.

## Model structure and fault coverage

`HybridCheckpointReplay.tla` has two process instances (`old` and `new`). Takeover changes the PostgreSQL owner epoch and local lease for the new owner while leaving the old process alive. A paused old process can still attempt a checkpoint or Kafka transaction; the real-mode guards represent PostgreSQL owner-epoch fencing, prior-next-offset CAS, and Kafka `transactional.id` producer fencing separately. Crashes can happen at any step, including while recovering, up to `MaxCrashes = 2`; restart and takeover are separate transitions. The epoch is a small finite abstraction so the reachable graph remains bounded.

The two fixture configs cover a repeated occurrence ID and out-of-order event times. The model includes candidate watermark advancement, late disposition, finalized window output intent, exact identity dedup, a nondeterministic Bloom hint (positive or negative independently of the ledger), PostgreSQL checkpoint/outbox state, physical Kafka output appends, Kafka group offsets, and outbox marks. The no-failure output oracle is recomputed for each fixture.

`FairSpec` adds weak fairness for processing/checkpoint/Kafka/reconciliation work and for restart/takeover. The liveness config checks:

- `RecoveryProgress`: if PostgreSQL is ahead of Kafka, Kafka's committed next offset eventually catches up.
- `Termination`: the Kafka next offset and outbox marks eventually reach the final PostgreSQL checkpoint.

These liveness checks assume the modeled fair actions continue to receive execution. They do not model broker or database outages of unbounded duration.

The replay model now also tracks the volatile `consumerNext` position. `AbortAndRewind` represents an
abortable Kafka transaction after the PostgreSQL checkpoint has committed: it resets the read
position to `kafkaNext`, while leaving the PostgreSQL projection and outbox unchanged. The normal
`KafkaTransaction` action then replays the PostgreSQL-ahead outbox and commits the checkpointed
offset. `ConsumerPositionWithinDurableFrontiers` checks `kafkaNext <= consumerNext <= pgNext` at
every state. This models the in-process abort/rewind/reconciliation path without changing the
PostgreSQL/Kafka durability boundary.

## Bounded checkpoint batch model

`HybridCheckpointBatch.tla` is a second, deliberately small protocol model of the opt-in batch path.
Its fixture is `A, A, B`, with `BatchSize=2`; crashes are enabled after every buffered record and
after the PostgreSQL and Kafka commit boundaries. A crash while reading clears the volatile batch
and resumes at the last PostgreSQL checkpoint. A crash after PostgreSQL commit recovers the durable
outbox and reconciles the Kafka offset/output transaction before reading again. The model checks
that each occurrence is counted at most once, uncommitted records have no durable dispositions,
and completed output matches the failure-free fold.

`HybridCheckpointBatch-IgnoreIntraBatchDedup.cfg` deliberately mutates the decision rule to ignore
the current batch's occurrence set. TLC must find `NoOccurrenceDoubleCount` for the repeated `A` in
the first batch. This bounded model abstracts the PostgreSQL transaction and Kafka transaction as
atomic actions and complements, rather than replaces, the larger fence/reconciliation model above.

## Concurrent worker protocol model

`HybridConcurrentWorkers.tla` models two partitions assigned to two partition-affine workers. Each
worker has a bounded FIFO, and a full queue can retain one polled record for its partition while
pausing further polls there. Draining the retained record resumes that partition. Records carry the
assignment epoch captured by the poller; the serial committer can finish only with that epoch, and a
stale transaction is discarded for replay. Rebalance clears volatile queues and processed tails back
to the committed prefix. The model checks per-partition order, bounded queues and retained slots,
captured-epoch commits, and independent partition progress. The fixture uses queue capacity 2 and
three records so it exercises the retained-slot transition. `HybridConcurrentWorkers-OutOfOrder.cfg`
mutates the worker to take the queue tail; TLC must report `PerPartitionProcessingOrder`.

This is a small scheduling model, not a proof of the C++ threads or librdkafka's consumer-group
metadata handoff. The finite model wraps assignment epochs between two values and abstracts worker
processing and Kafka transactions as atomic actions. PostgreSQL recovery, fencing, and output
reconciliation continue to be checked in the existing `HybridCheckpointReplay` configurations. The
new protocol uses the single-committer choice documented in
[consumer-concurrency-design.md](../docs/operations/consumer-concurrency-design.md).

## Deliberate mutation configs

Each mutation config is expected to fail TLC and is treated as a successful test of the corresponding checker:

- `NoExactIds`: the duplicate occurrence is admitted a second time; `NoOccurrenceDoubleCount` fails.
- `TrustNegativeBloom`: a possible Bloom false negative skips exact verification; `NoOccurrenceDoubleCount` fails.
- `NoPgFence`: a prepared old process can commit after takeover; `NoStalePgCommit` fails.
- `NoKafkaFence`: a stale producer can commit after takeover; `NoStaleKafkaCommit` fails.
- `DuplicateKafka`: the committed output sequence contains a repeated output ID; `ReadCommittedOutputsAtMostOnce` fails.
- `HybridCheckpointBatch-IgnoreIntraBatchDedup`: same-batch repeat is admitted twice; `NoOccurrenceDoubleCount` fails.

These counterexamples are intentional model mutations, not reported implementation defects. Any counterexample in the real config is an unexpected finding and must be mapped to the corresponding implementation boundary before drawing conclusions.

## TLC results

The latest reproducible full run is [`results/20261206T192810Z/`](results/20261206T192810Z/), with `run.meta`, per-config console logs, TLC summaries, and state metadirs. TLC v1.8.0, Java `21.0.11`, macOS ARM64, two workers, seed `1`. State counts include the exhaustive finite graph for successful safety configurations; mutation counts stop at their first counterexample.

| Configuration | Result | States / depth / runtime |
|---|---|---|
| `HybridCheckpointReplay.cfg` | Passed | 116,859 generated; 39,559 distinct; depth 25; <1s |
| `HybridCheckpointBatch.cfg` | Passed | 63 generated; 38 distinct; depth 12; <1s |
| `HybridCheckpointBatch-IgnoreIntraBatchDedup.cfg` | Expected counterexample: `NoOccurrenceDoubleCount` | 9 generated; 8 distinct; depth 5; <1s |
| `HybridCheckpointReplay-FixtureOutOfOrder.cfg` | Passed | 208,219 generated; 70,419 distinct; depth 29; 1s |
| `HybridCheckpointReplay-Liveness.cfg` | Passed (`RecoveryProgress`, `Termination`) | 116,859 generated; 39,559 distinct; depth 25; 3s |
| `HybridCheckpointReplay-NoExactIds.cfg` | Expected counterexample: `NoOccurrenceDoubleCount` | 1,163 generated; 583 distinct; depth 7; <1s |
| `HybridCheckpointReplay-TrustNegativeBloom.cfg` | Expected counterexample: `NoOccurrenceDoubleCount` | 1,296 generated; 648 distinct; depth 7; <1s |
| `HybridCheckpointReplay-NoPgFence.cfg` | Expected counterexample: `NoStalePgCommit` | 36 generated; 27 distinct; depth 3; <1s |
| `HybridCheckpointReplay-NoKafkaFence.cfg` | Expected counterexample: `NoStaleKafkaCommit` | 282 generated; 152 distinct; depth 5; <1s |
| `HybridCheckpointReplay-DuplicateKafka.cfg` | Expected counterexample: `ReadCommittedOutputsAtMostOnce` | 42,992 generated; 14,726 distinct; depth 14; <1s |
| `HybridConcurrentWorkers.cfg` | Passed | 78,989 generated; 17,494 distinct; depth 31; <1s |
| `HybridConcurrentWorkers-OutOfOrder.cfg` | Expected counterexample: `PerPartitionProcessingOrder` | 36 generated; 21 distinct; depth 4; <1s |

## Remaining modeling limits

- One partition, one ordered source log, a finite fixture universe, small times/windows, two process instances, at most two crashes, and bounded takeovers/restarts. No consumer-group concurrency across partitions or SQL transaction interleaving is modeled.
- The PostgreSQL transaction is atomic by construction. Isolation, disk durability, connection-loss rollback, CAS SQL behavior, and actual migration constraints are not checked against a live database.
- Kafka transactions are abstract atomic appends of output IDs plus a group next offset. Broker transaction timeout, fencing error timing, retries, ambiguous commit responses, replication, and actual `read_committed` filtering are not simulated.
- Output payload bytes, hashes, ordering, per-output source links, bar values, hierarchical 1m/5m aggregation, configuration fingerprints, retention bounds, malformed records, capacity limits, and downstream consumer idempotency are omitted.
- The Bloom bit is a nondeterministic hint, not a concrete bitset/FPR model. It allows both false positives and false negatives to expose the consequence of trusting a negative result.
- The output oracle follows the simplified watermark/window logic used in this spec and does not model receive-clock domains, idle-symbol behavior, or every implemented watermark policy.

The results support review of this checkpoint/replay abstraction. They do not upgrade the production delivery guarantee beyond the documented hybrid semantics.
