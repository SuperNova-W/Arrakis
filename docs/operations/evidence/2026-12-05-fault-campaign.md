# Randomized fault campaign v1 (2026-12-05)

## Scope and pinned build

This campaign ran 1,000 planned synthetic trials in ten sequential batches under `hybrid-fault-matrix-v2`. The separate 10-trial pilot is reported independently. Results from the earlier 14- and 4-trial runs are excluded.

Before the pilot, the C++ service and audit binaries were built once and copied into `experiments/results/2026-12-05-fault-campaign-v1-pinned-build/`. Every pilot, batch, and continuation used that bundle via `--binaries`; no service binary was rebuilt during the campaign. The pinned bundle contains the full SHA-256 manifest in `binary-digests.sha256`, the relevant source snapshot, and the source-tree hash. The combined source-tree hash is `2866de6657890fa96fe06df1b681c3a52dfe693709d435c4a0bb5450534a6b1d`; its constituent diff and untracked-backend-file hashes and file list are beside it.

| Pinned component | SHA-256 / image digest |
| --- | --- |
| `bar-aggregator` | `dcedb2ca7499327b2bd80e0783baa7a1828fa43dbd41a82d770edcf8a4968bdf` |
| `aggregation-completeness-auditor` | `bb2d43b7bef7a5fd016bb577ac86350dba44a16edd1f4b7f78fd35763907d67b` |
| `arrakis-generate-clock-domain-fixture` | `3d3d59aa3e394c1c2966a4341dc0ece0a0a4df7ded36c667f5cca51849ecd7d4` |
| `arrakis-kafka-bar-audit` | `1b1ec157fb642878e0ec2e952023265fb045eda08c65cb3f537e947b14b1e2e7` |
| `arrakis-kafka-late-batch-audit` | `e3bb82fad214d93b8396430ca24a75f98d6e30d812969df0d9ded55b4c2012e2` |
| `arrakis-kafka-trace-publisher` | `ae70ed8cf0b2b601ac976e360c2c6c0cffb8c5fa4d2eb1737d4474f59ca6e927` |
| `arrakis-streaming-experiments` | `1db729c5bfbb47266b495582540fae57e274f376c80a5bb35ae7782177a51cff` |
| Kafka image | `bitnamilegacy/kafka@sha256:945bed29b8a1026d1c27fe1440ba039910746a49e7b6f17708960aed4f99157b` |
| PostgreSQL image | `postgres@sha256:57c72fd2a128e416c7fcc499958864df5301e940bca0a56f58fddf30ffc07777` |

## Trial results

Each passing row passed the PostgreSQL identity/checkpoint audit, C++ expected-bar audit, `read_committed` bar audit, exact late-payload audit, and the completeness auditor against that trial's expected-occurrence manifest. The completeness auditor reported `complete=true` and `expected_count=6` for all 998 passing campaign trials. The two product-fault trials stopped before those final per-trial audit gates and are preserved as failures.

| Batch | Seed range | Planned | Passed every audit | Failed | Completeness audits | Measured completed-run time |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| 01 | `2026120601–2026120700` | 100 | 99 | 1 (`2026120660`) | 99 | 40-seed continuation: 1,503 s; initial partial run did not write a runtime summary |
| 02 | `2026120701–2026120800` | 100 | 100 | 0 | 100 | 3,708 s |
| 03 | `2026120801–2026120900` | 100 | 100 | 0 | 100 | 3,775 s |
| 04 | `2026120901–2026121000` | 100 | 100 | 0 | 100 | 3,791 s |
| 05 | `2026121001–2026121100` | 100 | 100 | 0 | 100 | 3,854 s |
| 06 | `2026121101–2026121200` | 100 | 100 | 0 | 100 | 3,741 s |
| 07 | `2026121201–2026121300` | 100 | 100 | 0 | 100 | 3,873 s |
| 08 | `2026121301–2026121400` | 100 | 99 | 1 (`2026121331`) | 99 | 69-seed continuation: 2,610 s; initial partial run did not write a runtime summary |
| 09 | `2026121401–2026121500` | 100 | 100 | 0 | 100 | 3,771 s |
| 10 | `2026121501–2026121600` | 100 | 100 | 0 | 100 | 3,755 s |
| **Campaign total** |  | **1,000** | **998** | **2** | **998** | **34,381 s across completed batch/continuation runs** |

Batch 01 was split into the original 59 completed trials, failed seed `2026120660`, and a 40-trial continuation (`2026120661–2026120700`). Batch 08 was split into 30 completed trials, failed seed `2026121331`, and a 69-trial continuation (`2026121332–2026121400`). Their original failed partial-run durations are unavailable because those runs stopped before writing `result.txt`; the runtime total above excludes them, the pilot, and Beam differential work.

The separate pilot ran 10/10 passing trials in 361 seconds, using seed base `2026120500` (seeds `2026120501–2026120510`). It is not included in the ten-batch total.

## Randomized fault coverage

All 1,000 trial profiles, including both failing profiles, were recorded in per-trial `sampled-parameters.json` files. The fault-point and restart counts are:

| Sampled parameter | Observed counts |
| --- | --- |
| Before aggregation checkpoint commit | 305 |
| After aggregation checkpoint commit, before Kafka transaction commit | 361 |
| After Kafka transaction commit, before PostgreSQL mark | 334 |
| Broker restart disabled / enabled | 500 / 500 |
| Reconnect cycles 0 / 1 / 2 / 3 / 4 / 5 | 158 / 173 / 172 / 173 / 171 / 153 |
| Packet-partition cycles 0 / 1 / 2 / 3 / 4 / 5 | 183 / 165 / 156 / 166 / 162 / 168 |

Duplicate floods ranged from 1 to 1,000 (mean 500.831): 0–199: 210 trials; 200–399: 191; 400–599: 196; 600–799: 188; 800–1,000: 215. Clock skew ranged from 8 to 3,996 ms (mean 1,927.06): 0–999 ms: 273 trials; 1,000–1,999: 255; 2,000–2,999: 232; 3,000–4,000: 240. Every trial sampled out-of-order input. Network disconnect outages ranged from 100–998 ms, and packet-partition outages ranged from 100–1,000 ms.

## Differential checks

After every batch, the Beam differential runner compared a 20-trial sample. All 200 sampled trials passed bar and recovered-late-event comparison. For batches 01 and 08, whose original directories ended early, the samples were run against their completed continuation artifacts. Exact output logs are in each batch or continuation directory under `beam-differential*.log`.

During final reconciliation, the differential helper's continuation-directory glob omission was found: its first batch 01 and batch 08 continuation invocations returned successfully after `SKIP`, without running cases. The helper was corrected to discover all `batchNN-continuation` artifacts. The missing Beam checks were then rerun on both continuation artifacts and passed 20/20 apiece. The per-trial v2 harness, its trial outputs, and campaign counts were not changed by that post-run helper fix.

## Bugs found

Two product recovery faults were observed and documented in [the bug note](../bugs/2026-12-05-kafka-offset-transaction-timeout-after-partition.md). No backend source was patched during this campaign.

1. Seed `2026120660`, batch 01: after transient network and packet partitions, the aggregator's Kafka `TxnOffsetCommitRequest` timed out after 60,049 ms; the process exited before the planned SIGKILL boundary. See `backend/services/bar_aggregator/src/main.cpp:453-457` and the preserved trial logs.
2. Seed `2026121331`, batch 08: after broker restart under overlapping reconnect and packet-partition faults, the broker passed its health check and accepted the reconnect probe, but the running service did not advance the PostgreSQL checkpoint from offset `15045` to `15046` before timeout. The exact broker-side cause was not captured.

Both trials are failures, not passes. Broker logs were not exported before Compose teardown, so the exact coordinator-side cause remains undetermined. There were no failed campaign audit assertions classified as test-data mismatches; the two observed failures are product recovery fault signals.

## Commands and artifacts

The 10-trial pilot command was:

```bash
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-pilot 10 2026120500 0
```

The ten original batch invocations (including the two runs that stopped at their preserved failure) were:

```bash
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch01 100 2026120600 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch02 100 2026120700 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch03 100 2026120800 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch04 100 2026120900 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch05 100 2026121000 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch06 100 2026121100 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch07 100 2026121200 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch08 100 2026121300 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch09 100 2026121400 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch10 100 2026121500 0
```

The continuation commands were:

```bash
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch01-continuation 40 2026120660 0
FAULT_CAMPAIGN_RANDOMIZE=1 ./bench/experiment_hybrid_fault_matrix.sh --binaries experiments/results/2026-12-05-fault-campaign-v1-pinned-build experiments/results/2026-12-05-fault-campaign-v1-batch08-continuation 69 2026121331 0
```

The Beam command form was:

```bash
JAVA_HOME=/opt/homebrew/opt/openjdk@21 PATH="/opt/homebrew/opt/openjdk@21/bin:$PATH" ./beam_oracle/run_fault_differential.sh experiments/results OUTPUT_DIR ARTIFACT_NAME 20
```

Campaign sequence and seeds are recorded in `experiments/results/2026-12-05-fault-campaign-v1-pinned-build/campaign-sequence.log`; the two continuation scripts, per-trial fixtures/manifests/audits, and all logs remain under `experiments/results/`. The earlier 14- and 4-trial experiments were not included in any count here.

The configure/build command transcript was not retained; the pinned binaries, per-binary hashes, CMake build directories, and source snapshot are preserved. No configure or build was run after the pin was created.

The run used synthetic data only, no paid services, no provider API, and no cloud resources. The campaign's own Compose containers, networks, and volumes were removed. No `arrakis-fault-matrix-*` resources remained at final inspection; the unrelated `headroom-*` containers were left untouched.
