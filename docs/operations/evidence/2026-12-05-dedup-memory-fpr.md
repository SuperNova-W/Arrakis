# Dedup memory and false-positive benchmark

## Result

The minimum-memory configuration in this sweep with observed FPR at or below D009's 1% limit remains the rotating Bloom hint configured for **12 bits per expected ID and 2 retained slices**. Its class-owned storage was **30,080 bytes** (1.504 bytes per 20,000 unique IDs); the macOS allocator live-bytes delta for constructing and using the hint was **32,848 bytes** (1.6424 bytes per ID). It returned positive for 55 of 10,000 never-seen probes: **0.55% observed FPR**. All 20,000 IDs had zero active-window false negatives. The exact durable decision remains mandatory after either Bloom result; the hint cannot suppress an event.

| Structure / bits per ID | Retained slices | Class-owned bytes per ID | Allocator-delta bytes per ID | Observed unseen-ID FPR |
|---|---:|---:|---:|---:|
| Exact TTL maps | 2, 4, 8 | N/A | 314.622 | 0% (exact membership) |
| Whole `BarAggregator` including bar constituents | 2 | N/A | 555.119 | 0% (exact membership) |
| Whole `BarAggregator` including bar constituents | 4 | N/A | 544.624 | 0% (exact membership) |
| Whole `BarAggregator` including bar constituents | 8 | N/A | 544.671 | 0% (exact membership) |
| Bloom / 4 | 2 | 0.504 | 0.516 | 28.50% |
| Bloom / 6 | 2 | 0.7544 | 0.8232 | 10.24% |
| Bloom / 8 | 2 | 1.004 | 1.028 | 4.08% |
| Bloom / 10 | 2 | 1.2544 | 1.4376 | 1.72% |
| **Bloom / 12** | **2** | **1.504** | **1.6424** | **0.55%** |
| Bloom / 16 | 2 | 2.004 | 2.052 | 0.12% |
| Bloom / 20 | 2 | 2.504 | 2.8712 | 0.03% |
| Bloom / 4 | 4 | 0.5088 | 0.520 | 47.91% |
| Bloom / 6 | 4 | 0.7584 | 0.8272 | 20.65% |
| Bloom / 8 | 4 | 1.008 | 1.032 | 8.84% |
| Bloom / 10 | 4 | 1.2592 | 1.4416 | 3.44% |
| Bloom / 12 | 4 | 1.5088 | 1.6464 | 1.34% |
| Bloom / 16 | 4 | 2.008 | 2.056 | 0.14% |
| Bloom / 20 | 4 | 2.5088 | 2.8752 | 0.04% |
| Bloom / 4 | 8 | 0.5184 | 0.528 | 73.11% |
| Bloom / 6 | 8 | 0.768 | 0.8352 | 36.48% |
| Bloom / 8 | 8 | 1.0176 | 1.040 | 15.67% |
| Bloom / 10 | 8 | 1.2672 | 1.4496 | 6.81% |
| Bloom / 12 | 8 | 1.5168 | 1.6544 | 2.45% |
| Bloom / 16 | 8 | 2.016 | 2.064 | 0.36% |
| Bloom / 20 | 8 | 2.5184 | 2.8832 | 0.06% |

The previous figure labeled the full-aggregator live-allocation delta as the exact TTL set: it reported **544.624–555.119 bytes per ID** for these runs. The isolated production-shaped dedup maps measured **314.622 bytes per ID**. The old value included active bar state and per-bar constituent `trade_event_ids`; the new whole-aggregator row is retained with an explicit label. The two structures use the same macOS live-allocation-delta method, so the exact-map and Bloom allocator-delta columns are comparable at this measurement level. This is not an RSS measurement.

The SVG visualizes Bloom class-owned bytes against observed FPR; the complete row-by-row memory measurements, counts, FNR, timings, and seeds are in [results.csv](../../../bench/dedup/results.csv). The chart is [dedup-memory-fpr.svg](../../figures/dedup-memory-fpr.svg).

## Method

- Deterministic C++20 benchmark uses the production `BarAggregator`, the production `RotatingBloomHint`, and an isolated exact TTL cache with the same C++ container types and key/value shapes as the aggregator: `unordered_map<string, DedupState>` plus `unordered_map<string, multimap<uint64_t, string>>`. Each ID is held both as the exact map key and as the time-index value. `DedupState` contains a symbol string, event timestamp, and 64-character semantic digest string, matching the production value shape. It runs the same ID stream and event-time TTL eviction rule. Cuckoo was not evaluated.
- For each TTL horizon, generated 20,000 unique IDs shaped like `session:record:frame:trade`, then replayed 5,000 IDs (20% duplicate rate of the 25,000-event stream). IDs span 2, 4, or 8 one-minute slices. Event-time TTL equals the number of retained slices. Bloom sizing sweeps 4, 6, 8, 10, 12, 16, and 20 bits per expected ID.
- The exact-map and whole-aggregator `allocator_delta_bytes` values are the change in macOS `malloc_zone_statistics` live bytes around population of the relevant structure. The isolated exact measurement includes only its two dedup maps. The separately labeled whole-aggregator measurement includes all aggregator allocations, including active bar state and bar constituent IDs.
- Bloom `memory_bytes` is `RotatingBloomHint::owned_bytes()` (class-owned bucket and word storage, excluding allocator metadata). Bloom `allocator_delta_bytes` is the macOS live-bytes delta around hint construction and the same insert/query workload; it includes allocator rounding and metadata as visible in that process-wide statistic. The CSV reports both values. These allocator deltas are process-level live-byte measurements on a shared host, not per-object allocator instrumentation; unrelated concurrent allocation activity may add noise.
- Bloom FPR probes are 10,000 deterministic, unique IDs never inserted. Active known-ID FNR is checked before expiry. The FNR after advancing beyond retention is reported separately: all 20,000 old IDs become Bloom negatives (100% for that expired cohort). These IDs are outside the configured TTL horizon, and an exact durable ledger still makes the final decision.
- Timings cover one native single-threaded pass of exact map operations, `BarAggregator::onTrade`, or Bloom `maybe_contains`+`insert`, including the generated 20% replay workload. These native macOS microbenchmark results on a shared machine are not service latency, end-to-end latency, or a production throughput claim.
- GoogleTest exercises duplicate handling, expiry behavior, and the `bloom_exact` classification rule: every never-seen ID reaches exact insertion even when the probabilistic hint is positive. This gives zero valid-event suppression by construction in bloom-exact mode; it does not claim that every possible production persistence failure mode was simulated here.

## Reproduction

From the repository root:

```sh
cmake -S bench -B /private/tmp/arrakis-dedup-build -DARRAKIS_SANITIZER=none
cmake --build /private/tmp/arrakis-dedup-build --target arrakis-dedup-benchmark arrakis_dedup_tests -j 4
/private/tmp/arrakis-dedup-build/dedup/arrakis-dedup-benchmark bench/dedup/results.csv docs/figures/dedup-memory-fpr.svg
ctest --test-dir /private/tmp/arrakis-dedup-build -R arrakis_dedup_tests --output-on-failure
cmake -S bench -B /private/tmp/arrakis-dedup-asan -DARRAKIS_SANITIZER=address-undefined -DCMAKE_BUILD_TYPE=Debug
cmake --build /private/tmp/arrakis-dedup-asan --target arrakis_dedup_tests arrakis-dedup-benchmark -j 4
ctest --test-dir /private/tmp/arrakis-dedup-asan -R arrakis_dedup_tests --output-on-failure
```

Both native and ASan/UBSan GoogleTest runs passed (1/1). `command -v gnuplot` returned no path, so the benchmark writes SVG directly in C++. No dependencies were downloaded and no Docker commands were run.

## Environment and limits

- Run date: 2026-12-05.
- Host: Darwin 27.2.0, arm64, Apple M5 (`Yashs-MacBook-Air-4.local`).
- Compiler: AppleClang 21.0.0.21000401; CMake 4.4.0; GoogleTest 1.17.0.
- Seeds: event selection `104372539625989` (`0x5eed20261205`); Bloom hash `1260231292` (`0x4b1d9a7c`). Unseen probes are derived from the event seed. The benchmark is deterministic except timing and allocator deltas may vary across runs.
- Results characterize one synthetic ID shape, one symbol, one shared native host, and one FPR query sample per configuration. The exact-cache and Bloom allocator readings use process-wide live-byte deltas; they can be affected by shared-host allocation noise. At 10,000 probes, rare observed rates have sampling uncertainty. The selected row is an observed ≤1% result for this fixed probe set, not a universal bound for other ID distributions or occupancies.
- The production class's hash count and Bloom bucket behavior are measured as implemented. The rising FPR with longer retention shows that sizing must account for active-slice load; the same bits-per-ID value does not imply the same FPR at every slice count.
- Expiry tests show the expected hint misses after rotation. They do not represent valid-event loss in the production `bloom_exact` path, because a negative hint still proceeds to exact durable verification and insert.
