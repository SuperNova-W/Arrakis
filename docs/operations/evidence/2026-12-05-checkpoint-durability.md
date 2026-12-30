# Hybrid checkpoint durability comparison — 2026-12-05

## Scope and method

Synthetic-only, $0 benchmark using the Finnhub-format fixture; no provider, cloud, or trading access. The six remaining matrix configurations and the earlier `per_record/on` run used fresh Kafka topics, PostgreSQL volumes, and Compose projects for every offered-rate step. The matrix crossed `per_record` and batch sizes 8, 32, and 128 with PostgreSQL `synchronous_commit=on` and `local`. Each step used a 60-second open-loop offer and a 20-second drain at 180, 360, 720, 1,440, and 1,800 trade events/s.

The predeclared sustainable rule required (1) at least 99% of acknowledged events consumed by the end of drain, (2) final steady 10-second enqueue-to-consume p99 no more than 10% above the first steady bucket, and (3) no two consecutive steady buckets whose enqueue-to-consume p50 was at least 1,000 ms. Steady buckets exclude the 10-second cold-start window. A multi-second but flat lag still fails condition 3.

Each configuration also had one SIGKILL at `after_kafka_transaction_commit_before_pg_mark`. Recovery passed only when the process died with status 137, all 108 expected bars appeared in PostgreSQL and Kafka `read_committed`, there were zero duplicate committed event IDs, and the Beam/C++ identity comparison matched. All eight audits passed. These are process-crash checks; they do not establish host or power-loss durability.

The shared Docker Desktop Linux VM reported Linux `7.0.14-linuxkit`, aarch64, 10 CPUs, and 8,319,438,848 bytes of memory. It was co-resident with `headroom-testbed-control-plane`, `headroom-testbed-worker`, and `headroom-testbed-worker2`; each benchmark used its own Compose project. The benchmark image was `arrakis-latency:20261205-durability-pinned`, image ID `sha256:57f77e28c0df2d663cdcd86e51bb2b8364de15fc397c18741188b64e0eb9e3b0`, built from source-tree hash `e404727508bbf3cddde5e50398a8d7419b3d063005520f6781fc5bba15394968`. The build manifest and binary hashes are in [`pinned-build-manifest.txt`](../../../bench/results/2026-12-05-checkpoint-durability-pinned-build/pinned-build-manifest.txt) and [`binary-digests.sha256`](../../../bench/results/2026-12-05-checkpoint-durability-pinned-build/binary-digests.sha256).

## Configuration results

| PostgreSQL sync | Checkpoint mode | Highest sustainable offer | Steady p99 first → last at that offer (ms) | PostgreSQL checkpoint p50 / p99 / p99.9 (ms) | Kafka transaction + offset p50 / p99 / p99.9 (ms) | Recovery identity | `durability_configuration_safe` |
|---|---:|---:|---:|---:|---:|---:|---:|
| on | per-record | none | — | — | — | pass | true |
| on | batch 8 | 180 trades/s | 82.40175 → 41.985542 | 3.536875 / 14.298375 / 23.775333 | 1.782792 / 4.253542 / 7.551709 | pass | true |
| on | batch 32 | none | — | — | — | pass | true |
| on | batch 128 | none | — | — | — | pass | true |
| local | per-record | none | — | — | — | pass | false |
| local | batch 8 | 180 trades/s | 45.961 → 29.455125 | 3.592833 / 13.777792 / 22.747792 | 1.772625 / 3.901417 / 6.679333 | pass | false |
| local | batch 32 | 180 trades/s | 51.612208 → 24.063542 | 3.591500 / 14.654542 / 21.658375 | 1.776458 / 4.844209 / 8.314833 | pass | false |
| local | batch 128 | none | — | — | — | pass | false |

“None” means no tested step met all three sustainability conditions. The full 40-row matrix below records every rate, offered/acknowledged/consumed count, and per-commit percentile. PostgreSQL values in the original `p50_ms` columns are checkpoint-transaction spans. Kafka values include the Kafka transaction and its transactional source-offset commit; the offset is not a separate operation in hybrid mode.

## D014 selection

**Selection (selected per D014): batch size 32 with `synchronous_commit=local`, at 180 trades/s.** The three qualifying choices all topped out at 180 trades/s. Applying the tie-break to the final steady enqueue-to-consume p99 selects batch-32/local at 24.063542 ms, versus 29.455125 ms for batch-8/local and 41.985542 ms for batch-8/on. At 180 trades/s it consumed 10,800/10,800 acknowledged events, its p99 fell from 51.612208 to 24.063542 ms, and it had no persistent-backlog flag. Its checkpoint p50/p99/p99.9 were 3.591500/14.654542/21.658375 ms; Kafka transaction plus offset p50/p99/p99.9 were 1.776458/4.844209/8.314833 ms. Its SIGKILL audit passed with 108/108 database bars, 108/108 read-committed Kafka bars, and zero duplicate committed event IDs.

The service marked `synchronous_commit=local` as `durability_configuration_safe=false`. This option passed the specified aggregator-process SIGKILL comparison, but local commit acknowledgment does not provide the same host/power-loss WAL flush guarantee as `on`. That is a measured tradeoff, not a claim that the modes have equal failure-domain durability. No code default was changed.

## Complete 40-row workload matrix

| Sync | Mode | Offered trades/s | Consumed / acknowledged | PG checkpoint p50 / p99 / p99.9 ms | Kafka txn+offset p50 / p99 / p99.9 ms | Steady p99 first → last ms | Persistent backlog | Sustainable | Recovery | PG config safe |
|---|---|---:|---:|---:|---:|---:|---|---|---|---|
| on | per-record | 180 | 10800 / 10800 | 1.582250 / 4.535250 / 10.951250 | 1.681000 / 3.579000 / 6.971208 | 3223.442377 → 3566.536543 | true | false | true | true |
| on | per-record | 360 | 12295 / 21600 | 1.619292 / 4.922375 / 13.160625 | 1.694834 / 3.789500 / 7.006000 | 30659.152139 → 45810.732562 | true | false | true | true |
| on | per-record | 720 | 12722 / 43200 | 1.667833 / 5.673833 / 9.793042 | 1.713541 / 3.680458 / 6.934333 | unavailable → unavailable | false | false | true | true |
| on | per-record | 1440 | 10424 / 86400 | 2.060542 / 6.661208 / 11.916084 | 1.879417 / 4.146500 / 7.893583 | unavailable → unavailable | false | false | true | true |
| on | per-record | 1800 | 11183 / 108000 | 2.071750 / 6.190541 / 14.374417 | 1.902792 / 4.221667 / 8.529833 | unavailable → unavailable | false | false | true | true |
| on | batch 8 | 180 | 10800 / 10800 | 3.536875 / 14.298375 / 23.775333 | 1.782792 / 4.253542 / 7.551709 | 82.40175 → 41.985542 | false | true | true | true |
| on | batch 8 | 360 | 21600 / 21600 | 5.489416 / 17.339792 / 28.459292 | 1.818667 / 4.803084 / 9.178584 | 6310.850753 → 15625.420382 | true | false | true | true |
| on | batch 8 | 720 | 24339 / 43200 | 5.542542 / 17.430834 / 28.331000 | 1.813625 / 4.675208 / 7.606000 | 30086.828722 → 46163.988521 | true | false | true | true |
| on | batch 8 | 1440 | 21484 / 86400 | 5.713750 / 19.131541 / 30.694125 | 1.872084 / 4.464000 / 8.400417 | unavailable → unavailable | false | false | true | true |
| on | batch 8 | 1800 | 22181 / 108000 | 5.566000 / 18.758708 / 30.352750 | 1.859541 / 4.283792 / 8.422875 | unavailable → unavailable | false | false | true | true |
| on | batch 32 | 180 | 10800 / 10800 | 3.692250 / 15.252250 / 23.613458 | 1.784917 / 4.244167 / 6.603417 | 26.568208 → 58.075708 | false | false | true | true |
| on | batch 32 | 360 | 21600 / 21600 | 8.407167 / 23.772417 / 35.259750 | 1.931834 / 5.047833 / 7.875291 | 3603.61746 → 8911.508837 | true | false | true | true |
| on | batch 32 | 720 | 26128 / 43200 | 8.025625 / 23.144375 / 29.726667 | 1.892417 / 4.852458 / 7.668083 | 27306.920471 → 43634.035936 | true | false | true | true |
| on | batch 32 | 1440 | 23661 / 86400 | 7.723791 / 22.817750 / 32.145709 | 1.913500 / 4.763292 / 7.590542 | unavailable → unavailable | false | false | true | true |
| on | batch 32 | 1800 | 23086 / 108000 | 7.054417 / 22.735417 / 31.171500 | 1.937458 / 4.775333 / 7.490125 | unavailable → unavailable | false | false | true | true |
| on | batch 128 | 180 | 10800 / 10800 | 3.558291 / 15.542458 / 25.988958 | 1.770208 / 4.009042 / 6.899167 | 31.41325 → 67.326792 | false | false | true | true |
| on | batch 128 | 360 | 21600 / 21600 | 7.994791 / 23.256000 / 28.780167 | 1.912666 / 5.193959 / 7.661125 | 3814.340502 → 9245.281337 | true | false | true | true |
| on | batch 128 | 720 | 25585 / 43200 | 7.680458 / 23.066417 / 31.574417 | 1.897625 / 4.916958 / 7.824292 | 28148.13622 → 44431.558103 | true | false | true | true |
| on | batch 128 | 1440 | 23159 / 86400 | 7.238667 / 22.778208 / 34.808750 | 1.907000 / 4.463375 / 9.217750 | unavailable → unavailable | false | false | true | true |
| on | batch 128 | 1800 | 23377 / 108000 | 7.052667 / 23.375709 / 32.599542 | 1.916458 / 4.647500 / 9.174250 | unavailable → unavailable | false | false | true | true |
| local | per-record | 180 | 10800 / 10800 | 1.830000 / 5.195375 / 15.530458 | 1.685750 / 3.253125 / 6.301167 | 3377.229918 → 5834.827668 | true | false | true | false |
| local | per-record | 360 | 12720 / 21600 | 1.595291 / 4.288958 / 9.536084 | 1.691209 / 3.212500 / 7.065292 | 28488.954596 → 44510.254062 | true | false | true | false |
| local | per-record | 720 | 12900 / 43200 | 1.662625 / 4.858084 / 11.218708 | 1.708375 / 3.805041 / 7.167583 | unavailable → unavailable | false | false | true | false |
| local | per-record | 1440 | 11748 / 86400 | 1.711916 / 5.110250 / 9.010750 | 1.749833 / 3.324750 / 6.590792 | unavailable → unavailable | false | false | true | false |
| local | per-record | 1800 | 12466 / 108000 | 1.678875 / 4.944542 / 10.852458 | 1.741792 / 3.491375 / 6.816458 | unavailable → unavailable | false | false | true | false |
| local | batch 8 | 180 | 10800 / 10800 | 3.592833 / 13.777792 / 22.747792 | 1.772625 / 3.901417 / 6.679333 | 45.961 → 29.455125 | false | true | true | false |
| local | batch 8 | 360 | 21600 / 21600 | 5.216125 / 16.982459 / 30.498000 | 1.797375 / 4.166167 / 7.183500 | 5893.508711 → 14888.65484 | true | false | true | false |
| local | batch 8 | 720 | 23829 / 43200 | 5.466417 / 17.367834 / 30.157125 | 1.818417 / 4.403208 / 8.246583 | 30765.021389 → 46887.16548 | true | false | true | false |
| local | batch 8 | 1440 | 21187 / 86400 | 5.761583 / 18.863000 / 28.400167 | 1.883417 / 4.710083 / 9.602584 | unavailable → unavailable | false | false | true | false |
| local | batch 8 | 1800 | 21852 / 108000 | 5.956583 / 18.667458 / 31.227083 | 1.891958 / 4.677875 / 8.691291 | unavailable → unavailable | false | false | true | false |
| local | batch 32 | 180 | 10800 / 10800 | 3.591500 / 14.654542 / 21.658375 | 1.776458 / 4.844209 / 8.314833 | 51.612208 → 24.063542 | false | true | true | false |
| local | batch 32 | 360 | 21600 / 21600 | 8.627042 / 24.372333 / 35.970667 | 1.924250 / 5.101958 / 9.652417 | 3488.485668 → 8701.230046 | true | false | true | false |
| local | batch 32 | 720 | 25266 / 43200 | 7.983959 / 23.991709 / 33.645834 | 1.893041 / 4.920417 / 8.849500 | 28761.506596 → 44863.196396 | true | false | true | false |
| local | batch 32 | 1440 | 22887 / 86400 | 7.707208 / 23.676750 / 39.068625 | 1.930542 / 5.020250 / 8.063084 | unavailable → unavailable | false | false | true | false |
| local | batch 32 | 1800 | 22966 / 108000 | 7.293916 / 23.484584 / 31.530292 | 1.951709 / 5.075084 / 7.971916 | unavailable → unavailable | false | false | true | false |
| local | batch 128 | 180 | 10800 / 10800 | 3.814500 / 15.295417 / 24.566500 | 1.799459 / 4.589834 / 7.010375 | 34.34025 → 256.935 | false | false | true | false |
| local | batch 128 | 360 | 21600 / 21600 | 8.246709 / 24.295958 / 32.025375 | 1.936292 / 5.314500 / 8.696833 | 4662.318544 → 11124.139422 | true | false | true | false |
| local | batch 128 | 720 | 25877 / 43200 | 8.141209 / 23.080833 / 35.011375 | 1.901833 / 5.142292 / 8.510584 | 28464.525097 → 44009.330937 | true | false | true | false |
| local | batch 128 | 1440 | 22208 / 86400 | 7.589959 / 24.438959 / 34.875792 | 1.950125 / 5.608042 / 9.463250 | unavailable → unavailable | false | false | true | false |
| local | batch 128 | 1800 | 21002 / 108000 | 7.699542 / 25.288917 / 36.585000 | 2.033000 / 5.569583 / 9.091500 | unavailable → unavailable | false | false | true | false |

## Artifacts and reproduction

The pinned build and original per-record/on workload are in [`final3`](../../../bench/results/2026-12-05-checkpoint-durability-final3/); the other 35 workload steps and recovery retries are in [`final4`](../../../bench/results/2026-12-05-checkpoint-durability-final4/). The enriched machine-readable summary is [`checkpoint-durability-enriched.tsv`](../../../bench/results/2026-12-05-checkpoint-durability-final4/checkpoint-durability-enriched.tsv). It retains raw per-run traces, span samples, 10-second lag buckets, and recovery result files.

The first recovery attempt stopped because the recovery harness had not passed `ARRAKIS_HYBRID_CHECKPOINT_MAX_RECORDS` to batch-mode services. The harness was fixed, dry-run checked, and all seven affected audits rerun into `fault-retry-*`; the original failed startup artifact is preserved. The step script also redirects Compose stdin so process-substitution matrix rows cannot be consumed by a child command. Earlier failed/partial directories remain preserved and are excluded from the enriched matrix.

Commands used:

```sh
bash bench/checkpoint_durability.sh --dry-run bench/results/2026-12-05-checkpoint-durability-recovery-dry-run
ARRAKIS_LATENCY_IMAGE=arrakis-latency:20261205-durability-pinned \
ARRAKIS_LATENCY_IMAGE_PREBUILT=1 \
ARRAKIS_CHECKPOINT_DURABILITY_CONFIGS='batch-8-sync-on batch-32-sync-on batch-128-sync-on per_record-sync-local batch-8-sync-local batch-32-sync-local batch-128-sync-local' \
  bash bench/checkpoint_durability.sh bench/results/2026-12-05-checkpoint-durability-final4
bench/enrich_checkpoint_durability.sh \
  bench/results/2026-12-05-checkpoint-durability-final4/checkpoint-durability-combined.tsv \
  bench/results/2026-12-05-checkpoint-durability-final4/checkpoint-durability-enriched.tsv \
  bench/results/2026-12-05-checkpoint-durability-final3 \
  bench/results/2026-12-05-checkpoint-durability-final4
```

The D014 plot is generated from the enriched results by the non-Python SVG generator [`checkpoint_durability_chart.sh`](../../../bench/checkpoint_durability_chart.sh): [`checkpoint-durability-2026-12-05.svg`](../../figures/checkpoint-durability-2026-12-05.svg).

## Root review note (2026-12-06) — selection NOT accepted as final

1. `synchronous_commit=local` is semantically identical to `on` when no synchronous standby is
   configured (`synchronous_standby_names` empty, as in this single-node stack): both wait for the
   local WAL flush. The `durability_configuration_safe=false` flag for `local` comes from a string
   check in `backend/services/bar_aggregator/src/main.cpp` (`synchronous_commit == "on"`), not from
   a durability difference. The on/local differences in the matrix (e.g. batch 32: `on` none vs
   `local` 180/s) are therefore run-to-run noise on a shared host, and a selection that hinges on
   them is not supported.
2. No configuration sustained more than the lowest 180 trades/s step, and batch 128 did not sustain
   even that, while per-commit costs fell. Batching does not lift the ceiling, so commit cost is not
   the throughput bottleneck at this point. Legacy mode has a similar ceiling. The leading candidate
   is the librdkafka `rdk:main` thread at ~47–53% of samples in `__kernel_clock_gettime` with
   tracing off (see `2026-12-05-pipeline-profile.md`).
3. Provisional per D014 (pending a bottleneck fix and a finer rate step): **batch 8 with
   `synchronous_commit=on`**, the only option that met the rule at 180/s under both commit settings
   and passed recovery. Defaults are unchanged.
