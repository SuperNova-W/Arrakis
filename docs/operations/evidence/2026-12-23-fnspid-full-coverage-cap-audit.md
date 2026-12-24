# FNSPID news coverage cap audit — 2026-12-23

## Finding and change

`arrakis-build-sector-finbert-embedding-cache` applied the article inference cap. Its positional
limit defaulted to 1,000 unique token inputs and `0` was already treated internally as uncapped.
`train_xgboost.cpp` records `news_input_cap` and `news_input_sampling` in model manifests; it does
not sample input dataset rows. The deployed per-sector manifests say `1000` and
`deterministic_evenly_spaced_per_sector`, but the cache builder's old behavior selected the first
unique model inputs in source order. That is an additional mismatch in the recorded provenance.

The cache builder now accepts `ARRAKIS_FINBERT_CACHE_LIMIT=0|none|unlimited`, and its positional
limit also accepts `none` or `unlimited`. Its manifest records the selected limit and actual sampling
policy. `backend/scripts/build_full_sector_finbert_cache.sh` writes to the versioned
`backend/data/fnspid/sector_training_full/finbert_cache_v1` path, supports an uncapped resumable run,
and writes SHA-256 checksums. Existing pinned training CSVs and deployed artifacts were not changed.

## Corpus and runtime evidence

The normalized source is 260,560 rows across all 11 supported ETFs, with 222,954 unique FinBERT
token inputs and 229,751 unique content hashes under the builder's filters. The source and generated
bounded cache checksums are in the sibling `SHA256SUMS`. The cache manifest records all 260,560
article occurrences and 1,026 eligible dates/sectors, but only one embedding was computed in this
bounded run. Existing deduplication and date eligibility remain active; the source was already
filtered using historical holdings and conservative next-session date assignment. FNSPID publication
timestamps remain unverified/date-only, so this is not proof of real publication-time availability.

The throughput sample inferred 100 unique inputs in 12.56 seconds (7.96 inputs/second) with batch
size 64 on this machine. At that observed rate, 222,954 inputs project to approximately 7.8 hours
of FinBERT inference. The one-input full-range scan took 0.86 seconds of inference after scanning
the source. This estimate excludes aggregation, model fitting, and filesystem variability.

## 2023 article coverage

The old counts below come from the pinned `sector_training/<ETF>.csv` daily `article_count` feature.
The full corpus counts come from the full-range occurrence scan and count normalized eligible article
occurrences and distinct trading dates before FinBERT inference. These are article-coverage
measurements; they do not imply complete sentiment/embedding features.

| ETF | Existing news days / 249 | Existing article count sum | Full corpus news days | Full corpus occurrences |
|---|---:|---:|---:|---:|
| XLB | 170 | 263 | 179 | 2,420 |
| XLC | 148 | 193 | 179 | 2,576 |
| XLE | 172 | 261 | 179 | 3,638 |
| XLF | 164 | 260 | 179 | 5,263 |
| XLI | 232 | 336 | 240 | 12,796 |
| XLK | 166 | 308 | 167 | 18,075 |
| XLP | 165 | 233 | 179 | 4,284 |
| XLRE | 159 | 263 | 167 | 2,172 |
| XLU | 152 | 247 | 167 | 2,350 |
| XLV | 162 | 214 | 167 | 6,610 |
| XLY | 178 | 328 | 179 | 13,654 |

## Model comparison status

The existing model metrics are the unchanged deployed baseline. A valid before/after model
comparison cannot be reported yet: this repository has no all-sector daily feature aggregator that
joins the full occurrence table to the shared FinBERT output cache, and the bounded run intentionally
contains only one inferred input. Training the candidate models from that cache would produce
incomplete features. No candidate models were trained, so after values are unavailable rather than
fabricated.

| ETF | Baseline AUC | Baseline accuracy | Majority base rate | Baseline log loss | Trees run / selected | After |
|---|---:|---:|---:|---:|---:|---|
| XLB | 0.471141 | 0.546185 | 0.546185 | 0.690133 | 21 / 1 | pending full features |
| XLC | 0.465400 | 0.542169 | 0.542169 | 0.696179 | 24 / 4 | pending full features |
| XLE | 0.492178 | 0.477912 | 0.522088 | 0.694620 | 21 / 1 | pending full features |
| XLF | 0.496837 | 0.518072 | 0.510040 | 0.695770 | 26 / 6 | pending full features |
| XLI | 0.504737 | 0.526104 | 0.538153 | 0.692497 | 28 / 8 | pending full features |
| XLK | 0.494213 | 0.578313 | 0.578313 | 0.681441 | 21 / 1 | pending full features |
| XLP | 0.541677 | 0.514056 | 0.514056 | 0.695028 | 22 / 2 | pending full features |
| XLRE | 0.501388 | 0.510040 | 0.510040 | 0.696574 | 21 / 1 | pending full features |
| XLU | 0.484962 | 0.489960 | 0.510040 | 0.703919 | 21 / 1 | pending full features |
| XLV | 0.506783 | 0.518072 | 0.518072 | 0.692907 | 21 / 1 | pending full features |
| XLY | 0.500434 | 0.586345 | 0.590361 | 0.680829 | 27 / 7 | pending full features |

All baseline metrics use the identical 249-row 2023 test windows in the existing per-sector model
metrics. Their accuracy is at or close to the majority-class baseline and the AUCs are near 0.5;
this provides no evidence of a stable directional edge.

## Reproduction

```sh
cd backend
cmake --build build/local --target arrakis-build-sector-finbert-embedding-cache -j 4
ARRAKIS_FULL_SECTOR_LIMIT=100 ./scripts/build_full_sector_finbert_cache.sh
ARRAKIS_FULL_SECTOR_UNCAPPED=1 ./scripts/build_full_sector_finbert_cache.sh
```

The last command resumes from the same cache index and computes remaining FinBERT inputs. Do not
replace `sector_articles_fresh_2026-11-08.csv` or change the date/model/tokenizer configuration
mid-run. Retraining is still pending a C++ daily all-sector aggregation path that consumes the
complete cache without dropping occurrence-level sector membership.

## 2026-12-23 all-sector aggregation implementation

Added `arrakis-build-full-sector-training`, a C++20 all-sector daily panel builder. It joins
`article_occurrences.csv` to the FinBERT index/matrices, resolves each symbol's historical SEC
weight with the point-in-time membership resolver, moves each association to the preceding ETF
market session, and delegates all 27 news features to the shared `aggregate_daily` implementation
(`finbert-daily-news-aggregation-v1`). The builder preserves the market features and labels from
the existing sector CSVs. Per-sector dataset hashes, cache policy, cache coverage counts, input
checksums, and feature-schema hash are recorded in the full-training manifest.

A bounded 1,000-input cache was inferred in 78.66 seconds. Aggregation consumed all 260,560
occurrence rows and found 1,456 occurrences with cached inference and valid membership. The
resulting panels have 2023 nonzero-news days as follows: XLB 5, XLC 0, XLE 3, XLF 3, XLI 21,
XLK 4, XLP 12, XLRE 2, XLU 6, XLV 6, XLY 3. The pinned datasets have 148–232 such days per
sector. This is insufficient for a meaningful 2023 model comparison, so no candidate model was
trained and all after-model metrics remain pending full inference.

Parity status: the date, 9 market features, and target columns match the existing rows exactly for
all 11 sectors. News-feature parity is not established. The available 1,000-row cache is globally
capped and selects the first unique inputs in source order, while the deployed manifests record
1,000 deterministically evenly spaced inputs per sector. The bounded cache also lacks inference
for the other 221,954 unique model inputs. Therefore any changed 27-column news vector is explained
by incomplete, differently sampled FinBERT coverage; it cannot demonstrate that this aggregation
reproduces the legacy cap. The complete/full-feature output has not been produced.

Build and run checks:

```sh
cd backend
cmake --build build/local --target arrakis-build-full-sector-training arrakis-build-sector-finbert-embedding-cache -j 4
ARRAKIS_FULL_SECTOR_LIMIT=1000 ./scripts/build_full_sector_finbert_cache.sh
./build/local/services/news_nlp/arrakis-build-full-sector-training \
  data/fnspid/normalized/sector_articles_fresh_2026-11-08.csv \
  data/fnspid/sector_training_full/finbert_cache_v1 \
  data/fnspid/sector_training data/fnspid/sector_training_full
ARRAKIS_FULL_SECTOR_UNCAPPED=1 ./scripts/build_and_train_full_sector_news.sh
```

The final command is documented only; it was not run because it would launch the approximately
7.8-hour uncapped inference job. The bounded output is a pipeline smoke result, not an ML result.

## 2026-12-23 sampled parity audit follow-up

The cache builder now supports the deployed cap label `deterministic_evenly_spaced_per_sector`.
For the bounded parity run it selects 1,000 eligible article rows per ETF in normalized-source
order using evenly spaced endpoints, then deduplicates the selected rows by exact token-input hash
for inference. It records each selected occurrence in `article_occurrences.csv`; the all-sector
panel builder aggregates only those selected occurrences for capped runs. This prevents an
inferred input selected once from causing every matching article occurrence in the corpus to be
included in the capped panel. The regression check is
`backend/scripts/check_full_sector_news_parity.sh <candidate-dir> [reference-dir]` and checks row
dates plus all 27 news columns with an absolute/relative tolerance of 1e-6.

The sampled inference completed 10,879 unique model inputs in 884.76 seconds, with zero inference
failures. The sampled occurrence file marked 11,000 rows (1,000 per sector). Despite matching that
cap, the resulting features do not match the pinned CSVs: 26 of the 27 news features differ in
every sector; `macro_news_count` is the only matching feature. `article_count` differs on 356–442
rows per sector, positive/negative/neutral proportions and embeddings differ on roughly 790–895
rows, and `entity_weighted_sentiment` and `holding_sentiment` differ on 823–895 rows. The latter
two differences are explained by the current builder applying SEC holding percentages to the
article sentiment weights, while the pinned values commonly equal the unweighted
`average_sentiment`. The other news differences reflect different retained article sets and/or
source aggregation provenance. The complete row/feature/value difference list is
`backend/artifacts/fnspid-evenly-spaced-parity/differences.csv`; the compact per-sector feature
counts and first differing row/value are in `check-summary.log`. Dates and copied market/target
columns remain unchanged by the builder.

| ETF | News features differing / 27 | Row-feature mismatches |
|---|---:|---:|
| XLB | 26 | 16,555 |
| XLC | 26 | 18,018 |
| XLE | 26 | 16,961 |
| XLF | 26 | 17,920 |
| XLI | 26 | 19,530 |
| XLK | 26 | 17,147 |
| XLP | 26 | 18,310 |
| XLRE | 26 | 16,109 |
| XLU | 26 | 17,371 |
| XLV | 26 | 18,685 |
| XLY | 26 | 17,570 |

Exact legacy sample parity cannot be recovered from repository evidence: deployed model manifests
record only the policy name and cap, without the selected input hashes, source checksum, sorting
key, endpoint/index formula, or sample manifest. The available normalized corpus has 260,560
occurrence rows and 222,954 unique model inputs, while earlier project notes describe a different
204,000-input corpus. The current evenly spaced source-order sample is therefore a reproducible
interpretation of the policy label, but the observed news-feature differences are not benign and
cannot be attributed row-by-row to a specific legacy sample. No uncapped inference was started
because the requested parity gate remains unmet; the candidate panel and mismatch summary are in
`backend/artifacts/fnspid-evenly-spaced-parity/` for review. Do not compare candidate model metrics
from this panel to the deployed baselines.

## New comparison baseline decision and uncapped run

The root decision abandons exact parity with the legacy pinned `sector_training/*.csv` datasets as
a gate. Their manifests omit selected input hashes, the ordering key, and the index formula; the
available corpus differs from the documented corpus; and the legacy XLK `holding_sentiment` and
`entity_weighted_sentiment` equal `average_sentiment` on all 743 news days, indicating the holding
weights were not applied. The new baseline is the C++ builder's per-sector sampled occurrence
selection with SEC holding weights. This decision is also recorded as D016 in `DECISIONS.md`.

The apples-to-apples runner is
`backend/scripts/compare_full_sector_news_coverage.sh`. It rebuilds full and capped panels with the
same C++ builder, trains each sector with the same chronological split and XGBoost configuration,
checks that the 2023 test dates and labels match, and writes `before_after_2023.tsv`. The full-panel
CSVs retain the date and named news columns used by the news join in
`backend/services/ml_model/src/build_features_v3.cpp`; the intended full-coverage input directory
is the runner's `panels/full/` artifact subdirectory. The existing feature builder still selects
its news directory in source, so wiring that path into it remains a separate integration change.

The pipeline smoke run passed using the existing 10,879-input deterministic per-sector cache at
`backend/artifacts/fnspid-evenly-spaced-parity/cache/`. It used that same small cache for both
comparison legs to validate the builder, model training, identical test rows, and TSV generation;
it is not a coverage comparison. Outputs are in
`backend/artifacts/full-sector-news-comparison-smoke-20261224-2/`.

The uncapped inference is running with `ARRAKIS_FULL_SECTOR_UNCAPPED=1`, resuming the versioned
cache at `backend/data/fnspid/sector_training_full/finbert_cache_v1/`. Earlier detached attempts
exited before inference: two ended during a competing CMake rebuild and one ended when its shell
session closed. The active attempt skips that unnecessary rebuild and is held by a live launcher
session. Active run details:

- Start UTC: `2026-12-24T02:17:53Z`
- PID: `29910`
- Log: `backend/artifacts/finbert-full-run-20261224T021753Z/run.log`
- PID file: `backend/artifacts/finbert-full-run-20261224T021753Z/pid.txt`
- Projected inference finish: approximately `2026-12-24T10:05Z`, based on 222,954 inputs at the
  prior measured 7.96 inputs/second; this excludes scan, aggregation, and training time.
- Chained comparison output: `backend/artifacts/finbert-full-run-20261224T021753Z/comparison/`
- Progress samples: 1,128 completed entries at +1:08; 1,960 at +2:23; 2,728 at +3:35. The cache
  manifest reported zero failures at the last sample. The cache index is flushed after each batch.
