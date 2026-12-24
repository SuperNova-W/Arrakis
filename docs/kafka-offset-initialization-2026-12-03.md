# New consumer groups stalled during baseline reproduction

## Impact and discovery

A fresh-topic synthetic baseline could not finish warmup. Kafka contained the published records,
but a new consumer group failed its initialization. The old harness retained the consumer-thread
exception while the publishing thread waited for warmup, then aborted with a joinable thread.
No throughput result from that attempt is valid. The new harness surfaced the underlying diagnostic:
`Kafka initial offset seek: Local: Erroneous state`.

Evidence: `bench/results/2026-12-03-legacy/stderr.txt` and
`bench/results/2026-12-03-kafka-diagnostic/stderr.txt`. These runs used synthetic data on a local
single-broker Docker instance. They were not market capture or production incidents.

## Cause and correction

The wrapper deliberately used `auto.offset.reset=error` to avoid silently skipping retained-data
gaps. Its missing-offset path then tried `rd_kafka_seek_partitions` after the partition had entered
that error state. The installed client rejected the seek at the partition level. Merely checking
the top-level API result would not have been sufficient.

Missing committed offsets are now resolved before starting the partition, in the eager assignment
callback. New partitions start at the retained beginning; existing committed offsets must be inside
the queried retained range. Lookup/assignment failures propagate as poll diagnostics. The callback
never auto-commits on revocation. Offset-reset errors later in consumption still fail closed for
retention gaps. This changes initialization timing, not the platform's at-least-once guarantee.

The separate load harness uses a joining worker, cancellation and a shared failure flag, so failed
warmup no longer waits without exposing the worker error. The historical executable remains for
comparison and is documented as unsafe on exceptional shutdown.

## Verification and remaining risk

The recorded broker suite exercises fresh groups, synchronous owned-partition commits and revoked
partition deferral, committed offsets expired by record deletion and actual segment retention,
bounded queue pressure during broker interruption, and durable ingestion spool replay. Read the
command and logs under `bench/results/2026-12-03-checks/`. Successful synthetic baseline and
scheduled-arrival trials are recorded separately from the initial failures.

This is one reproduced bug and regression suite, not thousands of randomized failures. It does
not establish exactly-once output, provider gap recovery, multibroker availability, arbitrary
network-partition behavior or Beam agreement. Linux perf analysis remains separate work.
