# Streaming experiments

This standalone C++20 target runs diagnostic experiments without changing service defaults. It
links the existing capture container, production Finnhub frame parser/normalizer, and production
BarAggregator. For recorded frames, it parses each raw_frame, preserves the capture occurrence ID
(session:record:frame:trade-index), and uses that occurrence ID as the experiment's input identity.
The parser's content-derived event ID remains a candidate identity for separate reports; equal
hashes from different occurrences are never treated as proof of an exchange duplicate.

## Build and run

    cmake -S experiments -B backend/build/v2-experiments
    cmake --build backend/build/v2-experiments --parallel 4

    # Ordered normalized trade/progress JSONL; provenance is mandatory.
    backend/build/v2-experiments/arrakis-streaming-experiments \
      --input INPUT.jsonl --source synthetic --replay-factor 1 \
      --output RESULT.jsonl --mode sweep

    # Existing versioned capture container; provenance is read from its verified header.
    backend/build/v2-experiments/arrakis-streaming-experiments \
      --capture FILE.arrcap --replay-factor 1 --output RESULT.jsonl --mode sweep

Input JSONL is bounded at 256 MiB and 5,000,000 rows. Trade rows contain type=trade,
occurrence_id, symbol, event_id, event_time_ms, receive_monotonic_ns, price, and volume. Optional
input_ordinal records the original line order. Progress rows contain type=watermark, symbol,
watermark_ms, receive_monotonic_ns, and optional terminal=true. Rows must remain in receive order.
Repeated occurrence IDs are ignored only when their canonical payloads are identical; conflicting
deliveries fail closed. The first occurrence's receive clock is authoritative for policy analysis;
later transport redelivery timestamps are reported separately and do not reset source idleness.

Mode sweep ignores supplied progress rows and generates per-symbol progress according to
`--watermark-policy fixed-lag|feed-idleness`. Fixed-lag advances to max event time seen minus
allowed lateness; this is a baseline policy, not the selected heuristic. Feed-idleness is an
opt-in candidate: after a symbol's canonical first-occurrence receive-clock gap reaches
`--idle-timeout-ms`, it promotes only that symbol to its own maximum observed event time. JSONL
feed-idleness runs must provide `--source-clock-domain`; verified captures use their capture
session ID. Redelivery rows do not change this policy clock. The clock domain is recorded and
assumed shared by symbol; no cross-symbol event-time progress or wall-clock age is inferred.
Watermarks never regress, and a resuming event behind a promoted watermark is emitted to the late
side output. Its threshold and consequences remain an experiment, not a production choice. Both
sweep zero, 0.5 seconds, and increments through 30 seconds by default. Configure
with `--lateness-max-s`, `--lateness-step-s`, and `--canonical-lag-s`.

The sweep runs production BarAggregator with 60-second windows and occurrence-ID identity. It
reports finalized contribution completeness before terminal progress, late side-output counts,
right-censored open windows, and trace delay from the latest contributing receive time to
finalization. The delay quantiles use only windows finalized before terminal progress, matching
the completeness cohort; terminal-EOS flush delays are reported separately. `--terminal-eos true` appends finite end-of-source progress through the latest
observed minute window only after recording the pre-EOS completeness and censoring values; it is
not a paced wait. Trace delay is derived from recorded monotonic deltas, not measured runtime
latency. The dedicated `run_watermark_tradeoff.sh` workload generates 100,000 base occurrences,
1,000 distinct-ID content-hash repeats (101,000 actual unique occurrences), and 2,000 redeliveries
with the same occurrence ID (103,000 physical delivery rows),
disorder, bursts and skew across 16 symbols. C++ produces all numeric statistics and TSV points;
base R only renders the saved TSV as SVG. Artifacts report policy, thresholds, input checksum,
build/environment hashes and offline-trace labeling. This synthetic sweep does not establish
real-feed completeness or select a production operating point.

Mode oracle consumes supplied watermark rows in their original interleaving with trades. Only a
progress record with terminal=true flushes all windows. Use this mode for matching Beam's explicit
watermark TestStream. It emits canonical finalized one-minute bars at
RESULT.jsonl.bars.jsonl.

The dedup diagnostic is deliberately separate from production aggregation. It compares an authoritative exact occurrence-ID set with two diagnostic Bloom layouts: cumulative/no-expiry and a 17-bucket rotating epoch filter. A content-derived candidate hash is counted separately and never makes the decision. Identical repeated deliveries with the same occurrence ID are true delivery replays; same-content rows with distinct occurrence IDs remain valid occurrences. Tune `--dedup-ttl-ms`, `--bloom-bits-per-event`, `--bloom-fpr-queries`, and `--bloom-epochs`. Epoch expiry has an explicit upper slack of one epoch; filters may produce positives and are not a correctness authority. The exact event-time TTL reference is backed by a sorted expiry index and tracks per-symbol event-time high watermarks, so disordered arrivals do not assume input is event-time sorted. Seeded never-inserted-ID queries and active-TTL false negatives are counted separately.

Exact-set and expiry-index allocated bytes are measured independently with counting PMR resources, then reported together; Bloom bit storage uses vector capacity and epoch descriptors are separate. These are owned allocations, not RSS. Requested and actual effective bits are distinct because storage rounds to whole words and has a minimum size. The synthetic 100K workload contains 100,000 unique occurrences, 1,000 distinct-ID same-content candidate repeats, and 2,000 repeated deliveries of existing occurrence IDs. The saved output records the seed/config/input checksum, allocation/FPR counts and offline processing time. The measured event rate is an in-process diagnostic only and not service throughput.

All analysis is explicitly `offline_trace_simulation`: receive timestamps are trace deltas, replay factor is metadata only, and no input pacing or end-to-end latency is measured. Trace finalization delays use recorded receive monotonic deltas. Exchange-to-receive age remains unavailable without a receive wall timestamp and clock uncertainty.

Synthetic fixtures are only synthetic. The capture adapter is exercised with a synthetic Finnhub
frame capture. No live provider calls or real captured market data are included. A real capture
analysis should be labeled real_captured_replay only when the data was actually replayed; this
offline analyzer's replay-factor is run metadata and does not pace the input.

Reproducible oracle and stress evidence is saved under `experiments/results/2026-12-03-synthetic-beam-diff-final/`; the larger watermark comparison is under `experiments/results/2026-12-03-watermark-tradeoff-final/`. See each artifact's manifest and logs. All checked-in examples are synthetic-only, not captured-market behavior.
