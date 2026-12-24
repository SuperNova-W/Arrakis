# Beam differential and fault-trace evidence — 2026-12-05

## Result

The no-fault Beam differential passes under Java 21. The Java Beam 2.78.0 DirectRunner oracle also matches recovered C++ bars and late-event occurrence sets for all 19 trials across the six complete artifacts below. Three more chaos rebuild artifacts match recovered bars and the saved late-event expectations, but cannot be a complete recovered-output comparison because their `read-committed-late.jsonl` files are absent. No semantic mismatch was observed in the comparisons that could be performed.

The native Beam fault fixture also matches the C++ aggregation core: 69 delivery rows include 64 redeliveries of one occurrence, three distinct out-of-order events, one late event after a watermark, and one next-window event. Both implementations produce the same two bars; the C++ explicit-watermark summary reports one late trade and Beam's late occurrence set contains `burst:late`.

## Runtime and comparison policy

- Apache Beam Java SDK and DirectRunner: 2.78.0.
- OpenJDK/Javac: 21.0.11, from `/opt/homebrew/opt/openjdk@21` (`JAVA_HOME` resolves to the Homebrew JDK 21.0.11 runtime).
- Maven: 3.9.16.
- Bar comparison: `PAssert` exact row comparison after the oracle's canonical JSON normalization: numbers are decimal-rounded to 9 places with HALF_EVEN. Fault artifacts compare bar ID, symbol, interval/window, OHLCV, trade count, and event-time bounds; the artifact's normalized recovered rows omit `trade_event_ids`, so the compared core projection omits that field too.
- Before trial selection, each artifact's complete recovered bar-ID multiset was diffed against its full canonical expected-bar multiset; no extra or missing IDs were present.
- Duplicate deliveries are identified by occurrence ID and identical semantic payload, with receive-monotonic metadata excluded, and deduplicated before watermark observation to match the C++ candidate.
- Saved recovery fixtures use `allowed_lateness_seconds=5`, `idle_timeout_ns=500000000`, and per-symbol feed-idleness watermark candidates.

## Commands

No-fault reference differential, including the 1m and hierarchical 5m Beam checks:

```sh
JAVA_HOME=/opt/homebrew/opt/openjdk@21 \
PATH=/opt/homebrew/opt/openjdk@21/bin:$PATH \
./beam_oracle/run_differential.sh \
  /Users/supernova/Documents/Arrakis/backend/build/v2-experiments \
  /private/tmp/arrakis-beam-diff-final2-20261205
```

Saved artifacts with recovered Kafka bar and late-output JSONL:

```sh
JAVA_HOME=/opt/homebrew/opt/openjdk@21 \
PATH=/opt/homebrew/opt/openjdk@21/bin:$PATH \
./beam_oracle/run_fault_differential.sh \
  experiments/results /private/tmp/arrakis-beam-fault-diff-20261205
```

The three artifacts missing recovered late-output JSONL were checked separately; the final argument selects only those artifacts:

```sh
JAVA_HOME=/opt/homebrew/opt/openjdk@21 \
PATH=/opt/homebrew/opt/openjdk@21/bin:$PATH \
./beam_oracle/run_fault_differential.sh \
  experiments/results /private/tmp/arrakis-beam-partial-fault-diff-20261205 \
  2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild2,2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild3,2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild4
```

Native C++ aggregation-core run for the added Beam fault fixture:

```sh
backend/build/v2-experiments/arrakis-streaming-experiments \
  --input beam_oracle/fixtures/fault_bursts.jsonl \
  --output /private/tmp/beam-fault-core.jsonl \
  --source synthetic --replay-factor 1 --mode oracle

JAVA_HOME=/opt/homebrew/opt/openjdk@21 \
PATH=/opt/homebrew/opt/openjdk@21/bin:$PATH \
mvn -f beam_oracle/pom.xml -q compile exec:java \
  -Dexec.args="--input beam_oracle/fixtures/fault_bursts.jsonl --expected /private/tmp/beam-fault-core.jsonl.bars.jsonl --expected-late beam_oracle/fixtures/fault_bursts.expected-late.jsonl --symbol XLK --watermark-mode explicit --compare-core-fields true"
```

Observed results included `canonical comparison: MATCH` for the no-fault fixture suite, each of the 19 full artifact trials, each of the nine partial chaos-rebuild bar checks, and the native fault fixture. The full artifact checks also printed `late-event set: MATCH`; partial checks compared late membership to fixture expectations only. Run logs and generated per-trial inputs are under the `/private/tmp/arrakis-beam-*-20261205` directories above, outside the repository. The completed no-fault manifest records OpenJDK 21.0.11, Maven 3.9.16, and hashes for the Beam 2.78.0 SDK and DirectRunner jars.

Representative no-fault output from the recorded run:

```text
canonical comparison: MATCH (PAssert against 1 expected rows; interval_seconds=60)
runner=Apache Beam DirectRunner SDK=2.78.0 watermark_mode=heuristic lag_ms=5000 finite_watermark_ms=75000 allowed-lateness=0 interval_seconds=60 symbol=XLK rows=4
canonical comparison: MATCH (PAssert against 5 expected rows; interval_seconds=60)
canonical comparison: MATCH (PAssert against 1 expected rows; interval_seconds=300)
```

The fault fixture emitted `late-event set: MATCH (1 occurrences; watermark_mode=explicit)`, `canonical comparison: MATCH (PAssert against 2 expected rows; interval_seconds=60)`, and a C++ `explicit_watermark_oracle` summary with `delivery_records=69`, `duplicate_occurrences=64`, `late_side_output=1`, and `finalized_windows=2`.

## Per-artifact results

| Saved artifact | Trials checked | Result |
| --- | ---: | --- |
| `2026-12-04-hybrid-fault-matrix-smoke-v1` | 3 | PASS: recovered bars and late sets, 3/3 |
| `2026-12-04-hybrid-fault-matrix-10-v1` | 10 | PASS: recovered bars and late sets, 10/10 |
| `2026-12-04-hybrid-fault-matrix-broker-restart-v3` | 1 | PASS: recovered bars and late set, 1/1 |
| `2026-12-04-hybrid-fault-matrix-broker-restart-v5` | 1 | PASS: recovered bars and late set, 1/1 |
| `2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild2` | 3 | PARTIAL: recovered bars 3/3; late membership matches `late-expectations.jsonl`, but recovered late-output JSONL is missing |
| `2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild3` | 3 | PARTIAL: recovered bars 3/3; late membership matches `late-expectations.jsonl`, but recovered late-output JSONL is missing |
| `2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild4` | 3 | PARTIAL: recovered bars 3/3; late membership matches `late-expectations.jsonl`, but recovered late-output JSONL is missing |
| `2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild5` | 3 | PASS: recovered bars and late sets, 3/3 |
| `2026-12-05-hybrid-fault-matrix-netem-v1-retry1` | 1 | PASS: recovered bars and late set, 1/1 |

Other saved fault-matrix directories are incomplete for the requested recovered-output differential:

- `2026-12-04-hybrid-fault-matrix-broker-restart-v1`, `-v2`, and `-v4` retain input traces but lack normalized recovered read-committed bars and late outputs.
- `2026-12-05-hybrid-fault-matrix-chaos-v1` and `-rebuild1` retain traces/expected or PostgreSQL data but lack normalized recovered read-committed bars and late outputs.
- `2026-12-05-hybrid-fault-matrix-netem-v1` has offset metadata only; staged input traces and recovered outputs are absent.

Those are evidence gaps, not Beam comparison failures. Re-running Docker trials was intentionally avoided.

## What “with faults” means here

The Beam oracle is a failure-free semantic reference. For complete saved trials, it consumes each retained staged Kafka input trace—including duplicate deliveries, the source-clock domain transition, out-of-order records, and the late event—and compares its canonical bars and inferred late occurrence IDs to the C++ run's recovered `read_committed` Kafka outputs. Process kills, broker restarts, and packet-level partitions were injected only in the saved C++/Kafka/PostgreSQL trials. Beam does not inject or model those infrastructure faults; this differential asks whether recovered C++ output has the same aggregation semantics as the failure-free reference for the same logical input.

## Watermark caveat

The prior Beam adapter's fixed event-time lag remains useful for the no-fault fixtures, but it does not represent the saved artifacts' feed-idleness policy. `BeamOracle` now has a bounded `feed-idleness` replay adapter that consumes all symbols in original order, uses the saved source receive clock and clock-domain rebase, and advances the XLK TestStream when the C++ candidate would promote XLK. Other symbols are clock/progress drivers; they are not merged into XLK's bar contents. Its calculated late set is compared to recovered late records when those records exist.

This adapter matches the deterministic C++ policy for these retained traces. It is not a generic Apache Beam watermark estimator or a Beam production source, and it does not model Kafka checkpoint/recovery behavior. The partial artifacts' expected late membership match cannot substitute for checking the missing recovered Kafka late payloads.
