# Target study v2 — one-session SPY-relative direction

**Status: partial.** This run closes the trainer's missing one-session SPY-relative label path and evaluates it across all 11 sector ETFs. It does not close the separate five-session cost-aware backtest gap. Do not use this note as evidence for a production target change or predictive edge.

## Method

- Target: `excess_return_1d_up`, defined for feature date *t* as whether the ETF close-to-close return from *t* to *t+1* exceeds SPY's return over the same aligned market sessions. Future prices are label-only inputs and are not added to the feature vector. Equal relative returns map to class 0.
- Trainer: C++ XGBoost, combined feature subset, seed 42, eta 0.05, max depth 3, maximum 75 rounds, early stopping 20; existing monthly expanding walk-forward path and five-session purges; test months January 2021 through December 2023.
- Every sector run produced 752 OOS rows in 36 monthly test folds: 503 development rows in 2021–2022 and 249 2023 holdout rows in 12 folds. 2023 is reported once per ETF and was not used for model or target selection.
- AUC and balanced-accuracy intervals are deterministic 10,000-resample bootstrap intervals over monthly-fold metrics (seed 42). Point estimates are pooled row metrics. The target study utility also reports log loss versus a retrospective same-period prevalence baseline; that baseline is descriptive and is not a valid training-only predictor.
- Rows come from `backend/data/fnspid/sector_training/<ETF>.csv`; prices and SPY are from `backend/data/history/`. Source files each had 1,257 rows. The per-ETF JSON records fold boundaries, checksums, and held-out predictions. Summary CSVs contain all-period, development, and holdout results.

## All-period classification results

| ETF | Rows / folds | Pooled AUC | AUC fold-bootstrap 95% CI | Balanced accuracy | Balanced accuracy 95% CI |
|---|---:|---:|---:|---:|---:|
| XLB | 752 / 36 | 0.5102 | 0.4748–0.5553 | 0.5018 | 0.4849–0.5297 |
| XLC | 752 / 36 | 0.4928 | 0.4444–0.5261 | 0.4981 | 0.4866–0.5425 |
| XLE | 752 / 36 | 0.4861 | 0.4471–0.5295 | 0.5110 | 0.4813–0.5208 |
| XLF | 752 / 36 | 0.5016 | 0.4612–0.5526 | 0.4809 | 0.4666–0.5130 |
| XLI | 752 / 36 | 0.5064 | 0.4732–0.5794 | 0.5023 | 0.4820–0.5224 |
| XLK | 752 / 36 | 0.4847 | 0.4863–0.5552 | 0.4966 | 0.4894–0.5058 |
| XLP | 752 / 36 | 0.5127 | 0.4784–0.5663 | 0.5148 | 0.4746–0.5445 |
| XLRE | 752 / 36 | 0.5084 | 0.4961–0.5789 | 0.5121 | 0.4853–0.5480 |
| XLU | 752 / 36 | 0.4873 | 0.4518–0.5476 | 0.5003 | 0.4780–0.5337 |
| XLV | 752 / 36 | 0.4927 | 0.4460–0.5199 | 0.5022 | 0.4859–0.5196 |
| XLY | 752 / 36 | 0.5195 | 0.4769–0.5571 | 0.5041 | 0.4726–0.5428 |

The point estimates are close to 0.50 and the intervals are broad. XLK's all-period AUC interval is inconsistent with its pooled point estimate because the former bootstraps monthly AUCs while the latter is pooled across rows; the interval is not a confidence interval for the pooled estimator.

## Final 2023 holdout

| ETF | Rows | Pooled AUC | AUC fold-bootstrap 95% CI | Balanced accuracy | Balanced accuracy 95% CI |
|---|---:|---:|---:|---:|---:|
| XLB | 249 | 0.5023 | 0.4144–0.5704 | 0.4978 | 0.4771–0.5236 |
| XLC | 249 | 0.4679 | 0.4199–0.5419 | 0.4632 | 0.4397–0.5202 |
| XLE | 249 | 0.4499 | 0.3916–0.5081 | 0.5024 | 0.4911–0.5263 |
| XLF | 249 | 0.4951 | 0.4357–0.5397 | 0.4755 | 0.4567–0.5267 |
| XLI | 249 | 0.4934 | 0.4479–0.5777 | 0.4832 | 0.4575–0.5120 |
| XLK | 249 | 0.5574 | 0.5161–0.6024 | 0.4875 | 0.4736–0.5150 |
| XLP | 249 | 0.5162 | 0.4763–0.6226 | 0.5076 | 0.4574–0.5695 |
| XLRE | 249 | 0.5372 | 0.5095–0.6449 | 0.5464 | 0.4967–0.5880 |
| XLU | 249 | 0.5462 | 0.5000–0.6512 | 0.5077 | 0.4555–0.5581 |
| XLV | 249 | 0.4734 | 0.4066–0.5297 | 0.4900 | 0.4527–0.5204 |
| XLY | 249 | 0.5278 | 0.4424–0.5808 | 0.5186 | 0.4546–0.5877 |

XLK and XLRE have holdout AUC lower bounds above 0.50 in this fold bootstrap, and XLU is at 0.50 after rounding. These are isolated ETF findings among 11 parallel comparisons, with wide intervals and no multiplicity adjustment. Balanced-accuracy intervals include 0.50 for all but the rounding-sensitive XLRE interval. This is exploratory evidence only.

## Recommendation and limits

Keep `target_next_close_up` as the deployed/default target. The SPY-relative alternative did not show a consistent cross-sector improvement, and this study has no cost-aware strategy result for the new label. Do not promote a target based on isolated holdout intervals.

The earlier preliminary study's one-session next-close backtest reported -5.01% CAGR and -0.164 Sharpe versus 0.683 Sharpe for buy-and-hold, using 1/2/2 bp fee/spread/slippage assumptions. Those are prior-study results and are not results for `excess_return_1d_up` or any five-session target.

The five-session targets still lack an aligned cost-aware backtest with the requested CAGR, Sharpe, Sortino, drawdown, turnover, hit rate, and profit factor against buy-and-hold, momentum, and moving-average baselines. This v2 did not implement or run that extension. Also not verified here: byte-for-byte retraining equivalence for an existing deployed model config. The new target path does not alter the default label or selected feature order; that is not a substitute for artifact-level equivalence testing.

## Artifacts and reproduction

All new outputs are in [`experiments/target-study-2026-12-23-v2`](../../../experiments/target-study-2026-12-23-v2). Each ETF has a monthly evaluation JSON, OOS prediction CSV, and three-period summary CSV.

Example XLK run from repository root:

```sh
backend/build/v2-model-repro/arrakis-train-xgboost \
  --input backend/data/fnspid/sector_training/XLK.csv --symbol XLK \
  --target excess_return_1d_up --feature-subset combined \
  --market-data backend/data/history/XLK.csv \
  --benchmark-data backend/data/history/SPY.csv \
  --monthly-walk-forward \
  --monthly-walk-forward-output experiments/target-study-2026-12-23-v2/XLK_excess_return_1d_up.json \
  --purge-sessions 5 --test-month-start 2021-01 --test-month-end 2023-12 \
  --rounds 75 --early-stopping-rounds 20 --seed 42
```

The OOS summary command used the existing C++ utility:

```sh
experiments/target-study-2026-12-23/summarize_target_study \
  experiments/target-study-2026-12-23-v2/XLK_excess_return_1d_up.json.oos_predictions.csv \
  experiments/target-study-2026-12-23-v2/XLK_excess_return_1d_up.summary.csv
```
