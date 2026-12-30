# Ingestion Acknowledgement-Boundary Replay

## Result

The bounded local integration test passed on 2026-12-04. It forced a process kill after the Kafka producer flush acknowledged one nonempty frame and before the ingestion spool was acknowledged. Restarting with the same spool physically redelivered all 18 pending occurrence IDs with byte-identical protobuf payloads. A read-committed Kafka audit observed 36 records total (18 first publications plus 18 replay publications) and 18 unique occurrence IDs.

The hybrid bar consumer persisted 18 unique identity-ledger contributions before a separate synthetic progress frame advanced the event-time watermark. The target five-minute window then contained 18 constituent trades across 18 bars, with total volume 1,953. Runtime invariant counters recorded 36 checks for each of bar constituent count, identity, and receive bounds, covering the corresponding finalized one-minute and five-minute bars; the violation counter remained absent/zero. The forced-kill child status was 137.

These counters audit finalized-bar internal consistency. They are not a denominator for all expected source occurrences, and the test does not prove that all events that should have contributed to each primary window were received.

This verifies one local Kafka acknowledgement ambiguity boundary with synthetic inputs. It does not establish provider behavior, physical-host Linux performance, all crash boundaries, or a production operating point.

## Reproduction

From the repository root, with Docker available:

```sh
cmake --build backend/build/v2-newshealth --target market-ingestion market-stream-fixture bar-aggregator --parallel 2
ARRAKIS_KEEP_ACK_BOUNDARY_LOGS=1 \
ARRAKIS_ACK_TEST_OUTPUT_DIR="$PWD/bench/results/2026-12-04-ingestion-ack-boundary" \
ctest --test-dir backend/build/v2-newshealth \
  -R '^arrakis_market_ingestion_ack_boundary_integration$' \
  --output-on-failure --no-tests=error
```

The test starts an isolated Kafka/PostgreSQL Compose project, applies local migrations, and launches the built ingestion, fixture, and hybrid bar-aggregator binaries. It does not start a provider connection or cloud service. Its deterministic Bloom hint and heuristic watermark inputs are bounded test parameters in the script; they are not selected production settings.

## Saved Evidence

The run directory contains captured application logs, the pending spool manifest with exact payload bytes, raw Kafka replay audit output, PostgreSQL result snapshots, bar metrics, and trace JSONL. SHA-256 hashes for every file are in `SHA256SUMS`.

- [Run output](../../../bench/results/2026-12-04-ingestion-ack-boundary/arrakis-ack-boundary.sZdeB6A8/LastTest.log)
- [Physical replay audit](../../../bench/results/2026-12-04-ingestion-ack-boundary/arrakis-ack-boundary.sZdeB6A8/physical-replay.log)
- [Target window database result](../../../bench/results/2026-12-04-ingestion-ack-boundary/arrakis-ack-boundary.sZdeB6A8/target-bars-summary.txt)
- [Bar metrics snapshot](../../../bench/results/2026-12-04-ingestion-ack-boundary/arrakis-ack-boundary.sZdeB6A8/bar-metrics.prom)
- [Evidence checksums](../../../bench/results/2026-12-04-ingestion-ack-boundary/arrakis-ack-boundary.sZdeB6A8/SHA256SUMS)

The test exposed two harness issues before this final pass: a temporary relative universe-config path caused startup failure, and a one-nanosecond feed-idleness timeout closed bars between fixture frames. The final harness uses the absolute universe path, exits promptly if child processes stop, uses one 18-trade boundary frame, and advances the heuristic watermark with a separate future-dated synthetic fixture after verifying replay.
