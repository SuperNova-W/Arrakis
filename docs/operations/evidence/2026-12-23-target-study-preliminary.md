# XLK target comparison — preliminary, research only

## Conclusion

Changing the target did not reveal a stable signal in these runs. All four tested targets had pooled walk-forward ROC AUC below 0.50 over 2021–2023, and none beat a retrospective constant-prevalence log-loss reference. Five-session targets were not better than the next-close baseline. The final 2023 holdout AUC intervals are broad and include chance. This is evidence against promoting a target change on these inputs; it does not establish that every target is unpredictable.

This is a partial study. The existing trainer does not implement the requested next-session close-to-close SPY-relative target; it rejects arbitrary derived target-column names. Its available one-session alternative is next-session open-to-close direction. We also did not run cost-aware strategy simulations for the 5-session labels, because the existing backtester only accepts `target_next_close_up` and `forward_return_1d_open_to_close_up`. The production target remains unchanged.

## Method

- XLK only; feature rows came from `backend/data/fnspid/sector_training/XLK.csv`. The trainer selected the fixed `combined` feature set (35 price/news features, including eight embedding columns); no feature or parameter search was run.
- XGBoost C API, seed 42, eta 0.05, depth 3, 75 maximum rounds, 20-round early stopping. The existing trainer fits early stopping and Platt calibration on a trailing six-month validation window; test months are not used for those fits.
- Expanding monthly windows cover Jan 2021–Dec 2023: 36 test folds and 752 OOS rows per target. Five sessions were purged before validation and test boundaries. Five-session forward labels can overlap inside a test month; that creates dependent observations, but no future label crosses the purged train/validation/test boundary.
- The 2021–2022 rows are shown as development (24 months). 2023 is shown once as the final 12-month holdout. Hyperparameters and feature selection were fixed before examining these output summaries.
- AUC and balanced-accuracy intervals are 10,000 deterministic bootstrap resamples of monthly fold metrics (seed 42); the intervals describe variation in the mean fold metric, while the point estimates are pooled row-level metrics. Log-loss delta intervals bootstrap monthly fold paired deltas.
- The displayed constant-prevalence log-loss reference is calculated from each evaluated set's own label prevalence. It is retrospective and optimistic, not a valid training-only base-rate model. The trainer output did not retain each fold's training prevalence, so a leakage-safe training-prior log-loss comparison is not available here.
- Costs for the two supported one-session backtests are the existing assumptions: 1 bp fee, 2 bp half-spread, 2 bp slippage per unit turnover; model long-or-cash threshold 0.5; next-session open entry and close exit. These costs are assumptions, not measured quotes.

## Classification results

Format: pooled AUC (95% monthly-fold bootstrap interval); pooled balanced accuracy (95% interval); model log loss / retrospective prevalence-reference log loss. The final column is holdout log loss minus that reference; positive is worse.

| Target | Development 2021–22 (503 rows, 24 folds) | Final holdout 2023 (249 rows, 12 folds) | All 2021–23 (752 rows, 36 folds) |
|---|---|---|---|
| Next-close direction | 0.515 (0.462–0.550); 0.495 (0.479–0.508); 0.711 / 0.693 | 0.501 (0.425–0.579); 0.485 (0.456–0.509); 0.691 / 0.681; Δ +0.010 | 0.481 (0.465–0.543); 0.490 (0.478–0.504); 0.704 / 0.692 |
| Next-session open-to-close direction* | 0.501 (0.464–0.573); 0.508 (0.494–0.522); 0.699 / 0.693 | 0.499 (0.448–0.589); 0.498 (0.449–0.540); 0.686 / 0.681; Δ +0.006 | 0.486 (0.474–0.560); 0.503 (0.485–0.520); 0.695 / 0.692 |
| Five-session close-to-close direction | 0.506 (0.386–0.554); 0.504 (0.500–0.512); 0.725 / 0.690 | 0.503 (0.369–0.517); 0.490 (0.464–0.500); 0.667 / 0.665; Δ +0.002 | 0.487 (0.399–0.520); 0.500 (0.489–0.506); 0.706 / 0.685 |
| Five-session SPY-relative excess direction | 0.513 (0.412–0.550); 0.508 (0.492–0.518); 0.721 / 0.693 | 0.476 (0.411–0.610); 0.487 (0.460–0.500); 0.674 / 0.663; Δ +0.011 | 0.466 (0.434–0.548); 0.503 (0.486–0.510); 0.706 / 0.689 |

*Comparator target available in the trainer; it is not the requested next-close direction or one-session SPY-relative target.

## Cost-aware results available

The supported backtests used identical dates and costs. Net results over the 2021–2023 interval:

| Strategy | Target / signal | CAGR | Sharpe | Max drawdown | Total return |
|---|---|---:|---:|---:|---:|
| XGBoost long-or-cash | Next-close direction | -5.01% | -0.164 | -34.97% | -14.22% |
| Buy and hold | Continuous | 14.71% | 0.683 | -34.02% | 50.68% |
| Momentum 20 | Existing backtest rule | -3.23% | -0.180 | -22.25% | -9.34% |
| Moving average 20/50 | Existing backtest rule | -13.38% | -0.978 | -40.93% | -34.89% |
| XGBoost long-or-cash | Next-session open-to-close direction* | -4.79% | -0.144 | -32.01% | -13.63% |

The next-close model Sharpe's circular 20-session block-bootstrap 95% interval is -1.076 to 0.911 (1,000 draws, seed 42). The one-session open-to-close model Sharpe interval is -1.041 to 0.906. Those intervals include zero and are highly uncertain. The alternative 5-session labels have no cost-aware strategy result in this partial study.

## Reproduction

From the repository root, the already-built local binary was `backend/build/v2-model-repro/arrakis-train-xgboost`. Example (repeat with the four target names recorded in the artifact filenames):

```sh
backend/build/v2-model-repro/arrakis-train-xgboost \
  --input backend/data/fnspid/sector_training/XLK.csv --symbol XLK \
  --target forward_return_5d_up --feature-subset combined \
  --market-data backend/data/history/XLK.csv \
  --benchmark-data backend/data/history/SPY.csv \
  --monthly-walk-forward \
  --monthly-walk-forward-output experiments/target-study-2026-12-23/forward_return_5d_up.json \
  --purge-sessions 5 --test-month-start 2021-01 --test-month-end 2023-12 \
  --rounds 75 --early-stopping-rounds 20 --seed 42

c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic \
  backend/services/ml_model/src/summarize_target_study.cpp \
  -o experiments/target-study-2026-12-23/summarize_target_study
experiments/target-study-2026-12-23/summarize_target_study \
  experiments/target-study-2026-12-23/forward_return_5d_up.json.oos_predictions.csv \
  experiments/target-study-2026-12-23/forward_return_5d_up.summary.csv
```

The first command's `--target` and output path are repeated for `target_next_close_up`, `forward_return_1d_open_to_close_up`, and `excess_return_5d_up`. The two supported backtests use the corresponding OOS prediction CSV with `backend/build/v2-model-repro/arrakis-research-backtest`, `--prices backend/data/history/XLK.csv`, `--position-hold intraday`, `--probability-source raw`, costs 1/2/2 bps, and bootstrap seed 42.

Raw predictions, fold manifests, summary CSVs, and backtest reports are stored in [`experiments/target-study-2026-12-23`](../../../experiments/target-study-2026-12-23). They record input and prediction checksums. Do not use this preliminary result as a production target decision or a claim of predictive edge.
