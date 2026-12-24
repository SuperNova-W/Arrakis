# Phase 3 incident snapshot: late-output replay after process crash

**Status:** the state-restoration correction passed a bounded 10-trial synthetic SIGKILL matrix on
2026-12-04. The original defect is resolved for the tested local recovery path; this does not imply
production reliability, a complete completeness denominator, or a verified production data loss.

## Summary and impact

A crash/replay integration test published a dedicated late-trade output, then terminated the
aggregator at the `after_late_publish_before_source_commit` failpoint. The replay test did not
observe a second late output within its 20-second observation period. Investigation found the
checkpoint restored retained IDs without restoring the per-symbol watermark and maximum event-time
state used for late classification. The consistent state/checkpoint fix was then exercised in ten
seeded SIGKILL trials across three Kafka/PostgreSQL fault boundaries. Every trial passed, and the
read-committed audit found ten expected late outputs with the exact original source protobufs and no
duplicate finalized-bar IDs. No live-provider capture or customer/production traffic was involved.

## Timeline

- The local test reached the `after_late_publish_before_source_commit` failpoint, recorded in
  [`bar-late-publish-before-commit.log`](../../bench/results/2026-12-03-capture-checks/backend-integration-attempt3/bar-late-publish-before-commit.log).
- The subsequent replay run is recorded in
  [`bar-late-replay.log`](../../bench/results/2026-12-03-capture-checks/backend-integration-attempt3/bar-late-replay.log).
- The integration attempt timed out without observing the expected second output within 20 seconds.
- The primary implementation review traced the missing replay behavior to restart state restoration:
  retained event IDs were restored, but the per-symbol watermark and maximum event-time state used
  for late classification were not.
- On 2026-12-04, the bounded fault matrix passed ten actual SIGKILL/restart trials. It exercised
  process failure before PostgreSQL checkpoint commit, after PostgreSQL commit but before Kafka
  transaction, and after Kafka transaction commit but before PostgreSQL outbox marking. Every
  trial included an event-time clock-domain transition, idle watermark promotion and a late trade.

## Trigger and root cause

The trigger was a process restart at an output/checkpoint boundary. On restart, the aggregator
needed both its deduplication IDs and the per-symbol event-time frontier to make the same
late/ordinary classification. The checkpoint restored IDs without the watermark and maximum event
time, so replay classification could diverge. The fix restores those fields with the symbol state,
pending outputs and source progress under the checkpoint transaction. The exact ID ledger remains
authoritative when the Bloom hint is enabled.

## Detection

The initial harness failed at the second-output assertion instead of passing silently. The follow-up
matrix injects actual SIGKILL at three selected boundaries and audits bars and late protobufs from
Kafka with `read_committed`, compares persisted bars with the C++/Beam oracle, and checks for
duplicate bar IDs. The 10 seeds are recorded, but ten bounded trials do not establish behavior under
broker loss, retention expiry, multi-partition skew, all checkpoint-corruption cases, or production
load.

## Corrective and preventive work

- Persist and restore per-symbol watermark and maximum event-time together with IDs, windows,
  pending output records and source progress in the checkpoint transaction.
- Keep the source offset behind the durable state/output frontier; retain idempotent output identity
  for duplicate-safe replay.
- Keep the seeded SIGKILL matrix and exact read-committed late-payload audit as a regression test.
- Add follow-up cases for checkpoint corruption/missing fields, more partitions and retention gaps
  before making broader recovery or production-readiness claims.

## Verification state

The fault-matrix manifest reports 10/10 SIGKILL trials passed (all process exit codes 137), three
fault points, ten unique finalized bars, no duplicate committed bar IDs, and ten exact LateTradeEvent
protobufs. It ran on a single local broker and PostgreSQL on a shared Docker host. Run with:

```sh
./bench/experiment_hybrid_fault_matrix.sh \
  experiments/results/2026-12-04-hybrid-fault-matrix-NEXT 10 2026120410
```

The saved [result summary](../../experiments/results/2026-12-04-hybrid-fault-matrix-10-v1/result.txt),
[trial table](../../experiments/results/2026-12-04-hybrid-fault-matrix-10-v1/trial-summary.tsv),
[read-committed late audit](../../experiments/results/2026-12-04-hybrid-fault-matrix-10-v1/read-committed-late-audit.log),
and [evidence checksums](../../experiments/results/2026-12-04-hybrid-fault-matrix-10-v1/evidence.sha256)
support this narrow closure. The old 2026-12-03 failure remains part of the incident history. No
provider data, cloud resources or external service calls were used.

A separate one-trial broker-restart regression also passed. Its
[result](../../experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5/result.txt)
and [trial counters](../../experiments/results/2026-12-04-hybrid-fault-matrix-broker-restart-v5/trial-summary.tsv)
record a SIGKILL/replay run with broker restart, exact duplicate events 2→3, Bloom positive hints
2→3, zero Bloom-negative exact-duplicate misses, one read-committed finalized bar with no duplicate
ID, and one exact late protobuf. This is one bounded restart case, not broad broker-failure
coverage.
