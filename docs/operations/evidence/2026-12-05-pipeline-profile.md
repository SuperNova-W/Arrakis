# Pipeline profiling evidence — legacy and hybrid — 2026-12-05

This replaces the earlier low-sample pipeline profile summary. New profiles were captured during isolated, synthetic 1,800 trades/s saturation steps for both aggregation modes. The original profile artifacts remain preserved. The 999 Hz profiles have far more samples than the earlier ~1.2k-sample capture, but the Docker VM still restricts kernel symbol resolution; unresolved kernel entries are reported as such.

## Workload and result context

Both profiled steps requested 108,000 trade events on a 60-second absolute open-loop schedule and allowed a 20-second drain. The ingestion process took 82.530 seconds in legacy and 86.982 seconds in hybrid, so measured receive rates were 1,308.6 and 1,241.6 events/s rather than the 1,800/s target. All 108,000 events were eventually acknowledged by Kafka. Legacy observed 29,114 consumer events; hybrid observed 14,045. Neither mode drained the producer-acknowledged backlog, so profile samples describe a saturated operating point, not a sustainable 1,800 trades/s workload. The profiling container had `SYS_ADMIN` and unconfined seccomp for `perf_event_open`; it was not run privileged and no sysctls were changed. Full trace, operation spans, perf data, and reports are in [`legacy 1,800`](../../../bench/results/2026-12-05-latency-saturation-legacy-1800/) and [`hybrid 1,800`](../../../bench/results/2026-12-05-latency-saturation-hybrid-1800/).

The runs used a shared Docker VM: Linux `7.0.14-linuxkit`, aarch64, 10 CPUs, 8,319,438,848 bytes (7.75 GiB), co-resident with the three `headroom-testbed-*` containers. Each step had a fresh Compose project, database volume, and topics. Kafka 3.8 and PostgreSQL 16 were used; all Arrakis processes and the trace reporter ran in one benchmark container/time namespace.

## Timed persistence and commit operations

Stage-pair durations are independent and should not be summed. Baseline ranges are across three fresh 180 trades/s repetitions. The final columns are directly measured during the saturated 1,800 trades/s step.

| Mode and operation span | Baseline samples / p50 range / p99 range (ms) | Saturated samples / p50 / p99 (ms) |
|---|---:|---:|
| Legacy PostgreSQL bar transaction | 47,466 / 0.667–0.669 / 1.404–1.580 | 34,892 / 0.897 / 2.354 |
| Legacy outbox publish including flush | 47,466 / 0.198–0.201 / 0.542–0.653 | 34,892 / 0.277 / 1.014 |
| Legacy offset commit | 39,564 / 0.214–0.215 / 0.519–0.552 | 29,078 / 0.314 / 0.905 |
| Hybrid PostgreSQL checkpoint transaction | 38,784–39,346 / 1.585–1.627 / 4.091–4.638 | 14,045 / 2.288 / 7.440 |
| Hybrid Kafka transaction including transactional offset commit | 38,784–39,346 / 1.668–1.673 / 2.840–3.017 | 14,045 / 1.993 / 4.361 |
| Hybrid receive-to-emit composite path | 66,612–67,714 lineage edges / 7,078–8,716 / 7,676–9,830 | 27,959 edges / 56,328 / 98,763 |

The instrumentation brackets the PostgreSQL bar/checkpoint transaction, Kafka transaction, legacy outbox publication, and legacy offset commit. In hybrid, the consumer offset is committed in the Kafka transaction, so it is not a separate span. The composite receive-to-emit span includes queueing and backlog; its high saturated value is not an individual database or Kafka commit time.

## On-CPU sampling

`perf record -F 999 --call-graph dwarf` captured ingestion and aggregator from load start until the ingestion process exited (82.530 seconds legacy; 86.982 seconds hybrid). `perf sched record` used a fixed 80-second window, matching the nominal 60-second schedule plus 20-second drain; it did not include the entire high-rate ingestion overrun. Both aggregator CPU profiles reported zero lost samples. `perf report` showed about 16K aggregator samples for legacy and 37K for hybrid.

| Profile | Highest sampled aggregator entries | Meaning and limit |
|---|---|---|
| Legacy | 9.80%, 5.96%, and 4.50% at unresolved kernel addresses | Kernel frames could not be named. The largest named user-space entry was `write` at 1.22%; then `cfree` at 0.60% and `__poll` at 0.55%. |
| Hybrid | `__kernel_clock_gettime` 39.15%; unresolved kernel address 4.04%; another unresolved address 2.57% (next unresolved address 2.21%) | The original profile made trace timestamp overhead a plausible hypothesis. The pinned trace-off comparison below did not support assigning that sample share to StageTrace: the symbol remained high with tracing disabled. It is not evidence that business computation itself consumes 39% CPU. Kernel entries remain unresolved. |

For hybrid, the next named user-space rows were `pthread_mutex_lock` at 1.70%, `clock_gettime` at 0.97%, and `mtx_unlock` at 0.88%. On-CPU sampling therefore does not identify a single dominant application function, and it cannot measure time spent waiting for PostgreSQL or Kafka.

## Off-CPU and scheduler evidence

`perf sched record` ran for the same 80-second load-plus-drain interval; `perf sched timehist --summary` reported:

| Mode | Context switches | Total task run time (ms) | Reported scheduling time (ms; `perf` marks ×10) |
|---|---:|---:|---:|
| Legacy | 1,063,390 | 799,743.868 | 80,014.141 |
| Hybrid | 999,465 | 796,819.564 | 80,005.416 |

These scheduler summaries show substantial task switching during the saturated interval and provide off-CPU scheduling evidence. They do not name the external wait reason for each deschedule; the operation spans provide the phase durations around durable PostgreSQL and Kafka boundaries. No per-stack off-CPU attribution is claimed.

`perf` warned that `/proc/{kallsyms,modules}` and kernel relocation symbols are restricted, that kernel samples may remain unresolved, and that kernel-module symbols cannot be resolved. I did not change Docker VM `kernel.kptr_restrict` or `perf_event_paranoid`; the original values were therefore unchanged. No host sysctl adjustment or privileged sysctl container was used.

## Flame graphs

These SVGs were generated from the new 999 Hz folded stacks:

![Legacy aggregator CPU flame graph](../../figures/pipeline-aggregator-legacy-2026-12-05.svg)

![Hybrid aggregator CPU flame graph](../../figures/pipeline-aggregator-hybrid-2026-12-05.svg)

![Legacy ingestion CPU flame graph](../../figures/pipeline-ingestion-legacy-2026-12-05.svg)

![Hybrid ingestion CPU flame graph](../../figures/pipeline-ingestion-hybrid-2026-12-05.svg)

The sample files and SVGs also remain in each profiled saturation artifact directory. Flame graph width is sampled CPU stack share; it is not wall-time share or a component latency breakdown.

## Reproduction and limits

Run the full matrix with `bench/run_latency_saturation_matrix.sh`. The 1,800 steps enable 999 Hz sampling and scheduler tracing; `bench/latency_span_report.sh` extracts operation span distributions. The decision rule, offered/acknowledged/consumed counts, and per-run latency buckets are documented in the [latency anatomy evidence](2026-12-05-latency-anatomy.md).

This evidence is synthetic and instrumented on a shared Docker VM. The two modes were not tested on a quiet host or across a scaled consumer group. It does not establish a production latency bound, quiet-host capacity, the 340K updates/s aspiration, or the 42 ms aspiration. It does not attribute unresolved kernel samples to disk, network, PostgreSQL, Kafka, scheduler, or another subsystem.

## Cost ranking and trace-off audit (pinned rerun)

The comparison below uses image ID `sha256:57f77e28c0df2d663cdcd86e51bb2b8364de15fc397c18741188b64e0eb9e3b0`, built from source-tree hash `e404727508bbf3cddde5e50398a8d7419b3d063005520f6781fc5bba15394968` (the full manifests are under [`pinned-build`](../../../bench/results/2026-12-05-checkpoint-durability-pinned-build/)). It repeats the legacy and hybrid per-record path at 180 trades/s with tracing off/on (three fresh runs each). Each baseline offered, acknowledged, and consumed 10,800 events. The four saturation profiles used an 1,800/s open-loop offer; tracing-on and tracing-off profiles are single paired runs. The full run index, raw artifacts, perf reports, and trace-off summary are under [`trace-overhead-pinned`](../../../bench/results/2026-12-05-trace-overhead-pinned/). The chart is [`trace-overhead-2026-12-05.svg`](../../figures/trace-overhead-2026-12-05.svg), generated by the Bash/AWK [`trace_overhead_chart.sh`](../../../bench/trace_overhead_chart.sh).

| Rank | Cost/result | Evidence and interpretation |
|---|---|---|
| 1 | Hybrid per-record durable boundary | In the trace-on 1,800/s run, PostgreSQL checkpoint p50/p99 was 1.998041/5.870208 ms; Kafka transaction including transactional offset commit was 1.855125/4.052833 ms. The direct consume→Kafka-commit span was 5.701583/13.615875 ms. These are single-run saturation spans, and separate p50/p99 values are not additive. |
| 2 | Pre-checkpoint processing | Consume→PostgreSQL-begin was 0.728583/2.156334 ms p50/p99 at the same point. It combines decode, dedup/ledger lookup, watermark and bar aggregation, and trace writes; those steps are not separated by existing spans. |
| 3 | `rdk:main` clock samples and trace-on throughput delta | At 1,800/s, `rdk:main` `__kernel_clock_gettime` was 47.62% with tracing off and 41.46% with tracing on. The separate `bar-aggregator` entry was 0.18% and 0.23%. This matched pair does not support assigning the earlier 39.15% sample share to stage tracing. Full-path consumed throughput was `15,194 / 60.019871` events/s off versus `13,576 / 74.294403` events/s on. The exact relative change is `100 × ((13,576 / 74.294403) / (15,194 / 60.019871) − 1)%`; it includes ingestion tracing and longer open-loop production time, so it is not an isolated aggregator per-record penalty. |

### Trace-off/trace-on result

At the 180/s baseline, all four mode/trace combinations consumed 10,800/10,800 events in each of three repetitions. The median `rdk:main`/`bar-aggregator` `__kernel_clock_gettime` sample shares were: legacy off 1.83%/0.43%, legacy on 1.49%/0.59%, hybrid off 53.06%/0.17%, and hybrid on 47.43%/0.24%. These are CPU sample shares, not fractions of record latency. The apparent hybrid `rdk:main` clock share persisted with tracing disabled; the aggregator-thread share changed by only 0.07 percentage points in the baseline medians. In the three trace-on 180/s buckets, the median first→last steady p99 was 87.177792→66.918500 ms for legacy and 4,294.030711→7,927.368921 ms for hybrid; the latter had persistent multi-second backlog. Trace-off has no per-event p99 output, and its hybrid Kafka lag gauge remained unavailable, so its 180/s run cannot be called sustainable solely from the 10,800/10,800 drain. The 180/s throughput point therefore does not provide evidence that stage tracing accounts for 39% of hybrid per-record time.

The trace-off [`5-second lag-sample buckets`](../../../bench/results/2026-12-05-trace-overhead-pinned/trace-off-lag-buckets.tsv) convert the available Kafka lag-message gauge to an estimated queue delay using the offered rate. They contain legacy rows only; the hybrid lag gauge was unavailable. These estimates describe a few sampled queue points per 10-second bucket and are not event-level latency percentiles.

At the 1,800/s hybrid step, the trace-off profile acknowledged all 108,000 offered events in 60.019871 seconds and consumed 15,194; the trace-on profile acknowledged 108,000, consumed 13,576, and took 74.294403 seconds to produce the offer. The measured rates are `15,194 / 60.019871` and `13,576 / 74.294403` consumed events/s; the exact relative change is given by the formula in the table. This is one paired run with tracing enabled, includes ingestion trace output, and cannot be assigned solely to the aggregator or divided into a trace-only per-record time. At the sampled clock symbol, tracing-on was lower by 6.16 percentage points for `rdk:main` and higher by 0.05 percentage points for the `bar-aggregator` entry. That small positive aggregator-thread delta is not enough to explain the 39.15% `rdk:main` value; no repeat saturation perf pair was run.

The trace-on step ladder's highest *drained* legacy offer was 360/s, but its steady 10-second enqueue→consume p99 grew from 2,748.141376 to 10,445.111213 ms and the buckets showed persistent multi-second lag. It therefore did not qualify as sustainable. Trace-off drained 360/s fully and consumed 40,637/43,200 at 720/s; per-event p99 is unavailable while tracing is off, so 360/s is only a drain-based ceiling candidate, not a strict predeclared-rule pass. Hybrid per-record had persistent lag at 180/s with tracing on (steady p99 3,223.442377→3,566.536543 ms in the D014 run), and did not drain 99% at 360/s or above in either trace state. These results agree with the D014 matrix: per-record has no sustainable tested step.

### Saturated hybrid per-record spans and unattributed time

The trace-on saturation path at 1,800/s is accounted for as follows. Each row is its own distribution; percentiles across rows must not be added.

| Path segment | p50 / p99 (ms) | Included work and limits |
|---|---:|---|
| `consume`→PostgreSQL begin | 0.728583 / 2.156334 | Deserialize, exact dedup/ledger lookup, watermark and bar aggregation; not split into individual timers. |
| PostgreSQL checkpoint | 1.998041 / 5.870208 | Durable per-record checkpoint transaction. |
| PostgreSQL commit→Kafka transaction begin | 0.812208 / 3.209458 | Gap between persistence and publish transaction. |
| Kafka transaction begin→commit | 1.855125 / 4.052833 | Includes transactional source-offset handling; offset commit is not separate. |
| Direct `consume`→Kafka commit | 5.701583 / 13.615875 | Complete measured post-poll record path. |

The post-poll `consume` mark is the left boundary, so time waiting inside `consumer.poll` is outside the measured budget and remains the unquantified part of the full poll-to-commit cycle. Stage trace writes occur between markers and are folded into surrounding spans; there is no isolated trace-only timer. Thus the post-poll path has no missing interval by timestamp boundary, but the poll-wait share and the trace-only share cannot be calculated from this instrumentation. The earlier ~40% “unattributed” estimate is not validated as trace overhead by this rerun.

`perf` still warned that kernel relocation and `/proc/{kallsyms,modules}` symbols were restricted. I did not change sysctls or use a privileged container. The high `rdk:main` vDSO symbol share also appears with stage tracing disabled; attributing it to a specific librdkafka or kernel path would require a symbol-complete profile and is not claimed here.

Reproduction commands, run from the repository root:

```sh
bash -n bench/trace_overhead_matrix.sh
bash bench/trace_overhead_matrix.sh --dry-run
ARRAKIS_TRACE_OVERHEAD_RESUME=1 bash bench/trace_overhead_matrix.sh bench/results/2026-12-05-trace-overhead-pinned
# Matched hybrid saturation perf runs used ARRAKIS_LATENCY_PERF_PROFILE=1 and
# ARRAKIS_LATENCY_PERF_FREQUENCY=999 with ARRAKIS_LATENCY_STAGE_TRACE=0 and =1.
bash bench/hybrid_record_attribution.sh \
  bench/results/2026-12-05-trace-overhead-pinned/saturation-perf/hybrid/trace-1/rate-1800/rep-1/aggregation.jsonl 1800
```

Earlier profile and source-audit artifacts remain useful historical evidence, but the pinned trace-off comparison supersedes the earlier attribution of the 39.15% clock sample to stage tracing. Kernel restrictions and all limitations above remain in force.
