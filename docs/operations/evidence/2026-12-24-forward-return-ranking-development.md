# Forward-return sector ranking development results — 2026-12-24

## Protocol and artifacts

This is the development-only execution of the pre-registered design in
`2026-12-24-forward-return-ranking-preregistration.md`. The C++ builder generated two panels from
`features_v3_1/pooled.csv`, using feature dates through 2022-10-31 and price rows through
2022-12-31. Each label is the return from `open[t+1]` to `close[t+h]`, for `h=5` or `h=20`, then
average-ranked within that feature date. No 2023 outcome was used in a label or model fold.

The data contain 1,101 complete 11-ETF cross sections (12,111 rows). The first complete feature
date is 2018-06-19; 476 earlier or otherwise incomplete cross sections were skipped. Each horizon
has 40 expanding test folds, July 2019–October 2022. Each fold has six preceding validation months
and purges 20 complete sessions on both boundaries. January 2019 was initially requested but the
fold builder correctly stopped before training because that start left an empty train slice after
purging; the failed pre-training attempt is preserved at
`backend/artifacts/forward-return-ranker-20261224/run_jan2019-ineligible.log`.

XGBoost `rank:pairwise` used a fixed 81-feature market/context allowlist, seed 42, two threads,
depth 3, eta 0.03, min child weight 10, row/column sampling 0.8, lambda 10, maximum 400 rounds and
validation-only early stopping by mean within-date Spearman rank IC (patience 30). News and
embedding columns were excluded. The selected feature-order FNV-1a hash is
`fcd1409a93c403f5`. Fold CIs are 10,000 bootstrap resamples of the 40 fold means; they do not
adjust for trying more than one horizon.

## Results

| Horizon | Mean monthly-fold rank IC (95% fold bootstrap CI) | Mean top-3 excess vs equal weight, uncosted (95% CI) | Momentum-21 rank IC / top-3 excess | MA20/50 rank IC / top-3 excess |
|---|---:|---:|---:|---:|
| 5 sessions | -0.000504 [-0.041844, 0.040315] | -0.000393 [-0.001535, 0.000715] | 0.010977 [-0.045720, 0.063323] / -0.000326 [-0.002137, 0.001410] | -0.003808 [-0.054544, 0.046316] / -0.000103 [-0.001759, 0.001465] |
| 20 sessions, development-only | 0.061570 [-0.008075, 0.126604] | 0.003167 [-0.001752, 0.008131] | 0.005356 [-0.078046, 0.086187] / -0.000586 [-0.005335, 0.004124] | -0.007123 [-0.097165, 0.085413] / 0.000292 [-0.006711, 0.006876] |

Every 95% interval includes zero. The 5-session primary candidate fails the pre-registered
development gate: its rank IC point estimate is slightly negative, and its uncosted top-3 excess
over equal weight is also negative. The 20-session point estimates are positive, but their fold
intervals include zero; this horizon is descriptive only under H007. These results are not direction probabilities, so
balanced accuracy, log loss and Brier are not applicable to the rank score.

## Non-overlapping cost-aware portfolio check

For completeness, the same OOS predictions were evaluated as top-three equal-weight portfolios
rebalanced every 5 or 20 sessions. All portfolios use the target's executable return window
(next-session open through horizon close). Transaction costs use the existing 1/2/2 bp fee,
spread and slippage defaults, charged on one-way weight turnover; entry, rebalance and final
liquidation are included. Buy-and-hold and equal-weight use the same return window. Momentum and
MA20/50 select the top three ETFs using their frozen development signals. CIs use 2,000 circular
moving-block bootstrap draws (block length three intervals); these wide intervals are descriptive
and are not multiplicity-adjusted.

| Horizon / strategy | Net Sharpe (95% block CI) | Net CAGR | Max drawdown | Turnover | Hit rate | Profit factor | Mean interval excess vs equal-weight (95% CI) |
|---|---:|---:|---:|---:|---:|---:|---:|
| 5-session ranker top 3 | 0.275 [-0.817, 1.365] | 3.68% | 28.13% | 161.33 | 56.55% | 1.118 | -0.00042 [-0.00217, 0.00133] |
| 5-session equal weight | 0.420 [-0.628, 1.503] | 6.49% | 23.00% | 2.00 | 60.71% | 1.187 | 0.00000 [0.00000, 0.00000] |
| 5-session momentum top 3 | 0.204 [-0.820, 1.253] | 2.08% | 27.20% | 128.67 | 57.14% | 1.083 | -0.00077 [-0.00311, 0.00158] |
| 5-session MA20/50 top 3 | 0.162 [-0.834, 1.289] | 0.85% | 37.51% | 62.67 | 56.55% | 1.071 | -0.00081 [-0.00316, 0.00130] |
| 5-session buy-and-hold equal weight | 0.420 [-0.628, 1.503] | 6.49% | 23.00% | 2.00 | 60.71% | 1.187 | approximately zero |
| 20-session ranker top 3 | 0.568 [-0.238, 1.839] | 10.42% | 22.22% | 41.33 | 64.29% | 1.577 | 0.00270 [-0.00347, 0.00859] |
| 20-session equal weight | 0.362 [-0.362, 1.740] | 5.77% | 30.38% | 2.00 | 66.67% | 1.379 | 0.00000 [0.00000, 0.00000] |
| 20-session momentum top 3 | 0.147 [-0.648, 1.452] | 0.52% | 27.47% | 60.00 | 64.29% | 1.134 | -0.00256 [-0.01196, 0.00283] |
| 20-session MA20/50 top 3 | 0.318 [-0.440, 1.819] | 4.20% | 42.68% | 47.33 | 59.52% | 1.341 | 0.00086 [-0.00864, 0.00958] |
| 20-session buy-and-hold equal weight | 0.362 [-0.362, 1.740] | 5.77% | 30.38% | 2.00 | 66.67% | 1.379 | approximately zero |

The 5-session ranker trailed equal weight after costs and had a broad Sharpe CI. The 20-session
ranker was positive in this development slice, but its Sharpe and excess-return intervals include
zero; it is exploratory and was not registered for a holdout. Neither result supports a promotion
or a predictive-edge claim. Reports and interval return series are local in
`backend/artifacts/forward-return-ranker-20261224/backtest_{5d,20d}.csv`.

## Holdout and promotion decision

Do not open H007's 2023 holdout. The development gate failed before the required net weekly
strategy gate, so no candidate is frozen. No deployed artifact was overwritten. This result does
not support promotion or a predictive-edge claim.

## Reproduction and checks

Build the two C++ targets and fixtures:

```sh
cmake -S backend -B backend/build/v2-ranking-dev \
  -DARRAKIS_BUILD_XGBOOST_TRAINER=ON -DBUILD_TESTING=ON
cmake --build backend/build/v2-ranking-dev --target \
  arrakis-build-forward-return-rank-dataset arrakis-train-forward-return-ranker \
  arrakis_forward_return_rank_dataset_tests arrakis_forward_return_ranker_tests -j2
ctest --test-dir backend/build/v2-ranking-dev -R \
  '^arrakis_(forward_return_rank_dataset|forward_return_ranker)_tests$' --output-on-failure
```

Build and run the cost-aware portfolio evaluator:

```sh
cmake --build backend/build/v2-ranking-dev --target \
  arrakis-backtest-forward-rank-portfolio arrakis_backtest_forward_rank_portfolio_tests -j2
ctest --test-dir backend/build/v2-ranking-dev -R arrakis_backtest_forward_rank_portfolio_tests --output-on-failure
backend/build/v2-ranking-dev/arrakis-backtest-forward-rank-portfolio \
  backend/artifacts/forward-return-ranker-20261224/report_5d_with_baselines.json.oos_predictions.csv \
  backend/data/history backend/artifacts/forward-return-ranker-20261224/backtest_5d.csv 5
```

The generated datasets and run manifest are local, untracked artifacts in
`backend/artifacts/forward-return-ranker-20261224/`. Dataset SHA-256 values are in
`run-manifest.json`; the two final JSON/OOS prediction pairs and their checksums are also recorded
there. The standalone CSV audit found 9,262 OOS rows from 2019-07-01 through 2022-10-31 per
horizon, with zero rows after the cutoff. The first ranker run completed 40 folds for both horizons;
the second run repeated the fixed protocol to add momentum and moving-average development
comparators to the prediction artifact. No test fold was used to select iterations or features.

Limitations: ranking scores are not calibrated probabilities. The source feature panel
includes legacy news and revised-macro columns, but the fixed 81-feature allowlist excludes them.
