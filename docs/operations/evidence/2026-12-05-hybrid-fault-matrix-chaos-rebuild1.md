# Hybrid fault matrix chaos attempt — rebuilt service — 2026-12-05

**Command:** `CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 ./bench/experiment_hybrid_fault_matrix.sh experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild1 3 2026120500 0`

**Result:** FAIL before any process-fault trial; 0 SIGKILL trials ran. It again timed out waiting for checkpoint 130. The artifact is preserved at [2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild1](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild1). The service target was rebuilt because its binary predated the modified source; the repeated timeout confirmed a harness startup race, fixed by waiting for a durable first-record checkpoint before the network cycles.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; unrelated kind cluster containers were not touched. No performance measurement, provider connection, or cloud use.
