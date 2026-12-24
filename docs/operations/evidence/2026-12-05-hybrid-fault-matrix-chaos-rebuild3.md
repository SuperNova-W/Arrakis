# Hybrid fault matrix chaos attempt — late-event audit bound — 2026-12-05

**Command:** `CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 ./bench/experiment_hybrid_fault_matrix.sh experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild3 3 2026120500 0`

**Result:** Three SIGKILL trials exited 137 and passed their per-trial checks; the final late-event audit still failed. The artifact is preserved at [2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild3](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild3). The remaining source-byte mismatch was then isolated with field-level audit diagnostics.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; unrelated kind containers left untouched. Correctness testing only; no provider or cloud access.
