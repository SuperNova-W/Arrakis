# H009 volatility-scaled return ranking preregistration — 2026-12-24

## Question

Does cross-sectional ranking by forward return divided by trailing realized volatility improve
selection-period ranking quality and net top-three portfolio outcomes over raw-return ranking and
simple baselines? H009 is a development experiment only unless its gates pass.

## Fixed target and data timing

- Primary horizon: 5 sessions. Secondary descriptive horizon: 20 sessions.
- Executable forward return remains `close[t+h] / open[t+1] - 1`.
- Ranking target is that return divided by trailing 20-session standard deviation of close-to-close
  log returns through feature date `t`, scaled by `sqrt(h)`. No return or volatility value after
  `t` is used in the scale. If historical volatility is zero, use a fixed denominator floor of
  `1e-6`; skip any non-finite values.
- Cross-sectional relevance is average rank of this risk-scaled value across all 11 sector ETFs.
  News, embedding, sector ID and revised monthly macro columns remain excluded by the existing
  81-feature allowlist.
- Feature dates end 2022-10-31 and market price rows end 2022-12-31. The 2023 holdout is not read
  into labels or model folds.

## Walk-forward and comparison

- Use the existing 40 expanding monthly folds from July 2019 through October 2022, six preceding
  validation months, a 20-session purge at boundaries, seed 42, `rank:pairwise`, and validation-only
  early stopping by within-date Spearman rank IC. Do not tune parameters or thresholds on test
  folds.
- Score rank IC against the risk-scaled target and compare the fixed 21-session momentum and
  MA20/50 rank baselines on the same labels. H007's rank IC uses a different raw-return target, so
  it is not a directly comparable rank-IC baseline. Compare costed raw-return portfolio outcomes
  with H007 as a separate strategy reference because both portfolios use the same executable
  return window and dates.
- Use the same non-overlapping 5-session cost-aware portfolio protocol and 1/2/2 bp fee/spread/
  slippage assumptions as H007. Report Sharpe, Sortino, CAGR, max drawdown, turnover, hit rate,
  profit factor and baselines.
- Bootstrap 10,000 fold means for rank IC and top-three raw-return excess over equal weight. Report
  multiplicity across the two horizons and the earlier H007 target experiment; do not present
  exploratory 20-session results as a second independent holdout candidate.

## Holdout gate

Open one H009 2023 holdout look only if the 5-session candidate's mean rank IC against its
risk-scaled target is positive with a fold-bootstrap lower 95% bound above zero, and its mean net
top-three excess vs equal weight is positive with a fold-bootstrap lower 95% bound above zero.
Otherwise close H009 without 2023 access. Any holdout evaluation must freeze the data/schema hashes,
feature order, model parameters, threshold and costed strategy in a new ledger entry first.

The H009 panel is not yet built or scored at registration. The running FinBERT inference process
retains CPU priority; no XGBoost fold job will start until that process finishes.

## Dataset construction check — 2026-12-24

After registration, both datasets were built with the frozen cutoff and target:

```sh
backend/build/v2-ranking-dev/arrakis-build-forward-return-rank-dataset \
  backend/data/features_v3_1/pooled.csv backend/data/history \
  backend/artifacts/risk-adjusted-ranker-20261224/dataset_5d.csv \
  5 2022-10-31 2022-12-31 volatility_scaled_return
backend/build/v2-ranking-dev/arrakis-build-forward-return-rank-dataset \
  backend/data/features_v3_1/pooled.csv backend/data/history \
  backend/artifacts/risk-adjusted-ranker-20261224/dataset_20d.csv \
  20 2022-10-31 2022-12-31 volatility_scaled_return
```

Each output contains 11,891 rows across 1,081 complete dates from 2018-07-18 through 2022-10-31.
The post-build audit found 11 ETF rows on each date and no rank target after the feature cutoff.
SHA-256 values, the input checksum, schema fingerprint and cutoff details are in the local
`backend/artifacts/risk-adjusted-ranker-20261224/run-manifest.json`. These are datasets only; no
model was fit and no 2023 row was used.

The finite risk-scaled target ranges were [-8.914, 3.643] for 5 sessions and [-12.610, 4.525] for
20 sessions. The medians were 0.128 and 0.259, respectively. Both panels have 11,891 finite target
values; rank relevance is ordinal and average-ranked within each complete session.

The deferred two-horizon run is captured by
`backend/scripts/run_risk_adjusted_ranking_dev.sh`. It runs 40 expanding monthly folds per horizon
with the registered 20-session purge, refuses to overwrite reports, verifies that both fold counts
are 40 and every OOS prediction date is no later than 2022-10-31, then records report and prediction
SHA-256 values in the local manifest. It also runs the 5- and 20-session non-overlapping portfolio
backtests against the ranker OOS predictions and records report and interval-return checksums. It
must be launched only after the active uncapped FinBERT inference job has exited, to preserve its
CPU allocation.
