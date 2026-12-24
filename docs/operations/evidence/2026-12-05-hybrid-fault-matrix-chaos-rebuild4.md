# Hybrid fault matrix chaos attempt — source fixture skew — 2026-12-05

**Command:** `CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 ./bench/experiment_hybrid_fault_matrix.sh experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild4 3 2026120500 0`

**Result:** Three SIGKILL trials exited 137 and passed per-trial checks; the final audit failed only `original_payload_bytes`. The preserved artifact is [2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild4](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild4). Root cause: 4,000 ms skew was applied to the combined oracle fixture but not the staged Kafka publisher fixtures. The harness now applies the transform to all three inputs.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; unrelated kind containers left untouched. Correctness testing only; no provider or cloud access.
