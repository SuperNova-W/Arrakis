# Hybrid fault matrix chaos attempt — initial — 2026-12-05

**Command:** `CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 ./bench/experiment_hybrid_fault_matrix.sh experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1 3 2026120500 0`

**Result:** FAIL before any process-fault trial; 0 SIGKILL trials ran. The script timed out waiting for checkpoint offset 130 after applying network disconnect cycles immediately after service startup. The artifact was preserved at [2026-12-05-hybrid-fault-matrix-chaos-v1](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1). This exposed a startup race in the harness; later edits wait for one durable checkpoint before injecting the outage.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory, co-resident unrelated kind cluster containers left untouched. No performance measurement was taken; no provider or cloud access.
