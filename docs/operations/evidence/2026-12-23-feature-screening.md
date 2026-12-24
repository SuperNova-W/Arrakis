# Pooled v3.1 feature screening and 2023 holdout

Date: 2026-12-23  
Dataset: `backend/data/features_v3_1/pooled.csv`, 27,145 rows, 2016-07-28 onward, target `target_next_close_up`, 106 ordered numeric features, fingerprint `9b2b14121f5742f9`. SHA-256: `31377960a57fa6dd36b327c8e9b72a40915a9f72c935e177d0bad270df30295e`.

## Protocol

The C++ driver used expanding monthly folds. Selection was January 2019 through December 2022 (48 folds); 2023 (12 folds) was kept out of selection. For each month, training rows were strictly before the month and excluded the final observed session as a one-session embargo. Rows were sorted by date and sector, and the final 20% of each training window, chronologically, served as the early-stopping validation set. XGBoost used binary logistic, log loss, histogram trees, depth 3, eta 0.05, subsample and column sample 0.8, lambda 1, seed 42, and two threads; early stopping patience was 20, maximum 150 rounds. Prediction used the validation-selected iteration.

Reported pooled metrics aggregate all OOS rows. The base-rate forecast uses the positive-label rate across the entire fold training window. Confidence intervals resample the 48 monthly fold-level metric differences with replacement 10,000 times (seed 42). `metrics.csv` contains the AUC difference confidence intervals against the fold-local base-rate baseline and the mapped old-36 set. [metric_difference_ci.csv](../../../experiments/feature-screening-2026-12-23/metric_difference_ci.csv) contains paired 95% CIs for the differences in ROC AUC, balanced accuracy, log loss, and Brier score against both comparators.

The freeze rule was specified before inspecting 2023: select the smallest set whose selection-period pooled AUC is within 0.01 of the best set's AUC. This selected `full_minus_context_regime`, 81 features, with selection pooled AUC 0.5181. This is a selection rule, not an independent claim of a robust edge.

## Selection results

The fold-local base-rate baseline was AUC 0.4866, balanced accuracy 0.5000, log loss 0.6911, and Brier 0.2490. AUC is below 0.5 in the pooled aggregation because fold-constant base-rate probabilities vary between months; it is 0.5 within each individual fold.

| Set | Features | AUC | Balanced accuracy | Log loss | Brier | AUC difference vs base, fold-bootstrap 95% CI | AUC difference vs old-36, fold-bootstrap 95% CI |
|---|---:|---:|---:|---:|---:|---:|---:|
| Old-36 equivalent (mapped) | 27 | 0.4847 | 0.4982 | 0.6915 | 0.2492 | [-0.0187, 0.0162] | [0.0000, 0.0000] |
| Full v3.1 | 106 | 0.5213 | 0.5049 | 0.6855 | 0.2469 | [-0.0053, 0.0353] | [-0.0087, 0.0419] |
| Full minus context/regime | 81 | 0.5181 | 0.5059 | 0.6847 | 0.2466 | [0.0077, 0.0374] | [0.0025, 0.0449] |
| Full minus volatility | 92 | 0.5229 | 0.5035 | 0.6852 | 0.2466 | [0.0060, 0.0497] | [0.0062, 0.0529] |
| Price/momentum family alone | 20 | 0.5101 | 0.5051 | 0.6849 | 0.2466 | [-0.0015, 0.0242] | [-0.0110, 0.0358] |
| Full minus price/momentum | 86 | 0.4885 | 0.4999 | 0.6964 | 0.2515 | [-0.0231, 0.0349] | [-0.0240, 0.0385] |

The best AUC point estimate was full minus volatility (0.5229); its paired fold-bootstrap interval against the base rate ([0.0060, 0.0497]) excludes zero, but the effect is small, comes from one of many compared sets with no multiplicity adjustment, and the full v3.1 interval includes zero. The selected 81-feature set is within 0.01 of that point estimate. These results are weak and inconsistent with a dependable directional signal. The full result table for all leave-one-family-out and family-only sets is [metrics.csv](../../../experiments/feature-screening-2026-12-23/metrics.csv).

## Old-36 mapping

The deployed XLK manifest's 36 inputs were mapped to the nearest v3.1 counterpart available: `ret_1`→`return_1`, `ret_3`→`return_3`, `volatility_6`→`realized_vol_5`, `volume_mean_6`→`dollar_volume`, `rel_volume`→`relative_volume_21`, `rsi_14`→`return_10`, `spy_ret_1`→`SPY_ret_1`, `sector_spy_diff`→`risk_on_iwm_spy`; sentiment/news fields were approximated by available aggregates (`article_count`/`abnormal_news_volume`/`macro_news_count`→`news_volume_shock_21`, sentiment proportions and standard deviation→`sentiment_dispersion` or sentiment momentum/surprise, decayed sentiment fields→the corresponding v3.1 decay horizons, `holding_sentiment`→`holdings_sentiment`, `article_novelty`→`news_novelty`, `sector_breadth`→`sector_equal_weight_ret_1`, `news_coverage` and `news_freshness_hours`→`has_news`); `embedding_0` through `embedding_7` map directly. Aliases collapse to 27 unique columns. The direct fields `ret_6` and `rsi_14` do not exist in v3.1; `ret_6` was omitted and `rsi_14` uses `return_10` only as a proxy. The mapped set is therefore an approximate legacy comparator, not a feature-identical reproduction.

## 2023 untouched holdout

| Frozen set | OOS rows | AUC | Balanced accuracy | Log loss | Brier |
|---|---:|---:|---:|---:|---:|
| `full_minus_context_regime` | 2,750 | 0.5107 | 0.4983 | 0.6907 | 0.2488 |

Per-sector AUC is recorded in [per_sector_auc_2023.csv](../../../experiments/feature-screening-2026-12-23/per_sector_auc_2023.csv). It ranges from 0.4351 (XLV) to 0.5701 (XLRE), with 250 rows per ETF.

The cost-aware long/flat strategy used threshold 0.5, a next-session execution delay, one-session intraday open-to-close holding, and the `research_backtest.cpp` default fee 1 bp, half-spread 2 bp, and slippage 2 bp charged on entry and exit. Positions were equal weighted across the 11 ETFs and flat at each close. Buy-and-hold is the equal-weight intraday benchmark. It lost to the benchmark:

| Strategy | Sessions | Sharpe | CAGR | Maximum drawdown | Turnover | Hit rate | Profit factor |
|---|---:|---:|---:|---:|---:|---:|---:|
| Long/flat model | 249 | -0.892 | -9.73% | 18.90% | 494.0 | 51.01% | 0.863 |
| Equal-weight buy-and-hold | 249 | 1.362 | 15.22% | 10.58% | — | — | 1.249 |

No trading edge is supported by this holdout. The strategy evaluator uses sector bars from the existing local history and does not place trades.

## Importance

Fold-wise permutation importance is the decrease in full-set OOS AUC after shuffling one column within that fold's OOS rows. The table contains the top 30 mean permutation AUC decreases and fold-bootstrap intervals. The highest-ranked features were `drawdown_252` (0.00944; 95% CI [0.00278, 0.01754]), `dist_52w_high` (0.00435; [-0.00102, 0.00979]), and `GLD_ret_1` (0.00388; [-0.01015, 0.01637]). Mean gain is also included. See [importance_top30.csv](../../../experiments/feature-screening-2026-12-23/importance_top30.csv). Intervals crossing zero indicate that importance is unstable across folds.

## Artifacts and limitations

- [fold_boundaries.csv](../../../experiments/feature-screening-2026-12-23/fold_boundaries.csv) records month boundaries, embargo dates, and train/validation/test row counts. [fold_predictions.csv](../../../experiments/feature-screening-2026-12-23/fold_predictions.csv) contains the fold-level probabilities.
- [frozen_selection.txt](../../../experiments/feature-screening-2026-12-23/frozen_selection.txt), [holdout_2023.csv](../../../experiments/feature-screening-2026-12-23/holdout_2023.csv), and [strategy_metrics_2023.csv](../../../experiments/feature-screening-2026-12-23/strategy_metrics_2023.csv) capture the frozen choice and holdout output.
- Monthly FRED-derived macro columns are not present in the 106 emitted features: the builder currently reads those monthly histories but does not emit them. `full_minus_fred_monthly` therefore uses the same feature columns as full v3.1. No performance gain dependent on revised monthly FRED history can be inferred from this run; the underlying manifest's vintage caveat remains relevant to available emitted features and future extensions.
- The family-only runs did not append one-hot `sector_id` columns. The family-only figures therefore do not fulfill the requested family-plus-sector-ID comparison.
- Train-window Spearman redundancy screening and a train-window pruned-set evaluation were not implemented in this driver. No stable-pair or pruned-set claim is made.
- The run is pooled across sector ETFs; the strategy results are descriptive, cost assumptions are simple defaults, probabilities are not calibrated, and 2023 is a single twelve-month holdout. OOS AUC near 0.5 and the negative relative strategy result provide no evidence of reliable predictive advantage.

The driver and its fold-construction test are `backend/services/ml_model/src/screen_features.cpp`, `backend/services/ml_model/include/arrakis/model/screen_folds.hpp`, and `backend/tests/screen_folds_test.cpp`.
