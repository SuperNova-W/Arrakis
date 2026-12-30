# Latency anatomy evidence — 3-run steady-state stage distributions — 2026-12-05

**This revision supersedes the earlier steady-state tables in this note.** Earlier artifacts and the original charts remain retained. This revision adds per-stage p50/p99/p99.9, raw-sample pooled percentiles, watermark→emit, and a separately measured receive→emit distribution. It does not claim the aspirational 42 ms target.

## Method

The six isolated baseline repetitions are `bench/results/2026-12-05-latency-{legacy,hybrid}-{1,2,3}/`. Each raw input is `tmp/steady_state.{ingestion,aggregation}.jsonl`; the harness excludes the first 30 seconds as cold start. The load was an open-loop synthetic Finnhub-format fixture offered at 180 trades/s for 220 seconds, followed by a 5-second drain. Each run used fresh Kafka/PostgreSQL state, six partitions, one consumer, one ingestion process, and one aggregator process. Both modes aggregate 60-second bars with 5-second allowed lateness. Legacy uses the default `fixed_event_time_lag` policy; hybrid uses `feed_idleness` and a configured 500 ms idle timeout (`watermark_idle_timeout_ns: 500000000`).

Durations are from HDR Histogram, microsecond recording precision, three significant digits, and `hdr_value_at_percentile`; sub-microsecond values are rounded up to the next microsecond before recording. No coordinated-omission correction is applied. For each mode, the pooled column is computed by giving the C++ reporter all three runs' raw traces, after prefixing event and parent IDs with the run identity so repeated fixture identities cannot collide. It is not an average of per-run percentiles. Counts are valid samples for that span. End-to-end is a many-to-many raw-occurrence→bar-output lineage distribution, so its count is edges and can be about twice the unique trade count. Percentiles of independent spans are not additive.

Steady-state spans cover receive→parse, parse→spool append, spool append→enqueue begin, enqueue call, enqueue-return→produce-ack, ack→consume, consume→watermark passed, and watermark-passed→emit. The additionally requested enqueue-begin→produce-ack span is reported as a composite that contains the enqueue-call interval; it overlaps and must not be added to it. End-to-end receive→emit is listed separately in the final row and is never obtained by summing span percentiles. Cross-process pairs are accepted only when the verified Linux boot/time-namespace monotonic clock domain matches. The 42 ms target remains aspirational.

## Legacy

Values are `p50 / p99 / p99.9 ms (n)`.

| Consecutive stage | Run 1 | Run 2 | Run 3 | Pooled raw samples |
|---|---:|---:|---:|---:|
| Receive→parse | 0.035 / 0.074 / 0.117 (34,182) | 0.036 / 0.074 / 0.164 (34,200) | 0.033 / 0.073 / 0.087 (34,200) | 0.035 / 0.074 / 0.088 (102,582) |
| Parse→spool append | 3.023 / 7.139 / 18.479 (34,182) | 3.007 / 8.231 / 13.495 (34,200) | 3.023 / 6.751 / 20.447 (34,200) | 3.017 / 7.623 / 17.407 (102,582) |
| Spool append→enqueue begin | 0.919 / 2.153 / 5.219 (34,182) | 0.940 / 2.711 / 4.895 (34,200) | 0.912 / 2.099 / 4.611 (34,200) | 0.923 / 2.329 / 4.831 (102,582) |
| Enqueue call | 0.032 / 0.085 / 0.182 (34,182) | 0.032 / 0.098 / 0.265 (34,200) | 0.032 / 0.085 / 0.185 (34,200) | 0.032 / 0.090 / 0.206 (102,582) |
| Enqueue return→produce ack (non-overlapping residual) | 1.432 / 3.139 / 5.543 (34,182) | 1.435 / 3.841 / 6.767 (34,200) | 1.410 / 3.417 / 8.551 (34,200) | 1.426 / 3.441 / 6.667 (102,582) |
| Enqueue begin→produce ack (composite; overlaps enqueue call) | 1.466 / 3.205 / 5.615 (34,182) | 1.470 / 3.921 / 6.851 (34,200) | 1.444 / 3.483 / 8.639 (34,200) | 1.461 / 3.511 / 6.783 (102,582) |
| Produce ack→consume | 20.847 / 52.447 / 78.783 (34,181) | 20.975 / 52.447 / 71.807 (34,200) | 20.735 / 56.319 / 102.655 (34,199) | 20.863 / 53.631 / 85.247 (102,580) |
| Consume→watermark passed | 204.671 / 238.079 / 271.615 (34,146) | 204.287 / 239.359 / 264.191 (34,164) | 204.543 / 243.071 / 314.879 (34,164) | 204.415 / 239.743 / 276.479 (102,474) |
| Watermark passed→emit | 1.987 / 438.015 / 453.119 (68,238) | 1.979 / 437.759 / 453.119 (68,274) | 1.990 / 440.575 / 465.919 (68,274) | 1.985 / 438.783 / 456.703 (204,786) |
| **End-to-end receive→emit (separate)** | **243.071 / 654.335 / 667.135 (68,238)** | **243.327 / 654.847 / 671.231 (68,274)** | **243.071 / 655.359 / 684.543 (68,274)** | **243.199 / 654.847 / 673.279 (204,786)** |

## Hybrid

Values are `p50 / p99 / p99.9 ms (n)`.

| Consecutive stage | Run 1 | Run 2 | Run 3 | Pooled raw samples |
|---|---:|---:|---:|---:|
| Receive→parse | 0.023 / 0.053 / 0.174 (34,182) | 0.023 / 0.046 / 0.083 (34,182) | 0.023 / 0.055 / 0.150 (34,182) | 0.023 / 0.053 / 0.133 (102,546) |
| Parse→spool append | 3.503 / 11.455 / 25.439 (34,182) | 3.503 / 8.479 / 17.951 (34,182) | 3.359 / 11.455 / 23.935 (34,182) | 3.457 / 10.575 / 23.663 (102,546) |
| Spool append→enqueue begin | 1.115 / 3.657 / 11.935 (34,182) | 1.123 / 2.775 / 5.539 (34,182) | 1.083 / 3.227 / 10.583 (34,182) | 1.106 / 3.183 / 10.343 (102,546) |
| Enqueue call | 0.041 / 0.138 / 0.501 (34,182) | 0.041 / 0.120 / 0.230 (34,182) | 0.040 / 0.133 / 0.366 (34,182) | 0.041 / 0.130 / 0.359 (102,546) |
| Enqueue return→produce ack (non-overlapping residual) | 1.535 / 4.939 / 10.191 (34,182) | 1.529 / 3.953 / 6.003 (34,182) | 1.512 / 4.359 / 7.883 (34,182) | 1.525 / 4.387 / 7.963 (102,546) |
| Enqueue begin→produce ack (composite; overlaps enqueue call) | 1.576 / 5.067 / 10.487 (34,182) | 1.572 / 4.053 / 6.083 (34,182) | 1.552 / 4.455 / 7.955 (34,182) | 1.567 / 4.487 / 8.271 (102,546) |
| Produce ack→consume | 6,922.239 / 7,229.439 / 7,299.071 (33,928) | 6,758.399 / 7,147.519 / 7,196.671 (33,818) | 8,462.335 / 9,486.335 / 9,568.255 (33,366) | 7,000.063 / 9,314.303 / 9,543.679 (101,112) |
| Consume→watermark passed | 203.007 / 327.679 / 500.223 (33,892) | 202.751 / 320.511 / 395.007 (33,782) | 203.135 / 349.695 / 485.375 (33,330) | 203.007 / 334.847 / 461.567 (101,004) |
| Watermark passed→emit | 6.107 / 467.199 / 593.407 (67,714) | 6.151 / 468.991 / 548.351 (67,514) | 6.195 / 479.743 / 593.407 (66,612) | 6.147 / 471.551 / 576.511 (201,840) |
| **End-to-end receive→emit (separate)** | **7,200.767 / 7,737.343 / 7,847.935 (67,714)** | **7,077.887 / 7,675.903 / 7,770.111 (67,514)** | **8,716.287 / 9,830.399 / 10,100.735 (66,612)** | **7,303.167 / 9,682.943 / 10,002.431 (201,840)** |

## Where the milliseconds go

In legacy, the pooled end-to-end median is 243.199 ms. The largest median stage is consume→watermark passed at 204.415 ms; this is the event-time finalization wait. It is policy latency: bars are 60-second windows (`bar_interval_seconds: 60`), the fixed-lag watermark trails maximum event time by 5 seconds (`allowed_lateness_seconds: 5`), and no idle timeout is configured for this legacy policy. The fixture advances event time in steps, so the wait is not a fixed 60 seconds; it is the remaining event-time progress needed to close the relevant window plus configured lateness. The pooled p99 end-to-end is 654.847 ms. The largest p99 phase is watermark-passed→emit at 438.783 ms, followed by consume→watermark at 239.743 ms; therefore the watermark wait dominates the median, while post-watermark output work contributes the largest p99 tail. These are measured distributions and are not additive percentile decompositions.

Hybrid is much slower at the tested load because each trade takes a PostgreSQL checkpoint transaction followed by a Kafka transaction that includes the consumed offset. At the 180/s saturation step, these measured p50 spans were 1.566 ms and 1.672 ms per consumed record; a serial floor estimate from their p50 sum is `1 / (0.001566 + 0.001672) ≈ 309 records/s`. This is an estimate, not a measured capacity, and ignores other work and concurrency. Their separately measured p99 values were 4.886 ms and 3.539 ms; do not sum p99s. The baseline hybrid 220-second repetitions observed 33,928 / 33,818 / 33,366 records against 34,182 acknowledged in the 5-second drain. However, the separate saturation trial at 180/s consumed all 10,800 of 10,800 acknowledgements by the 20-second drain and passed the predeclared stability rule. Thus the saved evidence does **not** support saying hybrid was unsustainable at 180/s under that rule; it did fail at 360/s (12,639 of 21,600 consumed). The hybrid p99 end-to-end at 180/s baseline is several seconds, chiefly the ack→consume backlog span, not the watermark policy.

## Charts and reproduction

The two per-mode SVGs show the three repetitions' p99 stage distributions, including separate watermark→emit and receive→emit rows. End-to-end is plotted independently and no span percentiles are summed.

![Legacy stage p99](../../figures/latency-anatomy-legacy-2026-12-05.svg)

![Hybrid stage p99](../../figures/latency-anatomy-hybrid-2026-12-05.svg)

Reproduce the run reports and raw-sample pooled distributions with the built reporter (run prefixes are applied to avoid repeated fixture IDs colliding across repetitions):

```sh
cmake --build backend/build/v2-bench --target arrakis-trace-report -j2
backend/build/v2-bench/arrakis-trace-report bench/results/2026-12-05-latency-legacy-1/tmp/steady_state.ingestion.jsonl bench/results/2026-12-05-latency-legacy-1/tmp/steady_state.aggregation.jsonl
```

For pooled reports, apply a run prefix to each trace record's `event_id`, nonempty `parent_id`, and `session`, concatenate the three runs' steady-state ingestion and aggregation JSONL files, then pass the result to `arrakis-trace-report`. The exact prefix transform used was `jq -c --arg p 'legacy-1/' 'if .event_id then .event_id=$p+.event_id else . end | if (.parent_id? // "") != "" then .parent_id=$p+.parent_id else . end | if .session? then .session=$p+.session else . end'` (change the prefix per run and mode). Generate charts with `bash bench/latency_chart.sh <run-1-report.json> <run-2-report.json> <run-3-report.json> <output.svg>`.

All input traces, original reports, environment records, and lineage audits are retained under the six run directories. Saturation artifacts and their decision rule are in `bench/results/2026-12-05-latency-saturation-{legacy,hybrid}-{180,360,720,1440,1800}/` and `bench/results/2026-12-05-latency-saturation-matrix.tsv`.

## Root review note (2026-12-05)

Bucketing hybrid `produce_ack → consume` lag by 30 s of run time (from the saved
`bench/results/2026-12-05-latency-hybrid-{1,2,3}/` traces) shows a ~4–8 s backlog forming in the
first 30–60 s that never drains for the rest of the run: runs 1 and 2 hold roughly flat at
p50 ≈ 6.5–7.1 s, and run 3 grows from 7.94 s to 9.46 s p50. A backlog that persists while the
offered rate is constant means the hybrid consumer's effective capacity at this configuration is
about equal to the 180 trades/s offered rate (run 3 slightly below it). The p50-based serial-floor
estimate of ~309 records/s (PG checkpoint p50 + Kafka transaction p50) therefore omits roughly 40% of
the real per-record cost; that remaining time is not yet attributed. Hybrid at 180 trades/s is
reported as "at capacity", not as sustainable headroom.
