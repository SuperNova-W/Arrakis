# Hybrid fault matrix chaos — passing run — 2026-12-05

**Dry-run:** `CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 ./bench/experiment_hybrid_fault_matrix.sh --dry-run experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild5 3 2026120500 0`

**Run:** `CHAOS_NETWORK_CYCLES=3 CHAOS_OUTAGE_MS=500 CHAOS_DUPLICATE_COUNT=128 CHAOS_CLOCK_SKEW_MS=4000 ./bench/experiment_hybrid_fault_matrix.sh experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild5 3 2026120500 0`

**Result:** PASS, exactly 3 process-fault trials ran and all 3 passed every audit. Each SIGKILL exited 137; the trials covered the three distinct commit boundaries. All used 128 duplicate deliveries, and the first trial included three 500 ms broker network disconnect/reconnect cycles. The final clock-domain/late-trade check, PostgreSQL/C++ bar comparison, read-committed bar audit, and exact original source protobuf byte audit passed. Summary: [result.txt](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild5/result.txt), [trial-summary.tsv](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-chaos-v1-rebuild5/trial-summary.tsv). This is a separate 3-trial artifact; it is not added to the handoff's earlier 14. No performance claims are made.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; the unrelated kind containers `headroom-testbed-control-plane`, `headroom-testbed-worker`, and `headroom-testbed-worker2` were left untouched. The shared host was not treated as a quiet-host measurement environment. No provider or cloud access.
