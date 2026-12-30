# Native Kafka scale sweep plan (not executed)

The prior CLI logical sweep is invalid for comparison and its rows must not be used. The native C++20
`arrakis-kafka-scale` driver is the intended harness. Run only when Docker is available and a quiet
measurement window has been arranged. The planned sweep reports each trial independently; no
percentiles are summed or averaged across overlapping samples. Compare distributions only after
validity checks, and do not select a winner in this plan.

Each result row must retain: dataset/source label (`synthetic sequence payloads` until a licensed,
local replay dataset is wired in), minimum configured message size and observed payload bounds,
topic partitions, consumer process count, offered rate, warmup and measured event count, runtime,
percentile method/sample count, compression, linger, batch size, host and Docker VM metadata, image
digests, resource limits, and all per-trial validity predicates. The current executable uses
synthetic payloads and nearest-rank `ceil(p*n)` percentiles. It measures scheduled local monotonic
time to consumer receive and producer acknowledgement; it is not the full service path.

## Factors to vary

- Producer batching: `linger.ms` 0, 5, 20; `batch.size` 16,384 and 65,536 bytes.
- Compression: none, lz4, zstd (verify broker/client support before execution).
- Consumers: 1 and 3 processes, constrained so every configured worker gets an assignment.
- Partitions: 3, 6, 12; each trial must prove exact non-overlapping coverage.
- Key skew: uniform keys and a documented hot-key distribution, with the skew seed and key histogram
  recorded. The current native binary does not implement this dimension; add it before claiming a
  skew sweep.
- Backpressure: bounded offered-rate plateaus below, at, and above observed consumer capacity; the
  current tool lacks an explicit queue/backpressure outcome field, so add that instrumentation before
  such claims.

Use at least three independent trials per cell, randomized cell order, a fixed dataset checksum and
environment, and a per-trial timeout derived from planned duration plus a documented margin. Preserve
failed and invalid trials. Report each trial's p50/p95/p99 and sample count, not a sum of percentiles.
This is a plan, not an executed sweep or selected operating point.

When ready, first run the offline predicate test and build, then prepare a new unique artifact path.
The Docker run command must be reviewed for the current environment before execution; it is not
authorized by this document.
