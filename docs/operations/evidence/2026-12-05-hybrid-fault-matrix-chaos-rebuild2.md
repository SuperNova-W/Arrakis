# Hybrid fault matrix chaos attempt — watermark expectation — 2026-12-05

**Commands:** First dry-run: `CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 ./bench/experiment_hybrid_fault_matrix.sh --dry-run experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild2 3 2026120500 0`. Run: same environment and arguments without `--dry-run`.

**Result:** The three process-fault trials each passed their PostgreSQL, C++/PostgreSQL bar, and restart checks (all SIGKILL exits 137), but the final late-event audit failed because it equated event-time watermark with the final checkpoint watermark. This attempt is not counted as passing every audit. Artifact preserved at [2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild2](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild2). The auditor was changed to validate the emitted watermark against its finalized window and the final monotonic watermark.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; unrelated kind containers left untouched. Correctness testing only; no provider or cloud access.
