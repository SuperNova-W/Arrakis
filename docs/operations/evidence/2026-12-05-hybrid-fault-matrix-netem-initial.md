# Packet partition attempt — missing `tc` — 2026-12-05

**Command:** `CHAOS_PACKET_PARTITION_CYCLES=1 CHAOS_PACKET_OUTAGE_MS=500 ./bench/experiment_hybrid_fault_matrix.sh experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1 1 2026120600 0`

**Result:** FAIL during owned Kafka setup, before any process-fault trial (0 SIGKILL trials). The pinned Debian 12 Kafka image did not include `tc`; the artifact and error are preserved at [2026-12-05-hybrid-fault-matrix-netem-v1](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1/packet-tc-version.txt). The harness now installs `iproute2` only inside its run-owned Kafka container.

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; unrelated kind containers left untouched. No provider or cloud access.
