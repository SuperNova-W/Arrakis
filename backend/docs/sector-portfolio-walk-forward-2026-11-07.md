# Sector ETF walk-forward and portfolio backtest — 2026-11-07

## Result

The 11 sector XGBoost models were re-evaluated on a rebuilt next-session open-to-close target.
Each ETF has 36 chronological monthly test folds from January 2021 through December 2023, with
752 out-of-sample rows. The portfolio evaluator accepted all 8,272 rows after recomputing every
label from the corresponding ETF's next-session open and close.

This is negative research evidence. The model outputs remain experimental and are not promoted.
The FNSPID publication timestamps are still unverified, and the feature datasets end in 2023, so
this run does not validate performance on later data.

## Evaluation protocol

- Input: `data/fnspid/sector_training/{ETF}.csv` plus that ETF's daily history in
  `data/history/{ETF}.csv`.
- Feature set: the existing ordered `combined` schema, including market, news, and pooled FinBERT
  embedding features. Each monthly JSON records the feature order and hash.
- Target: `close[t+1] / open[t+1] - 1 > 0`, rebuilt from the ETF price history. Features are dated
  `t`; the position enters at the next session's open and exits at that session's close.
- Walk-forward: expanding training window; trailing six calendar months for validation; one-session
  purge at validation and test boundaries; monthly outer test windows. XGBoost used the fixed
  defaults recorded in each artifact (seed 42, up to 75 rounds, 20-round early stopping).
- Calibration and decision rule: fold-local Platt calibration on the trailing validation window;
  fixed 0.5 threshold. The outer test data did not fit calibration or thresholds.
- Backtest costs: 1 bp fee, 2 bp half-spread, and 2 bp slippage per unit of exposure turnover;
  entry and intraday exit costs are both applied. The portfolio holds at most 11 sectors, with
  whole-portfolio exposure capped at 1.0 and each ETF capped at 1.0.
- Reports include classification metrics separately from financial metrics. The per-ETF reports
  also compare buy-and-hold, 20-session momentum, and 20/50-session moving-average baselines.

## Combined portfolio results

| Measure | Result |
|---|---:|
| OOS ETF-date predictions | 8,272 |
| OOS months | 36 (2021-01 to 2023-12) |
| Accuracy / balanced accuracy | 0.500 / 0.494 |
| ROC AUC / log loss | 0.491 / 0.740 |
| Brier score / 10-bin ECE | 0.268 / 0.094 |
| Net total return / CAGR | −47.8% / −19.6% |
| Net Sharpe / Sortino | −1.547 / −2.000 |
| Maximum drawdown / profit factor | −51.7% / 0.772 |
| Positive net-return months | 12 of 36 |

The portfolio had near-random pooled classification results and lost after the stated costs. It
does not support the 1.30 Sharpe claim.

## Per-ETF results

Each entry links the target-rebuilt walk-forward protocol and predictions, and the costed strategy
report with the three baselines.

| ETF | ROC AUC | Calibrated log loss | Net Sharpe | Buy-and-hold Sharpe | Evidence |
|---|---:|---:|---:|---:|---|
| XLB | 0.480 | 0.710 | −1.377 | 0.395 | [walk-forward](../artifacts/sector_XLB_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLB_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLC | 0.481 | 0.708 | −0.877 | 0.246 | [walk-forward](../artifacts/sector_XLC_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLC_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLE | 0.496 | 0.735 | −0.471 | 1.031 | [walk-forward](../artifacts/sector_XLE_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLE_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLF | 0.521 | 0.696 | −0.937 | 0.527 | [walk-forward](../artifacts/sector_XLF_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLF_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLI | 0.482 | 0.721 | −1.306 | 0.615 | [walk-forward](../artifacts/sector_XLI_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLI_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLP | 0.508 | 0.767 | −1.451 | 0.258 | [walk-forward](../artifacts/sector_XLP_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLP_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLRE | 0.470 | 0.728 | −1.404 | 0.302 | [walk-forward](../artifacts/sector_XLRE_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLRE_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLU | 0.500 | 0.798 | −1.178 | 0.151 | [walk-forward](../artifacts/sector_XLU_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLU_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLV | 0.500 | 0.707 | −0.696 | 0.509 | [walk-forward](../artifacts/sector_XLV_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLV_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLK | 0.487 | 0.739 | −0.670 | 0.683 | [walk-forward](../artifacts/sector_xlk_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLK_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |
| XLY | 0.468 | 0.832 | −1.101 | 0.285 | [walk-forward](../artifacts/sector_XLY_open_to_close_monthly_walk_forward_2026-11-07.json) · [backtest](../artifacts/sector_XLY_open_to_close_strategy_backtest_36fold_2021_2023_2026-11-07.json) |

All 11 model strategies had negative net Sharpe and underperformed their per-ETF buy-and-hold
baseline on Sharpe. These baselines are reported per ETF; they are not a combined portfolio
buy-and-hold comparison.

## Portfolio artifacts

- [Portfolio report](../artifacts/sector_portfolio_open_to_close_36fold_2021_2023_2026-11-07.json)
- [Daily portfolio returns and constituents](../artifacts/sector_portfolio_open_to_close_36fold_2021_2023_2026-11-07.returns.csv)

Each walk-forward artifact stores the feature-dataset SHA-256, target price-history path and
SHA-256, symbol, ordered feature schema and hash, fold boundaries, validation/test metrics, and
held-out prediction file and hash. The portfolio report records hashes for every prediction and
price file. The strategy reports independently verify labels against price bars before computing
financial metrics.

## Reproduction

From the repository root, for example:

```sh
backend/build/debug/arrakis-train-xgboost \
  --input backend/data/fnspid/sector_training/XLK.csv \
  --symbol XLK \
  --target forward_return_1d_open_to_close_up \
  --market-data backend/data/history/XLK.csv \
  --monthly-walk-forward \
  --feature-subset combined \
  --monthly-walk-forward-output backend/artifacts/sector_xlk_open_to_close_monthly_walk_forward_2026-11-07.json
```

The same command was run for every configured sector ETF. The all-ETF portfolio and individual
baseline reports were generated with `arrakis-research-portfolio-backtest` and
`arrakis-research-backtest`, respectively.
