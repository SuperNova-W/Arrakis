# Hybrid checkpoint durability settings

The hybrid aggregator uses PostgreSQL checkpoint transactions before committing
the corresponding Kafka output records and source offset. PostgreSQL and Kafka
are separate durability domains; the order is intentional so PostgreSQL may be
ahead of Kafka and replay its durable outbox.

In per-record mode, admission is decided by the exact occurrence-ledger insert
inside the PostgreSQL checkpoint transaction. If an earlier durable occurrence
already exists, that transaction rolls back; the aggregator restores its
in-memory projection from the prior checkpoint, records the duplicate
disposition, and then advances the source offset. Batch mode checks the exact
ledger before applying a candidate to the buffered projection and also rejects
conflicting identities found in the current batch. Bloom results remain hints
and never suppress a candidate without the exact ledger decision.

The default session setting remains `synchronous_commit=on`. The aggregator
accepts `ARRAKIS_PG_SYNCHRONOUS_COMMIT=on|off|local`, and optional
`ARRAKIS_PG_COMMIT_DELAY_US` (0–100000) and
`ARRAKIS_PG_COMMIT_SIBLINGS` (0–1000). These settings are applied to every
PostgreSQL pool session and the effective server values are logged at startup.
`commit_delay` only affects group commit when PostgreSQL has enough concurrent
transactions; it is not a promise of a fixed delay or an fsync reduction.

`off` is accepted by the setting parser for explicit configuration diagnostics
but is rejected by the hybrid aggregator. PostgreSQL can acknowledge a commit
before its WAL record is flushed, so a PostgreSQL crash can lose the last
checkpoint transaction. Kafka's transaction can then have committed the
matching source offset already. Current recovery explicitly rejects
Kafka-ahead-of-PostgreSQL (`main.cpp` compares `processed_next_offset` with the
committed Kafka offset and fails closed). Reconciliation handles PostgreSQL
ahead-of-Kafka by publishing the outbox, and Kafka-ahead only when the matching
PostgreSQL checkpoint exists and needs its outbox marked. It cannot reconstruct
a lost PostgreSQL checkpoint from a Kafka offset alone. Therefore `off` would
violate the recovery identity invariant and is unsafe for this path.

`local` retains local WAL flush semantics while not waiting for synchronous
standbys. It is suitable only when local PostgreSQL durability is the required
boundary; this service does not claim synchronous-replica durability. No
latency or throughput effect is claimed until the planned Docker measurement is
run with recovery identity checks.

`ARRAKIS_HYBRID_CHECKPOINT_MODE=per_record|batch` selects checkpoint cadence. `per_record` is the
default and retains the existing one-record PostgreSQL checkpoint and Kafka transaction path.
`batch` requires both `ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS` (1–10000) and
`ARRAKIS_HYBRID_CHECKPOINT_MAX_DELAY_MS` (1–60000). The record bound and delay are per assigned
partition. A partition flushes when either bound is reached; a poll timeout is shortened to the
nearest pending deadline so an idle partition does not hold its tail indefinitely. Pending output
intents also trigger an early flush before the bounded Kafka transaction output limit.

The aggregator applies records in Kafka order to its in-memory exact-occurrence view, watermark
candidate, active bars, dispositions, and output intents. The PostgreSQL batch transaction performs
one owner-epoch/prior-offset CAS from the durable frontier before the batch to the batch's final
next offset, then persists all per-offset dispositions, new occurrence ledger rows, retained active
trades, final symbol/watermark state, bars, constituent links, output intents, and output source
frontiers. An occurrence repeated inside the buffered batch is recorded as `exact_duplicate` and
does not re-enter aggregation or advance the watermark. Only after PostgreSQL commits does one Kafka
transaction publish the batch outbox and commit the final source offset; outbox publication marks
follow. PostgreSQL and Kafka remain separate durability domains, not one atomic transaction.

Revocation discards a not-yet-checkpointed in-memory tail and lets Kafka replay it from the previous
committed offset. Graceful shutdown flushes batches for still-assigned partitions. A crash before
the PostgreSQL batch transaction leaves the entire batch for replay; a crash after that commit is
reconciled from the PostgreSQL outbox using the existing Kafka transaction and partition fencing.
`formal/HybridCheckpointBatch.tla` checks the bounded batch/replay abstraction, and its deliberate
`IgnoreIntraBatchDedup` mutation must be caught by TLC.

The later measurement runner is `bench/checkpoint_durability.sh`. It crosses per-record and batch
sizes 8, 32, and 128 with `synchronous_commit=on|local`, uses the open-loop offered-rate steps from
`bench/latency_anatomy.sh`, records PostgreSQL checkpoint transaction p50/p99/p99.9 from monotonic
trace spans, and schedules one existing-hook SIGKILL recovery comparison per batch-size/durability
pair. No durability, throughput, or latency result is claimed until that runner has been executed
and its artifacts reviewed. PostgreSQL `off` remains rejected for hybrid mode.
