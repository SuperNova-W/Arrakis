# Packet-level Kafka partition — passing run — 2026-12-05

**Dry-run:** `CHAOS_PACKET_PARTITION_CYCLES=1 CHAOS_PACKET_OUTAGE_MS=500 ./bench/experiment_hybrid_fault_matrix.sh --dry-run experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1-retry1 1 2026120600 0`

**Run:** `CHAOS_PACKET_PARTITION_CYCLES=1 CHAOS_PACKET_OUTAGE_MS=500 ./bench/experiment_hybrid_fault_matrix.sh experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1-retry1 1 2026120600 0`

**Result:** PASS, 1/1 SIGKILL trial exited 137 and passed all per-trial plus final audits. The run applied `tc netem loss 100%` for 500 ms on `eth0` inside its uniquely labeled Kafka container, removed the qdisc, and verified broker health. `NET_ADMIN` was added only to Kafka through [packet-partition.compose.yml](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1-retry1/packet-partition.compose.yml); `iproute2 6.1.0` was installed only in that owned container. Kafka/PostgreSQL containers, network, and volumes were removed by the run cleanup. Evidence: [result.txt](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1-retry1/result.txt), [packet-partition.log](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1-retry1/trials/0001/packet-partition.log), [trial-summary.tsv](/Users/supernova/Documents/Arrakis/experiments/results/2026-12-05-hybrid-fault-matrix-netem-v1-retry1/trial-summary.tsv).

**Environment:** Docker Desktop Linux/ARM64 VM, 10 CPUs, 8,319,438,848 bytes memory; unrelated kind containers `headroom-testbed-control-plane`, `headroom-testbed-worker`, and `headroom-testbed-worker2` remained untouched. No performance claims, provider calls, or cloud access.
